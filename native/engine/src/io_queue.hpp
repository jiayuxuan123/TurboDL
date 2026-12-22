#pragma once
#include "storage.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace td {
// Fixed-slot completion record embedded directly inside each Request to avoid
// per-block std::shared_ptr / std::packaged_task / std::future allocations.
struct WriteSlot {
    static constexpr uint8_t IDLE = 0;
    static constexpr uint8_t PENDING = 1;
    static constexpr uint8_t OK = 2;
    static constexpr uint8_t ERR = 3;

    std::atomic<uint8_t> state{IDLE};
    uint64_t offset{0};
    uint32_t length{0};
    uint64_t xxh64{0};
    std::exception_ptr error{};

    bool valid() const noexcept { return state.load(std::memory_order_acquire) != IDLE; }
    bool ready() const noexcept { return state.load(std::memory_order_acquire) >= OK; }
};

// Dual-lane asynchronous I/O engine:
// 1. Serialized metadata lane (submit / submit_slot_meta): SQLite WAL checkpoints,
//    target prepare, and sequential stream hashing stay strictly ordered.
// 2. Concurrent payload write pool (submit_fast_write / submit_write):
//    zero-allocation positional pwrite64/OVERLAPPED WriteFile + xxHash64 across
//    1-2 dedicated workers, with coalesced reactor wakeups.
class IoQueue {
public:
    explicit IoQueue(std::function<void()> notify={},size_t write_threads=0)
        :notify_(std::move(notify)){
        if(write_threads==0){
            // A single ordered payload writer eliminates Linux ext4 inode->i_rwsem
            // cross-core spin when multiple ranges write to the same target file.
            write_threads=1;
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
    void clear_wakeup() noexcept {
        wakeup_pending_.store(false,std::memory_order_release);
    }
    // Dekker-safe poll entry: only invoke curl_multi_wakeup() from worker threads
    // when the reactor is actually sleeping inside curl_multi_poll().
    bool enter_poll() noexcept {
        reactor_sleeping_.store(true,std::memory_order_seq_cst);
        if(wakeup_pending_.load(std::memory_order_seq_cst)){
            reactor_sleeping_.store(false,std::memory_order_relaxed);
            return true;
        }
        return false;
    }
    void leave_poll() noexcept {
        reactor_sleeping_.store(false,std::memory_order_release);
    }
    template<class F>auto submit(F&& f)->std::future<std::invoke_result_t<F>> {
        using Result=std::invoke_result_t<F>;
        auto task=std::make_shared<std::packaged_task<Result()>>(std::forward<F>(f));
        auto future=task->get_future();
        {
            std::lock_guard lock(meta_mutex_);
            if(meta_closing_ || meta_jobs_.size()>=8192)throw std::runtime_error("Disk queue capacity exceeded");
            meta_jobs_.emplace_back([this,task]{(*task)();notify_coalesced();});
        }
        meta_ready_.notify_one();
        return future;
    }
    template<class F>void submit_slot_meta(size_t bytes,WriteSlot* slot,F&& f){
        slot->error=nullptr;
        slot->xxh64=0;
        slot->state.store(WriteSlot::PENDING,std::memory_order_release);
        {
            std::lock_guard lock(meta_mutex_);
            if(meta_closing_ || meta_jobs_.size()>=8192){
                slot->state.store(WriteSlot::IDLE,std::memory_order_release);
                throw std::runtime_error("Disk queue capacity exceeded");
            }
            pending_write_jobs_.fetch_add(1,std::memory_order_relaxed);
            if(bytes)pending_write_bytes_.fetch_add(bytes,std::memory_order_relaxed);
            meta_jobs_.emplace_back([this,slot,bytes,fn=std::forward<F>(f)]() mutable {
                uint8_t done_state=WriteSlot::OK;
                try{
                    slot->xxh64=fn();
                }catch(...){
                    slot->error=std::current_exception();
                    done_state=WriteSlot::ERR;
                }
                if(bytes)pending_write_bytes_.fetch_sub(bytes,std::memory_order_relaxed);
                pending_write_jobs_.fetch_sub(1,std::memory_order_relaxed);
                finish_slot(slot,done_state);
            });
        }
        meta_ready_.notify_one();
    }
    void submit_fast_write(FILE* file,uint64_t offset,const char* data,size_t length,WriteSlot* slot){
        slot->offset=offset;
        slot->length=static_cast<uint32_t>(length);
        slot->xxh64=0;
        slot->error=nullptr;
        slot->state.store(WriteSlot::PENDING,std::memory_order_release);
        {
            std::lock_guard lock(write_mutex_);
            if(write_closing_ || fast_write_jobs_.size()+write_jobs_.size()>=8192){
                slot->state.store(WriteSlot::IDLE,std::memory_order_release);
                throw std::runtime_error("Write pool capacity exceeded");
            }
            pending_write_jobs_.fetch_add(1,std::memory_order_relaxed);
            if(length)pending_write_bytes_.fetch_add(length,std::memory_order_relaxed);
            fast_write_jobs_.push_back(FastWriteJob{file,offset,data,length,slot});
        }
        write_ready_.notify_one();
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
            if(write_closing_ || fast_write_jobs_.size()+write_jobs_.size()>=8192)throw std::runtime_error("Write pool capacity exceeded");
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
                notify_coalesced();
            });
        }
        write_ready_.notify_one();
        return future;
    }
    void wait_slot(WriteSlot& slot){
        if(slot.state.load(std::memory_order_acquire)!=WriteSlot::PENDING)return;
        std::unique_lock lk(slot_done_mutex_);
        slot_waiters_.fetch_add(1,std::memory_order_seq_cst);
        slot_done_cv_.wait(lk,[&]{return slot.state.load(std::memory_order_seq_cst)!=WriteSlot::PENDING;});
        slot_waiters_.fetch_sub(1,std::memory_order_relaxed);
    }
    size_t pending_write_bytes() const noexcept {return pending_write_bytes_.load(std::memory_order_relaxed);}
    size_t pending_write_jobs() const noexcept {return pending_write_jobs_.load(std::memory_order_relaxed);}
