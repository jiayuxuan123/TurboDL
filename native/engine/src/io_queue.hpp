#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

namespace td {
// Dual-lane asynchronous I/O engine:
// 1. Serialized metadata lane (submit): SQLite WAL checkpoints, target prepare,
//    and sequential stream hashing stay strictly ordered.
// 2. Concurrent payload write pool (submit_write): disjoint-offset positional
//    pwrite64/OVERLAPPED WriteFile + xxHash64 run in parallel across workers so
//    periodic metadata commits never stall active network receive buffers.
//    Final verification runs here after all writes for its task finish.
class IoQueue {
public:
    explicit IoQueue(std::function<void()> notify={},size_t write_threads=0)
        :notify_(std::move(notify)){
        if(write_threads==0){
            const auto hw=std::thread::hardware_concurrency();
            write_threads=std::clamp<size_t>(hw?hw/2:2,2,4);
        }
        meta_worker_=std::thread([this]{run_meta();});
        write_workers_.reserve(write_threads);
        for(size_t i=0;i<write_threads;++i){
            write_workers_.emplace_back([this]{run_write();});
        }
    }
    ~IoQueue(){close();}
    void close(){
        {std::lock_guard lock(meta_mutex_);meta_closing_=true;}
        meta_ready_.notify_all();
        if(meta_worker_.joinable())meta_worker_.join();

        {std::lock_guard lock(write_mutex_);write_closing_=true;}
        write_ready_.notify_all();
        for(auto& w:write_workers_)if(w.joinable())w.join();
        write_workers_.clear();
    }
    template<class F>auto submit(F&& f)->std::future<std::invoke_result_t<F>> {
        using Result=std::invoke_result_t<F>;
        auto task=std::make_shared<std::packaged_task<Result()>>(std::forward<F>(f));
        auto future=task->get_future();
        {
            std::lock_guard lock(meta_mutex_);
            if(meta_closing_ || meta_jobs_.size()>=8192)throw std::runtime_error("Disk queue capacity exceeded");
            meta_jobs_.emplace_back([this,task]{(*task)();if(notify_)notify_();});
        }
        meta_ready_.notify_one();
        return future;
    }
    template<class F>auto submit_write(F&& f)->std::future<std::invoke_result_t<F>> {
        return submit_write_sized(0,std::forward<F>(f));
    }
    template<class F>auto submit_write_sized(size_t bytes,F&& f)->std::future<std::invoke_result_t<F>> {
        using Result=std::invoke_result_t<F>;
        auto task=std::make_shared<std::packaged_task<Result()>>(std::forward<F>(f));
        auto future=task->get_future();
        {
            std::lock_guard lock(write_mutex_);
            if(write_closing_ || write_jobs_.size()>=8192)throw std::runtime_error("Write pool capacity exceeded");
            pending_write_jobs_.fetch_add(1,std::memory_order_relaxed);
            if(bytes)pending_write_bytes_.fetch_add(bytes,std::memory_order_relaxed);
            write_jobs_.emplace_back([this,task,bytes]{
                struct Guard {
                    IoQueue* q;
                    size_t n;
                    ~Guard(){
                        if(n)q->pending_write_bytes_.fetch_sub(n,std::memory_order_relaxed);
                        q->pending_write_jobs_.fetch_sub(1,std::memory_order_relaxed);
                    }
                } guard{this,bytes};
                (*task)();
                if(notify_)notify_();
            });
        }
        write_ready_.notify_one();
        return future;
    }
    size_t pending_write_bytes() const noexcept {return pending_write_bytes_.load(std::memory_order_relaxed);}
    size_t pending_write_jobs() const noexcept {return pending_write_jobs_.load(std::memory_order_relaxed);}
private:
    void run_meta(){
        while(true){
            std::function<void()> job;
            {
                std::unique_lock lock(meta_mutex_);
                meta_ready_.wait(lock,[this]{return meta_closing_ || !meta_jobs_.empty();});
                if(meta_jobs_.empty() && meta_closing_)return;
                job=std::move(meta_jobs_.front());
                meta_jobs_.pop_front();
            }
            job();
        }
    }
    void run_write(){
        while(true){
            std::function<void()> job;
            {
                std::unique_lock lock(write_mutex_);
                write_ready_.wait(lock,[this]{return write_closing_ || !write_jobs_.empty();});
                if(write_jobs_.empty() && write_closing_)return;
                job=std::move(write_jobs_.front());
                write_jobs_.pop_front();
            }
            job();
        }
    }
    std::function<void()> notify_;

    std::mutex meta_mutex_;
    std::condition_variable meta_ready_;
    std::deque<std::function<void()>> meta_jobs_;
    bool meta_closing_=false;
    std::thread meta_worker_;

    std::mutex write_mutex_;
    std::condition_variable write_ready_;
    std::deque<std::function<void()>> write_jobs_;
    bool write_closing_=false;
    std::vector<std::thread> write_workers_;
    std::atomic<size_t> pending_write_bytes_{0};
    std::atomic<size_t> pending_write_jobs_{0};
};
}