private:
    struct FastWriteJob {
        FILE* file;
        uint64_t offset;
        const char* data;
        size_t length;
        WriteSlot* slot;
    };
    void notify_coalesced(){
        if(!notify_)return;
        const bool was_pending=wakeup_pending_.exchange(true,std::memory_order_seq_cst);
        if(!was_pending && reactor_sleeping_.load(std::memory_order_seq_cst))notify_();
    }
    void finish_slot(WriteSlot* slot,uint8_t done_state){
        slot->state.store(done_state,std::memory_order_seq_cst);
        if(slot_waiters_.load(std::memory_order_seq_cst)>0){
            std::lock_guard lk(slot_done_mutex_);
            slot_done_cv_.notify_all();
        }
        notify_coalesced();
    }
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
            FastWriteJob fast{};
            bool has_fast=false;
            std::function<void()> job;
            {
                std::unique_lock lock(write_mutex_);
                write_ready_.wait(lock,[this]{return write_closing_ || !fast_write_jobs_.empty() || !write_jobs_.empty();});
                if(fast_write_jobs_.empty() && write_jobs_.empty() && write_closing_)return;
                if(!fast_write_jobs_.empty()){
                    fast=fast_write_jobs_.front();
                    fast_write_jobs_.pop_front();
                    has_fast=true;
                }else{
                    job=std::move(write_jobs_.front());
                    write_jobs_.pop_front();
                }
            }
            if(has_fast){
                uint8_t done_state=WriteSlot::OK;
                try{
                    td::write_target_at(fast.file,fast.offset,fast.data,fast.length);
                    fast.slot->xxh64=td::block_digest_u64(std::string_view(fast.data,fast.length));
                }catch(...){
                    fast.slot->error=std::current_exception();
                    done_state=WriteSlot::ERR;
                }
                if(fast.length)pending_write_bytes_.fetch_sub(fast.length,std::memory_order_relaxed);
                pending_write_jobs_.fetch_sub(1,std::memory_order_relaxed);
                finish_slot(fast.slot,done_state);
            }else{
                job();
            }
        }
    }
    std::function<void()> notify_;
    std::atomic<bool> wakeup_pending_{false};
    std::atomic<bool> reactor_sleeping_{false};

    std::mutex meta_mutex_;
    std::condition_variable meta_ready_;
    std::deque<std::function<void()>> meta_jobs_;
    bool meta_closing_=false;
    std::thread meta_worker_;

    std::mutex write_mutex_;
    std::condition_variable write_ready_;
    std::deque<FastWriteJob> fast_write_jobs_;
    std::deque<std::function<void()>> write_jobs_;
    bool write_closing_=false;
    std::vector<std::thread> write_workers_;
    std::atomic<size_t> pending_write_bytes_{0};
    std::atomic<size_t> pending_write_jobs_{0};

    std::mutex slot_done_mutex_;
    std::condition_variable slot_done_cv_;
    std::atomic<uint32_t> slot_waiters_{0};
};
}
