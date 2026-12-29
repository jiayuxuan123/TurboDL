#include <turbodl/engine.h>
#include "resources.hpp"
#include "io_queue.hpp"
#include "scheduler.hpp"
#include "adaptive.hpp"
#include "fast_http.hpp"
#include "ed2k/verify.hpp"
#include "storage.hpp"
#include "torrent.hpp"
#include "media.hpp"
#include <curl/curl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#ifndef TD_ENGINE_VERSION
#define TD_ENGINE_VERSION "0.8.3-beta.1"
#endif
namespace {
using Clock=std::chrono::steady_clock;
thread_local std::string g_last_error;
inline void clear_last_error(){g_last_error.clear();}
inline void set_last_error(std::string_view msg){g_last_error.assign(msg.data(),msg.size());}
using Headers=std::vector<std::pair<std::string,std::string>>;
constexpr uint64_t max_offset=static_cast<uint64_t>(INT64_MAX);
std::string allowed_protocols(){
    static const std::string value=[]{
        const auto* info=curl_version_info(CURLVERSION_NOW);
        std::set<std::string> available;
        if(info && info->protocols)for(auto protocol=info->protocols;*protocol;++protocol)available.emplace(*protocol);
        std::string result;
        for(const auto* protocol:{"http","https","ftp","sftp"}){
            if(!available.contains(protocol))continue;
            if(!result.empty())result+=',';
            result+=protocol;
        }
        return result.empty()?std::string("http"):result;
    }();
    return value;
}
bool terminal(uint32_t s){return s==TD_COMPLETED || s==TD_FAILED || s==TD_CANCELLED;}
std::string lower(std::string s){for(auto& c:s)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return s;}
std::string trim(std::string s){auto a=s.find_first_not_of(" \t\r\n");return a==std::string::npos?"":s.substr(a,s.find_last_not_of(" \t\r\n")-a+1);}
template<size_t N>void text(char(&dst)[N],std::string_view value){auto n=std::min(N-1,value.size());std::memcpy(dst,value.data(),n);dst[n]=0;}
td::fs::path path_of(std::string_view s){return td::native_path(td::fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()),s.size())));}
std::string url_part(const std::string& url,CURLUPart part){
    auto* u=curl_url();if(!u)throw std::bad_alloc();char* p=nullptr;std::string result;
    if(curl_url_set(u,CURLUPART_URL,url.c_str(),0)==CURLUE_OK && curl_url_get(u,part,&p,CURLU_DEFAULT_PORT)==CURLUE_OK)result=p;
    curl_free(p);curl_url_cleanup(u);return result;
}
std::string origin(const std::string& url){return lower(url_part(url,CURLUPART_SCHEME)+"://"+url_part(url,CURLUPART_HOST)+":"+url_part(url,CURLUPART_PORT));}
bool http_url(const std::string& url){auto scheme=lower(url_part(url,CURLUPART_SCHEME));return scheme=="http" || scheme=="https";}
bool url_ok(const std::string& url){auto scheme=lower(url_part(url,CURLUPART_SCHEME));return (scheme=="http" || scheme=="https" || scheme=="ftp" || scheme=="sftp") && !url_part(url,CURLUPART_HOST).empty() && url_part(url,CURLUPART_USER).empty() && url_part(url,CURLUPART_PASSWORD).empty();}
Headers copy_headers(const td_header* headers,uint32_t count){
    if(count>64 || (count && !headers))throw std::invalid_argument("Invalid headers");Headers result;
    for(uint32_t i=0;i<count;++i){if(!headers[i].name || !headers[i].value)throw std::invalid_argument("Invalid header");std::string name=headers[i].name,value=headers[i].value;auto key=lower(name);if(name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=std::string::npos || value.find_first_of("\r\n")!=std::string::npos || key=="range" || key=="if-range" || key=="host" || key=="content-length" || key=="accept-encoding")throw std::invalid_argument("Invalid header");result.emplace_back(name,value);}
    return result;
}
std::string redirect_url(const std::string& base,const std::string& location){
    auto* u=curl_url();if(!u)throw std::bad_alloc();char* p=nullptr;std::string result;
    if(curl_url_set(u,CURLUPART_URL,base.c_str(),0)==CURLUE_OK && curl_url_set(u,CURLUPART_URL,location.c_str(),0)==CURLUE_OK && curl_url_get(u,CURLUPART_URL,&p,0)==CURLUE_OK)result=p;
    curl_free(p);curl_url_cleanup(u);return result;
}
bool number(const std::string& s,uint64_t& n){auto [p,e]=std::from_chars(s.data(),s.data()+s.size(),n);return e==std::errc{} && p==s.data()+s.size() && n<=max_offset;}
void curl_ready(){static const int initialized=[](){if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)throw std::runtime_error("curl initialization failed");return 1;}();(void)initialized;}
bool public_v4(uint32_t ip){return (ip>>24)!=0 && (ip>>24)!=10 && (ip>>24)!=127 && (ip>>16)!=0xa9fe && (ip>>20)!=0xac1 && (ip>>16)!=0xc0a8 && (ip>>22)!=0x191 && (ip>>28)<14;}
bool public_v6(const unsigned char* b,bool test_loopback){
    bool zero=std::all_of(b,b+15,[](auto c){return c==0;});
    if(zero)return test_loopback && b[15]==1;
    if(std::all_of(b,b+10,[](auto c){return c==0;}) && b[10]==255 && b[11]==255){
        uint32_t v=(uint32_t(b[12])<<24)|(uint32_t(b[13])<<16)|(uint32_t(b[14])<<8)|b[15];
        return public_v4(v) || (test_loopback && (v>>24)==127);
    }
    return (b[0]&0xe0)==0x20 && !(b[0]==0x20 && b[1]==0x01 && b[2]==0x0d && b[3]==0xb8);
}
bool socket_allowed(curl_sockaddr* a,bool test_loopback){
    if(a->family==AF_INET){auto ip=ntohl(reinterpret_cast<sockaddr_in*>(&a->addr)->sin_addr.s_addr);return public_v4(ip) || (test_loopback && (ip>>24)==127);}
    if(a->family!=AF_INET6)return false;
    return public_v6(reinterpret_cast<sockaddr_in6*>(&a->addr)->sin6_addr.s6_addr,test_loopback);
}
uint16_t sockaddr_port(const curl_sockaddr* a){
    if(a->family==AF_INET)return ntohs(reinterpret_cast<const sockaddr_in*>(&a->addr)->sin_port);
    if(a->family==AF_INET6)return ntohs(reinterpret_cast<const sockaddr_in6*>(&a->addr)->sin6_port);
    return 0;
}
uint16_t proxy_port_of(const std::string& proxy){
    std::string normalized=proxy;
    if(normalized.find("://")==std::string::npos)normalized="http://"+normalized;
    auto port_str=url_part(normalized,CURLUPART_PORT);
    uint64_t p=0;
    if(!port_str.empty() && number(port_str,p) && p>0 && p<=65535)return static_cast<uint16_t>(p);
    auto scheme=lower(url_part(normalized,CURLUPART_SCHEME));
    if(scheme.starts_with("socks"))return 1080;
    return 1080;
}
bool url_host_allowed(const std::string& url,bool test_loopback){
    auto host=lower(url_part(url,CURLUPART_HOST));
    if(host.empty())return false;
    while(!host.empty() && host.back()=='.')host.pop_back();
    if(host.size()>=2 && host.front()=='[' && host.back()==']')host=host.substr(1,host.size()-2);
    if(host.empty())return false;
    if(test_loopback)return true;
    if(host=="localhost" || host.ends_with(".localhost") || host.ends_with(".local") || host.ends_with(".internal"))return false;
    in_addr v4{};
    if(inet_pton(AF_INET,host.c_str(),&v4)==1){
        return public_v4(ntohl(v4.s_addr));
    }
    in6_addr v6{};
    if(inet_pton(AF_INET6,host.c_str(),&v6)==1){
        return public_v6(v6.s6_addr,false);
    }
    return true;
}
struct Request;
struct RangeRetry {
    uint32_t attempts=0;
    uint64_t end=0;
    Clock::time_point ready_at{};
};
struct Source {
    std::string url,representation;
    Headers headers;
    uint32_t redirects=0,failures=0;
    bool disabled=false;
    bool is_http=false,is_ftp=false,is_sftp=false;
    std::string cached_origin{},cached_identity{},cached_budget_key{};
    uint32_t rate_limit_attempts=0,rate_limit_ceiling=0,clean_completions_since_limit=0;
    Clock::time_point last_rate_limit_wave{},last_ceiling_raise{};
};
struct ResumeIdentityError:std::runtime_error {using std::runtime_error::runtime_error;};
struct Task {
    uint64_t id=0;
    uint64_t task_lease=0;
    std::mutex mutex;
    td_snapshot view{};
    td_http_metrics metrics{};
    td_transfer_stats stats{};
    Clock::time_point submitted_at=Clock::now();
    std::atomic<uint32_t> command{0};
    std::atomic<uint32_t> atomic_state{TD_QUEUED};
    std::string url,target,key,expected,etag,validator_origin,username,password,proxy,ca_bundle,known_hosts,public_key,private_key,doh,cooldown_group,representation_id;
    std::string replacement_url;
    Headers replacement_headers;
    std::string replacement_representation;
    std::string authentication_origin;
    std::string caller_group;
    bool source_replaced=false;
    bool source_was_replaced=false;
    bool overlap_verified=false;
    Headers headers;
    std::vector<Source> sources;
    size_t next_source=0;
    uint32_t connections=1,connect_ms=10000,read_ms=30000,redirects=0,retry_count=3,host_limit=512,http_version=0;
    std::map<uint64_t,RangeRetry> range_retries;
    uint64_t window=1048576,checkpoint_bytes=0;
    int64_t checkpoint_total=-1;
    uint64_t source_offset=0,maximum_bytes=0;
    int64_t source_length=-1;
    int64_t total=-1;
    int64_t expected_length=-1;
    bool prepared=false,identity_checked=false,range_supported=false,loopback=false,whole_file=false,checkpoint_failed=false,session_range_allowed=false,disk_space_checked=false,preallocated=false;
    std::atomic<uint64_t> task_speed_limit{0};
    double task_tokens=0;
    Clock::time_point task_token_time=Clock::now();
    bool reserve_speed(uint64_t bytes){
        const auto limit=task_speed_limit.load(std::memory_order_relaxed);
        if(!limit)return td::process_resources().receive(bytes);
        const auto now=Clock::now();
        const double capacity=std::max(16384.0,static_cast<double>(limit)/10.0);
        task_tokens=std::min(capacity,task_tokens+std::chrono::duration<double>(now-task_token_time).count()*static_cast<double>(limit));
        task_token_time=now;
        if(task_tokens<static_cast<double>(bytes) || !td::process_resources().receive(bytes))return false;
        task_tokens-=static_cast<double>(bytes);
        return true;
    }
    bool restart_unverifiable=false,internal=false,media=false,insecure_tls=false;
    bool has_proxy=false,skip_final_hash=false,auto_concurrency=false,slow_start=false,dynamic_split=true,tail_assist=true;
    std::atomic<bool> has_pending_policy{false};
    td_task_policy_update pending_policy{};
    uint16_t proxy_port=0;
    td::AdaptiveSlots adaptive;
    std::optional<td::ed2k::Ed2kFileLink> ed2k;
    Clock::time_point last_progress_emit{};
    uint32_t rejected_ranges=0;
    std::map<uint64_t,uint32_t> throttled_reclaims;
    uint32_t total_throttled_reclaims=0;
    std::set<uint64_t> fresh_connect_offsets;
    std::set<uint64_t> stale_reuse_retried;
    td::MediaOptions media_options;
    std::unique_ptr<td::MediaJob> media_job;
    td_media_details media_details{};
    std::atomic<bool> finish_media{false};
    std::unique_ptr<td::FastHttpSession> fast_http;
    bool fast_http_fallback=false;
    std::string fast_stream_sha256;
    bool fast_stream_sha256_valid=false;
    uint64_t fast_base_wire=0,fast_base_reqs=0,fast_base_fin=0,fast_base_newc=0,fast_base_dns=0,fast_base_conn=0,fast_base_fb=0,fast_base_tails=0;
    FILE* file=nullptr;
    std::unique_ptr<td::FileLock> lock;
    td::Coverage coverage;
    td::Coverage occupied_scratch;
    std::vector<td::BlockDigest> pending;
    std::unique_ptr<td::Sha256State> stream_hash;
    uint64_t stream_hash_offset=0;
    std::atomic<bool> stream_hash_valid{false};
    bool transfer_started=false;
    Clock::time_point next_stall_check{},next_adaptive_check{};
    uint32_t adaptive_cached_ceiling=0;
    std::vector<std::unique_ptr<Request>> requests;
    std::map<std::string,td::SourceEstimate> speeds;
    uint64_t network_epoch=0;
    std::future<std::string> io;
    uint32_t io_purpose=0,failure_code=0;
    std::string failure_message;
    uint64_t committing_bytes=0;
    int64_t committing_total=-1;
    bool torrent=false;
    td::TorrentOptions torrent_options;
    std::unique_ptr<td::TorrentJob> torrent_job;
    std::vector<std::pair<std::string,uint16_t>> peer_requests;
    Clock::time_point retry_at{},checkpoint_at=Clock::now();
    ~Task(){
        // Request destructors wait for their disk futures. Drain them before
        // releasing the FILE* they captured; member destruction alone would
        // close the file first on an abnormal shutdown path.
        fast_http.reset();requests.clear();media_job.reset();torrent_job.reset();
        if(file)std::fclose(file);if(task_lease)td::process_resources().release_task(task_lease);
    }
};
struct Request {
    ::td_engine* engine=nullptr;
    Task* task=nullptr;
    CURL* easy=nullptr;
    curl_slist* curl_headers=nullptr;
    td::Range assigned{};
    uint64_t cursor=0,body_bytes=0,header_bytes=0,retry_ms=0;
    uint64_t response_end=0;
    std::string url,source_origin,source_identity,budget_key,etag,location,range_value,content_range;
    Headers headers;
    Request(Task& owner,::td_engine& eng,size_t capacity)
        :engine(&eng),task(&owner),blocks{nullptr,nullptr},block_capacity(capacity){}
    std::array<std::unique_ptr<char[]>,2> blocks;
    const size_t block_capacity;
    std::array<td::WriteSlot,2> writes;
    std::array<size_t,2> write_bytes{0,0};
    size_t block_index=0,block_used=0,paused_bytes=0;
    uint32_t error=0,redirects=0,task_slots=1;
    long status=0;
    std::string message;
    bool headers_ready=false,redirect=false,paused=false,restart_whole=false,retry_416=false,http=true;
    bool empty_representation=false;
    bool is_overlap_probe=false;
    std::vector<char> probe_expected;
    std::vector<char> probe_received;
    bool reused_connection=false;
    bool address_rejected=false,address_allowed=false;
    bool forbid_reuse=false,redispatched=false;
    uint8_t tail_splits=0;
    bool open_ended=false;
    Clock::time_point started_at=Clock::now(),first_byte_at{},sample_at{},last_body_at{},last_tail_split_at{},block_started_at{},paused_at{};
    Clock::time_point headers_at{},resume_at{};
    Clock::duration paused_total{};
    uint64_t sampled_bytes=0,last_clock_bytes=0;
    double bytes_per_second=0;
    uint64_t lease_id=0;
    size_t source_index=0;
    bool network_done=false;
    CURLcode network_result=CURLE_OK;
    uint64_t generation=0;
    ~Request();
};
void cache_source(const Task& task,Source& source){
    auto scheme=lower(url_part(source.url,CURLUPART_SCHEME));
    source.is_http=(scheme=="http" || scheme=="https");
    source.is_ftp=(scheme=="ftp");
    source.is_sftp=(scheme=="sftp");
    source.cached_origin=origin(source.url);
    source.cached_identity=source.cached_origin+":"+td::sha256(source.representation.empty()?source.url:"host:"+source.representation)+":"+task.cooldown_group+":"+std::to_string(task.source_offset)+":"+std::to_string(task.source_length);
    source.cached_budget_key=source.cached_origin+":"+task.cooldown_group;
}
}

extern "C" {static int32_t submit_task(td_engine*,const td_task_options*,td_task_id*,const td::MediaOptions*,bool,const char* = nullptr);}

struct td_engine {
    std::mutex mutex;
    std::map<uint64_t,std::shared_ptr<Task>> tasks;
    std::deque<td_event> events;
    std::condition_variable event_ready;
    std::atomic<bool> stopping{false},network_changed{false};
    std::atomic<uint64_t> network_epoch{0};
    bool write_backpressured=false;
    std::thread reactor;
    td::fs::path directory;
    std::unique_ptr<td::Journal> journal;
    td::IoQueue disk;
    CURLM* multi=nullptr;
    bool dispatch_ready=false;
    std::atomic<uint32_t> max_tasks{3};
    uint32_t flags=0;
    uint32_t max_connections=64;
    uint64_t buffer_budget=0;
    uint64_t next_id=0,sequence=0,domain_id=0,rotation=0;
    std::mutex pool_mutex;
    std::vector<std::pair<size_t,std::unique_ptr<char[]>>> buffer_pool;
    size_t buffer_pool_bytes=0;
    std::vector<CURL*> idle_easies;
    std::vector<std::shared_ptr<Task>> loop_tasks;
    std::atomic<uint64_t> tasks_version{0};
    uint64_t cached_tasks_version=UINT64_MAX;

    explicit td_engine(const td_engine_options& o):directory(path_of(o.checkpoint_directory)),disk([this]{if(multi)curl_multi_wakeup(multi);}),max_tasks(o.max_active_tasks),flags(o.flags),max_connections(o.max_total_connections),buffer_budget(o.buffer_budget_bytes){
        td::fs::create_directories(directory);
        journal=std::make_unique<td::Journal>(directory/"checkpoints.sqlite3");
        multi=curl_multi_init();if(!multi)throw std::runtime_error("HTTP loop initialization failed");
        curl_multi_setopt(multi,CURLMOPT_MAX_TOTAL_CONNECTIONS,static_cast<long>(o.max_total_connections));
        curl_multi_setopt(multi,CURLMOPT_MAXCONNECTS,std::min<long>(static_cast<long>(o.max_total_connections),512L));
        domain_id=td::process_resources().join(o.max_total_connections,o.buffer_budget_bytes,o.struct_size>=sizeof(o)?o.global_speed_limit_bytes_per_second:0,o.max_active_tasks,[this]{curl_multi_wakeup(multi);});
        try{reactor=std::thread([this]{run();});}catch(...){td::process_resources().leave(domain_id);curl_multi_cleanup(multi);throw;}
    }
    ~td_engine(){
        stopping=true;if(multi)curl_multi_wakeup(multi);
        if(reactor.joinable())reactor.join();
        tasks.clear();loop_tasks.clear();disk.close();
        for(auto* easy:idle_easies)curl_easy_cleanup(easy);
        idle_easies.clear();
        {std::lock_guard l(pool_mutex);buffer_pool.clear();buffer_pool_bytes=0;}
        td::process_resources().leave(domain_id);
        curl_multi_cleanup(multi);multi=nullptr;
    }
    std::unique_ptr<char[]> acquire_buffer(size_t capacity){
        {
            std::lock_guard l(pool_mutex);
            for(auto it=buffer_pool.begin();it!=buffer_pool.end();++it){
                if(it->first==capacity){
                    auto buf=std::move(it->second);
                    buffer_pool_bytes-=capacity;
                    *it=std::move(buffer_pool.back());
                    buffer_pool.pop_back();
                    return buf;
                }
            }
        }
        return std::make_unique_for_overwrite<char[]>(capacity);
    }
    void recycle_buffer(size_t capacity,std::unique_ptr<char[]> buf)noexcept{
        if(!buf || capacity==0 || stopping.load(std::memory_order_relaxed))return;
        const size_t max_bytes=static_cast<size_t>(std::clamp<uint64_t>(buffer_budget/16,512ULL*1024,2ULL*1024*1024));
        constexpr size_t max_slabs=16;
        std::lock_guard l(pool_mutex);
        if(buffer_pool.size()>=max_slabs || buffer_pool_bytes+capacity>max_bytes)return;
        buffer_pool_bytes+=capacity;
        buffer_pool.emplace_back(capacity,std::move(buf));
    }
    void trim_idle_pools() noexcept {
        {
            std::lock_guard l(pool_mutex);
            if(!buffer_pool.empty()){
                buffer_pool.clear();
                buffer_pool_bytes=0;
            }
        }
        while(idle_easies.size()>4){
            curl_easy_cleanup(idle_easies.back());
            idle_easies.pop_back();
        }
    }
    uint64_t write_backpressure_ceiling() const noexcept {
        return std::clamp<uint64_t>(buffer_budget/2,4ULL*1024*1024,24ULL*1024*1024);
    }
    uint64_t write_resume_low_watermark() const noexcept {
        return (write_backpressure_ceiling()*3)/4;
    }
    bool backpressure_blocks_resume() noexcept {
        const auto pending=disk.pending_write_bytes();
        const auto high=write_backpressure_ceiling();
        if(pending>=high){write_backpressured=true;return true;}
        if(write_backpressured){
            if(pending<=write_resume_low_watermark())write_backpressured=false;
            else return true;
        }
        return false;
    }
    void fill_tasks(std::vector<std::shared_ptr<Task>>& out){
        out.clear();
        std::lock_guard l(mutex);
        out.reserve(tasks.size());
        for(auto& [id,t]:tasks){(void)id;out.push_back(t);}
    }
    std::vector<std::shared_ptr<Task>> list(){std::vector<std::shared_ptr<Task>> result;fill_tasks(result);return result;}
    uint32_t state_of(const Task& t) const noexcept {return t.atomic_state.load(std::memory_order_acquire);}
    void emit(Task& t,uint32_t kind){
        if(t.internal)return;
        td_event e{};e.struct_size=sizeof(e);e.abi_version=TD_ABI_VERSION;e.kind=kind;
        {std::lock_guard l(t.mutex);e.snapshot=t.view;}
        std::lock_guard l(mutex);e.sequence=++sequence;
        if(kind==TD_EVENT_PROGRESS)std::erase_if(events,[&](const auto& old){return old.kind==TD_EVENT_PROGRESS && old.snapshot.task_id==t.id;});
        if(events.size()>=2048){auto it=std::find_if(events.begin(),events.end(),[](auto& old){return !terminal(old.snapshot.state);});if(it==events.end())return;events.erase(it);}
        events.push_back(e);
        event_ready.notify_one();
    }
    void state(Task& t,uint32_t value,uint32_t error=0,std::string_view message={}){
        t.transfer_started=value==TD_TRANSFERRING;
        t.atomic_state.store(value,std::memory_order_release);
        {std::lock_guard l(t.mutex);t.view.state=value;t.view.error=error;text(t.view.message,message);}
        emit(t,TD_EVENT_STATE);
    }
    std::vector<curl_off_t> connection_sample;
    void refresh_http_metrics(Task& t){
        connection_sample.clear();uint32_t streams=0,versions=0;
        for(const auto& request:t.requests)if(request->easy && request->http){
            curl_off_t id=-1;long version=0;
            curl_easy_getinfo(request->easy,CURLINFO_CONN_ID,&id);curl_easy_getinfo(request->easy,CURLINFO_HTTP_VERSION,&version);
            if(id>=0)connection_sample.push_back(id);
            if(version==CURL_HTTP_VERSION_3)versions|=4;else if(version==CURL_HTTP_VERSION_2_0)versions|=2;else if(version)versions|=1;
            if(version)++streams;
        }
        std::sort(connection_sample.begin(),connection_sample.end());
        const auto end=std::unique(connection_sample.begin(),connection_sample.end());
        std::lock_guard l(t.mutex);
        t.metrics.active_streams=streams;t.metrics.active_connections=static_cast<uint32_t>(end-connection_sample.begin());t.metrics.peak_connections=std::max(t.metrics.peak_connections,t.metrics.active_connections);t.metrics.negotiated_versions|=versions;
    }
    static bool pending_writes(const Request& r){
        return std::any_of(r.writes.begin(),r.writes.end(),[](const auto& write){return write.valid();});
    }
    static bool block_available(const Request& r){
        return r.block_index<r.writes.size() && !r.writes[r.block_index].valid();
    }
    static bool can_resume_write(const Request& r){
        if(!r.paused || !r.easy || !block_available(r))return false;
        if(r.resume_at!=Clock::time_point{} && Clock::now()<r.resume_at)return false;
        if(r.engine && r.engine->backpressure_blocks_resume())return false;
        return r.paused_bytes<=r.block_capacity-r.block_used || !r.writes[1-r.block_index].valid();
    }
    static void select_block(Request& r){
        if(r.block_used)return;
        for(size_t i=0;i<r.writes.size();++i)if(!r.writes[i].valid()){r.block_index=i;return;}
    }
    void flush(Request& r){
        if(!r.block_used){select_block(r);return;}
        if(!block_available(r))return;
        auto slot=r.block_index;
        auto offset=r.cursor-r.block_used;auto length=r.block_used;auto* data=r.blocks[slot].get();auto* file=r.task->file;auto* task=r.task;
        auto& ws=r.writes[slot];
        ws.offset=offset;ws.length=static_cast<uint32_t>(length);
        if(task->stream_hash_valid.load(std::memory_order_relaxed)){
            disk.submit_slot_meta(length,&ws,[offset,length,data,file,task]{
                td::write_target_at(file,offset,data,length);
                if(task->stream_hash_valid.load(std::memory_order_relaxed)){
                    std::lock_guard lock(task->mutex);
                    if(task->stream_hash && task->stream_hash_offset==offset){
                        task->stream_hash->update(data,length);task->stream_hash_offset+=length;
                    }else task->stream_hash_valid.store(false,std::memory_order_relaxed);
                }
                return td::block_digest_u64(std::string_view(data,length));
            });
        }else{
            disk.submit_fast_write(file,offset,data,length,&ws);
        }
        r.write_bytes[slot]=length;
        r.block_used=0;r.block_started_at={};select_block(r);
    }
    void append_payload(Request& r,const char* data,size_t length){
        while(length){
            if(!r.blocks[r.block_index])r.blocks[r.block_index]=acquire_buffer(r.block_capacity);
            if(r.block_used==0)r.block_started_at=Clock::now();
            const size_t copied=std::min(length,r.block_capacity-r.block_used);
            std::memcpy(r.blocks[r.block_index].get()+r.block_used,data,copied);
            r.block_used+=copied;r.cursor+=copied;r.body_bytes+=copied;
            if(r.block_used==r.block_capacity)flush(r);
            data+=copied;length-=copied;
        }
    }
    static uint64_t live_bytes(const Task& t){
        uint64_t bytes=t.coverage.bytes();
        for(const auto& r:t.requests)bytes+=r->block_used+r->write_bytes[0]+r->write_bytes[1];
        return bytes;
    }
    bool collect_write(Request& r,bool wait=false,bool publish_view=true){
        bool collected=false;
        for(size_t i=0;i<r.writes.size();++i){
            auto& ws=r.writes[i];
            if(!ws.valid())continue;
            if(!ws.ready()){
                if(!wait)continue;
                disk.wait_slot(ws);
            }
            const uint8_t st=ws.state.load(std::memory_order_acquire);
            const td::BlockDigest block{ws.offset,ws.length,ws.xxh64};
            auto err=std::move(ws.error);
            ws.state.store(td::WriteSlot::IDLE,std::memory_order_release);
            r.write_bytes[i]=0;
            if(st==td::WriteSlot::ERR){
                select_block(r);
                if(err)std::rethrow_exception(err);
                throw std::runtime_error("Destination write failed");
            }
            auto& t=*r.task;
            t.pending.push_back(block);
            t.coverage.add(block.offset,block.offset+block.length);
            if(r.blocks[i] && (r.network_done || (r.task_slots>16 && r.blocks[1-i]!=nullptr))){
                recycle_buffer(r.block_capacity,std::move(r.blocks[i]));
            }
            collected=true;
        }
        if(collected){
            select_block(r);
            if(publish_view){
                auto& t=*r.task;
                std::lock_guard lock(t.mutex);
                t.view.downloaded_bytes=t.coverage.bytes();
            }
        }
        return collected;
    }
    void detach(Request& r){
        if(r.easy){
            curl_off_t downloaded=0,dns=0,connected=0,tls=0,first=0;long connections=0,version=0;
            curl_easy_getinfo(r.easy,CURLINFO_SIZE_DOWNLOAD_T,&downloaded);
            curl_easy_getinfo(r.easy,CURLINFO_NAMELOOKUP_TIME_T,&dns);curl_easy_getinfo(r.easy,CURLINFO_CONNECT_TIME_T,&connected);
            curl_easy_getinfo(r.easy,CURLINFO_APPCONNECT_TIME_T,&tls);curl_easy_getinfo(r.easy,CURLINFO_STARTTRANSFER_TIME_T,&first);
            curl_easy_getinfo(r.easy,CURLINFO_NUM_CONNECTS,&connections);curl_easy_getinfo(r.easy,CURLINFO_HTTP_VERSION,&version);
            r.reused_connection=r.http && connections==0;
            {
                // A shortened range can commit the prefix of a callback even
                // when curl excludes that final callback from its byte counter.
                const auto wire=std::max(r.body_bytes,static_cast<uint64_t>(std::max<curl_off_t>(downloaded,0)));
                std::lock_guard l(r.task->mutex);r.task->view.wire_bytes+=wire;
                // The periodic metrics refresh stops once the last request
                // disappears. Publish zero in the same critical section.
                if(--r.task->view.active_requests==0){
                    r.task->metrics.active_streams=0;
                    r.task->metrics.active_connections=0;
                }
                if(r.http){auto& m=r.task->metrics;++m.finished_requests;m.new_connections+=static_cast<uint64_t>(std::max(connections,0L));
                    m.dns_microseconds_sum+=static_cast<uint64_t>(std::max<curl_off_t>(dns,0));
                    m.connect_microseconds_sum+=static_cast<uint64_t>(std::max<curl_off_t>(connected-dns,0));
                    m.tls_microseconds_sum+=static_cast<uint64_t>(std::max<curl_off_t>(tls-connected,0));
                    m.request_first_byte_microseconds_sum+=static_cast<uint64_t>(std::max<curl_off_t>(first,0));
                    if(version==CURL_HTTP_VERSION_3)m.negotiated_versions|=4;else if(version==CURL_HTTP_VERSION_2_0)m.negotiated_versions|=2;else if(version)m.negotiated_versions|=1;
                }
            }
            if(r.forbid_reuse)curl_easy_setopt(r.easy,CURLOPT_FORBID_REUSE,1L);
            curl_multi_remove_handle(multi,r.easy);
            if(!stopping.load(std::memory_order_relaxed) && idle_easies.size()<std::min<uint32_t>(64,max_connections)){
                idle_easies.push_back(r.easy);r.easy=nullptr;
            }else{
                curl_easy_cleanup(r.easy);r.easy=nullptr;
            }
        }
        if(r.curl_headers){curl_slist_free_all(r.curl_headers);r.curl_headers=nullptr;}
        if(r.lease_id)td::process_resources().release_connection(r.lease_id);
        r.network_done=true;
    }
    void stop_requests(Task& t)noexcept{
        if(t.fast_http){
            try{collect_fast_http(t);}catch(...){t.fast_http.reset();}
        }
        for(auto& r:t.requests){
            try{detach(*r);}catch(...){}
            try{flush(*r);}catch(...){}
            while(pending_writes(*r)){
                try{collect_write(*r,true);}catch(...){}
            }
            try{flush(*r);}catch(...){}
            while(pending_writes(*r)){
                try{collect_write(*r,true);}catch(...){}
            }
        }
        // Request destructors wait for any remaining disk futures. The target
        // file must stay open until this vector has been destroyed.
        t.requests.clear();
        try{refresh_http_metrics(t);}catch(...){}
    }
    void release_task(Task& t){if(t.task_lease)td::process_resources().release_task(t.task_lease);t.task_lease=0;}
    bool admit_task(Task& t){return td::process_resources().admit_task(t.task_lease);}
    void close_target(Task& t){if(t.file){std::fclose(t.file);t.file=nullptr;}t.lock.reset();t.prepared=false;t.preallocated=false;t.session_range_allowed=false;release_task(t);}
    void checkpoint(Task& t){
        if(!t.file)return;
        if(t.pending.empty() && t.coverage.bytes()==t.checkpoint_bytes && t.total==t.checkpoint_total)return;
        std::vector<td::BlockDigest> blocks;blocks.swap(t.pending);
        journal->save(t.key,{t.target,t.etag,t.expected,t.validator_origin,t.coverage.bytes(),t.total},blocks);
        t.checkpoint_bytes=t.coverage.bytes();t.checkpoint_total=t.total;t.checkpoint_at=Clock::now();
        std::lock_guard l(t.mutex);t.view.durable_bytes=t.checkpoint_bytes;
    }
    void fail(Task& t,uint32_t code,std::string_view message){
        if(t.command.load()!=0 && t.command.load()!=4)return;
        t.failure_code=code;t.failure_message=message;t.command=4;
    }
    void prepare(Task& t){
        auto path=path_of(t.target);if(!path.parent_path().empty())td::fs::create_directories(path.parent_path());
        auto lock_path=path;lock_path+=".turbodl.lock";
        if(td::fs::is_symlink(td::fs::symlink_status(lock_path)))throw std::runtime_error("Unsafe target lock");
        t.lock=std::make_unique<td::FileLock>(lock_path);
        auto saved=journal->load(t.key);bool exists=td::fs::exists(path);t.coverage.clear();t.pending.clear();
        t.adaptive={};
        t.adaptive_cached_ceiling=0;
        t.next_adaptive_check={};
        t.preallocated=false;
        t.speeds.clear();
        t.rejected_ranges=0;
        t.stale_reuse_retried.clear();
        t.stream_hash.reset();
        t.stream_hash_valid=false;
        t.stream_hash_offset=0;
        t.fast_http.reset();
        t.fast_http_fallback=false;
        t.fast_stream_sha256.clear();
        t.fast_stream_sha256_valid=false;
        if(saved){
            if(saved->target!=t.target)throw td::IntegrityError("Checkpoint owner changed");
            if(saved->expected!=t.expected){
                if(!saved->expected.empty() && !t.expected.empty()){
                    journal->reset_task(t.key,t.target,t.expected,t.source_length>=0?t.source_length:t.expected_length);
                    saved->etag.clear();saved->source_origin.clear();saved->durable=0;
                    saved->expected=t.expected;saved->total=t.source_length>=0?t.source_length:t.expected_length;
                }else{
                    throw td::IntegrityError("Checkpoint owner changed");
                }
            }
            if(t.expected_length>=0 && saved->total>=0 && saved->total!=t.expected_length)throw td::IntegrityError("Expected source length changed");
            t.total=saved->total>=0?saved->total:t.expected_length;
            t.etag=saved->etag;t.validator_origin=saved->source_origin;
            if(t.source_length>=0 && t.total!=t.source_length)throw td::IntegrityError("Source projection changed");
            std::vector<uint64_t> damaged;
            const bool primary_http=!t.sources.empty()?t.sources.front().is_http:http_url(t.url);
            auto verified=journal->verified_coverage(t.key,path,saved->durable,t.total,
                [this,&t]{return stopping.load() || t.command.load()!=0;},
                !t.expected.empty() && primary_http && !t.whole_file ? &damaged : nullptr);
            if(!verified)throw td::IntegrityError("Saved bytes failed integrity verification");
            if(!damaged.empty()){
                const auto invalid=saved->durable-verified->bytes();
                saved->durable=verified->bytes();
                journal->save(t.key,*saved,{},damaged);
                std::lock_guard guard(t.mutex);
                t.stats.invalidated_bytes+=invalid;
            }
            if(t.restart_unverifiable && saved->durable && saved->etag.empty() && saved->expected.empty() && (saved->total<0 || saved->durable<static_cast<uint64_t>(saved->total))){
                journal->erase(t.key);journal->save(t.key,{t.target,"",t.expected,"",0,t.source_length>=0?t.source_length:t.expected_length});
                t.total=t.source_length>=0?t.source_length:t.expected_length;t.etag.clear();t.validator_origin.clear();exists=false;
            }else{
                if(saved->durable && (saved->total<0 || saved->durable<static_cast<uint64_t>(saved->total)))t.whole_file=false;
                t.coverage=std::move(*verified);
            }
        }else{
            if(exists){
                if(!t.internal)throw std::runtime_error("Destination already exists without a matching checkpoint");
                // Only the engine-owned media staging area can have orphaned chunks.
                if(td::target_size(path)==0){
                    if(!td::fs::remove(path))throw std::runtime_error("Cannot clear unowned empty destination");
                }else{
                    auto orphan=path;orphan+=".orphan";
                    for(uint32_t i=1;td::fs::exists(orphan);++i){orphan=path;orphan+=".orphan."+std::to_string(i);}
                    td::fs::rename(path,orphan);
                }
                exists=false;
            }
            journal->save(t.key,{t.target,"",t.expected,"",0,t.source_length>=0?t.source_length:t.expected_length});t.total=t.source_length>=0?t.source_length:t.expected_length;t.etag.clear();t.validator_origin.clear();
        }
        t.file=td::open_target(path,exists && (!saved || saved->durable>0));if(!t.file)throw std::runtime_error("Destination open failed");
        bool complete=t.total>=0 && t.coverage.bytes()==static_cast<uint64_t>(t.total);
        bool same_source=saved && !t.sources.empty() && saved->source_origin==t.sources.front().cached_identity;
        if(saved && complete && t.expected.empty() && !same_source)throw ResumeIdentityError("Completed cache source identity changed");
        t.identity_checked=complete && same_source && t.restart_unverifiable;t.range_supported=false;t.session_range_allowed=false;t.checkpoint_bytes=t.coverage.bytes();
        t.checkpoint_total=exists && saved?saved->total:-1;
        std::lock_guard l(t.mutex);t.view.downloaded_bytes=t.coverage.bytes();t.view.durable_bytes=t.coverage.bytes();t.view.total_bytes=t.total;
        t.stats.reused_bytes=t.coverage.bytes();
        t.stats.range_bytes=0;
        t.stats.concurrency_target=0;
        t.stats.identity=t.expected.empty()?(t.etag.empty()?TD_UNVERIFIED:TD_VALIDATOR):TD_EXPECTED_SHA256;
    }
    static curl_socket_t socket_cb(void* user,curlsocktype,curl_sockaddr* address){
        auto& r=*static_cast<Request*>(user);
        const bool allowed=r.task->has_proxy
            ? (url_host_allowed(r.url,r.task->loopback) && (r.task->proxy_port==0 || sockaddr_port(address)==r.task->proxy_port || socket_allowed(address,r.task->loopback)))
            : socket_allowed(address,r.task->loopback);
        if(!allowed){
            r.address_rejected=true;
            return CURL_SOCKET_BAD;
        }
        r.address_allowed=true;
        auto sock=::socket(address->family,address->socktype,address->protocol);
#ifdef _WIN32
        if(sock!=CURL_SOCKET_BAD && r.task_slots<=16){
            int rcvbuf=r.task_slots<=4?(1024*1024):(512*1024);
            (void)::setsockopt(sock,SOL_SOCKET,SO_RCVBUF,reinterpret_cast<const char*>(&rcvbuf),sizeof(rcvbuf));
        }
#endif
        return sock;
    }
    static size_t header_cb(char* p,size_t a,size_t b,void* user){
        auto& r=*static_cast<Request*>(user);auto& t=*r.task;size_t n=a*b;
        try{
            r.header_bytes+=n;if(r.header_bytes>65536){r.error=TD_ERROR_HTTP;r.message="Response headers exceed limit";return 0;}
            std::string line(p,n);
            if(!r.http)return n;
            if(line.rfind("HTTP/",0)==0){auto i=line.find(' ');if(i==std::string::npos)return 0;uint64_t code=0;if(!number(line.substr(i+1,3),code))return 0;r.status=static_cast<long>(code);r.headers_ready=false;r.content_range.clear();r.etag.clear();r.location.clear();r.retry_ms=0;return n;}
            if(line!="\r\n"){
                auto i=line.find(':');if(i==std::string::npos)return n;auto key=lower(line.substr(0,i)),value=trim(line.substr(i+1));
                if(key=="etag")r.etag=value;
                else if(key=="location")r.location=value;
                else if(key=="content-range")r.content_range=value;
                else if(key=="retry-after"){uint64_t seconds=0;if(number(value,seconds))r.retry_ms=std::min<uint64_t>(seconds,86400)*1000;else{auto until=curl_getdate(value.c_str(),nullptr);auto now=std::time(nullptr);if(until>now)r.retry_ms=std::min<uint64_t>(static_cast<uint64_t>(until-now),86400)*1000;}}
                else if(key=="content-length" && r.status==200 && t.source_length<0){uint64_t length=0;if(!number(value,length))return 0;if(t.total>=0 && (t.coverage.bytes()>0 || t.expected_length>=0) && t.total!=static_cast<int64_t>(length)){r.error=TD_ERROR_SOURCE_CHANGED;r.message="Source length changed";}else t.total=static_cast<int64_t>(length);}
                return n;
            }
            r.headers_ready=true;
            r.headers_at=Clock::now();
            {std::lock_guard l(t.mutex);t.view.http_status=static_cast<uint32_t>(r.status);}
            if(r.status>=300 && r.status<400){r.redirect=true;return n;}
            if(r.status==416 && trim(r.content_range)=="bytes */0"){
                if(t.total>0 || t.expected_length>0 || t.coverage.bytes()>0 || r.assigned.begin>0){r.error=TD_ERROR_SOURCE_CHANGED;r.message="Source became empty; saved bytes retained";}
                else if(t.source_length>=0){r.error=TD_ERROR_RANGE;r.message="Projected range is unavailable";}
                else{r.empty_representation=true;r.assigned.end=0;r.response_end=0;t.total=0;t.identity_checked=true;std::lock_guard lock(t.mutex);t.view.total_bytes=0;}
                return n;
            }
            if(r.status==416 && t.source_length<0){
                unsigned long long cr_total=0;int cr_consumed=0;
                const auto cr=trim(r.content_range);
                const bool has_total=!cr.empty() && std::sscanf(cr.c_str(),"bytes */%llu%n",&cr_total,&cr_consumed)==1 && cr_consumed==static_cast<int>(cr.size());
                if(has_total && cr_total<=r.assigned.begin){
                    r.error=t.coverage.bytes()>0?TD_ERROR_SOURCE_CHANGED:TD_ERROR_RANGE;
                    r.message="Requested range exceeds current source size";
                }else if(t.coverage.bytes()==0 && !t.whole_file && r.assigned.begin==0){
                    r.restart_whole=true;
                }else if(t.coverage.bytes()>0 || has_total){
                    r.retry_416=true;
                }
                return n;
            }
            if(r.status<200 || r.status>=300){
                if(r.status==403 || r.status==404)r.forbid_reuse=true;
                return n;
            }
            if(r.status==206){
                unsigned long long start=0,end=0,total=0;int consumed=0;
                if(std::sscanf(r.content_range.c_str(),"bytes %llu-%llu/%llu%n",&start,&end,&total,&consumed)!=3 || consumed!=static_cast<int>(r.content_range.size()) || start!=t.source_offset+r.assigned.begin || end<start || end>=total || end>=t.source_offset+r.assigned.end || total>max_offset || (t.source_length>=0 && total<t.source_offset+static_cast<uint64_t>(t.source_length))){r.error=TD_ERROR_RANGE;r.message="Invalid Content-Range";}
                else if(t.total>=0 && t.source_length<0 && t.total!=static_cast<int64_t>(total)){r.error=TD_ERROR_SOURCE_CHANGED;r.message="Source length changed";}
                else{t.total=t.source_length>=0?t.source_length:static_cast<int64_t>(total);r.response_end=end+1-t.source_offset;r.assigned.end=r.response_end;t.range_supported=true;}
            }else if(r.status==200){
                if(t.source_length>=0 || r.assigned.begin>0 || t.coverage.bytes()>0){r.error=TD_ERROR_RANGE;r.message="Server ignored requested Range";}
                else{t.whole_file=true;t.range_supported=false;r.assigned.end=t.total>=0?static_cast<uint64_t>(t.total):max_offset;r.response_end=r.assigned.end;}
            }else{r.error=TD_ERROR_HTTP;r.message="Unexpected success response";}
            if(!r.error && (t.coverage.bytes()>0 || (t.identity_checked && r.status==206))){
                if(!t.etag.empty() && !r.etag.empty() && t.etag!=r.etag){
                    r.error=TD_ERROR_SOURCE_CHANGED;r.message="Source validator changed; saved bytes retained";
                }
            }
            if(!r.error && !r.is_overlap_probe && t.expected.empty()){
                const bool has_coverage=t.coverage.bytes()>0;
                const bool parallel_range=t.identity_checked && r.status==206;
                if((has_coverage || parallel_range) && !t.etag.empty() && t.etag!=r.etag){
                    r.error=TD_ERROR_SOURCE_CHANGED;r.message="Source validator changed";
                }else if((has_coverage || parallel_range) && (t.validator_origin!=r.source_identity || (t.etag.empty() && !t.session_range_allowed))){
                    r.error=TD_ERROR_IDENTITY_UNVERIFIABLE;r.message="Resume identity cannot be verified";
                }
            }
            if(!r.error && r.is_overlap_probe){
                if(r.status!=206){
                    r.error=TD_ERROR_RANGE;r.message="Server ignored requested Range";
                }
                {std::lock_guard l(t.mutex);t.view.total_bytes=t.total;}
                return n;
            }
            const bool allow_unvalidated_single_source=!t.whole_file && t.sources.size()==1 && (!t.representation_id.empty() || t.connections>1);
            if(!r.error && r.status==206 && !t.whole_file && t.coverage.bytes()==0 && t.expected.empty() && (r.etag.empty() || r.etag.rfind("W/",0)==0) && !allow_unvalidated_single_source)r.restart_whole=true;
            if(!r.error && !r.restart_whole){
                if(!t.internal && t.total>0 && !t.disk_space_checked && (!t.maximum_bytes || static_cast<uint64_t>(t.total)<=t.maximum_bytes)){
                    const auto existing=t.coverage.bytes();
                    const auto needed=static_cast<uint64_t>(t.total)>existing?static_cast<uint64_t>(t.total)-existing:0;
                    if(needed>0 && td::available_disk_space(path_of(t.target))<needed){
                        r.error=TD_ERROR_STORAGE;r.message="Insufficient disk space";return 0;
                    }
                    t.disk_space_checked=true;
                }
                if(!t.preallocated && t.file && t.total>=4LL*1024*1024){
                    td::preallocate_target(t.file,static_cast<uint64_t>(t.total));
                    t.preallocated=true;
                }
                if(t.etag.empty() && !r.etag.empty() && r.etag.rfind("W/",0)!=0)t.etag=r.etag;
                if(t.etag.empty() && t.expected.empty() && r.status==206 && t.coverage.bytes()==0 && allow_unvalidated_single_source)t.session_range_allowed=true;
                t.validator_origin=r.source_identity;
                t.identity_checked=true;
                r.engine->dispatch_ready=true;
            }
            {std::lock_guard l(t.mutex);t.view.total_bytes=t.total;}
            return n;
        }catch(...){r.error=TD_ERROR_HTTP;r.message="Malformed response headers";return 0;}
    }
    static size_t write_cb(char* p,size_t a,size_t b,void* user){
        auto& r=*static_cast<Request*>(user);auto& t=*r.task;size_t n=a*b;
        try{
            if(r.redirect)return n;
            if(r.empty_representation)return 0; // stop an irrelevant error body
            if(t.command.load()!=0 || r.error || r.restart_whole || !r.headers_ready || (r.http && (r.status<200 || r.status>=300)))return 0;
            if(!r.http && t.total<0){curl_off_t length=-1;curl_easy_getinfo(r.easy,CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,&length);if(length>=0 && static_cast<uint64_t>(length)<=max_offset-r.assigned.begin){t.total=static_cast<int64_t>(length+r.assigned.begin);std::lock_guard lock(t.mutex);t.view.total_bytes=t.total;}}
            if(r.cursor>r.assigned.end || (!r.tail_splits && n>r.assigned.end-r.cursor)){r.error=TD_ERROR_RANGE;r.message="Body exceeds requested extent";return 0;}
            const auto accepted=r.tail_splits?std::min<uint64_t>(n,r.assigned.end-r.cursor):n;
            if(t.maximum_bytes && (r.cursor>t.maximum_bytes || accepted>t.maximum_bytes-r.cursor)){r.error=TD_ERROR_POLICY;r.message="Response exceeds task byte limit";return 0;}
            if(r.is_overlap_probe){
                if(r.probe_received.size()+n>r.probe_expected.size()){
                    r.error=TD_ERROR_RANGE;r.message="Overlap probe exceeded requested extent";return 0;
                }
                r.probe_received.insert(r.probe_received.end(),p,p+n);
                r.cursor+=n;r.body_bytes+=n;
                return n;
            }
            if(!block_available(r) || (accepted>r.block_capacity-r.block_used && r.writes[1-r.block_index].valid())){
                r.engine->collect_write(r,false,false);
            }
            const bool disk_blocked=!block_available(r) ||
                (accepted>r.block_capacity-r.block_used && r.writes[1-r.block_index].valid()) ||
                r.engine->disk.pending_write_bytes()>=r.engine->write_backpressure_ceiling();
            if(disk_blocked || !t.reserve_speed(n)){
                if(!disk_blocked)r.resume_at=Clock::now()+std::chrono::milliseconds(2);
                if(!r.paused)r.paused_at=Clock::now();
                r.paused=true;r.paused_bytes=accepted;return CURL_WRITEFUNC_PAUSE;
            }
            r.engine->append_payload(r,p,accepted);
            if(r.first_byte_at==Clock::time_point{} || r.bytes_per_second<=1048576.0 || r.body_bytes-r.last_clock_bytes>=65536){
                auto now=Clock::now();
                r.last_body_at=now;
                r.last_clock_bytes=r.body_bytes;
                if(r.first_byte_at==Clock::time_point{}){r.first_byte_at=now;r.sample_at=now;}
                auto seconds=std::chrono::duration<double>(now-r.sample_at).count();
                if(seconds>=.08){
                    const double inst=static_cast<double>(r.body_bytes-r.sampled_bytes)/seconds;
                    r.bytes_per_second=r.bytes_per_second<=0.0?inst:(0.55*r.bytes_per_second+0.45*inst);
                    r.sampled_bytes=r.body_bytes;r.sample_at=now;
                }
                if(!t.transfer_started){
                    std::lock_guard l(t.mutex);
                    if(t.view.state!=TD_PAUSING){t.view.state=TD_TRANSFERRING;t.atomic_state.store(TD_TRANSFERRING,std::memory_order_release);}
                    if(!t.metrics.task_first_byte_microseconds)t.metrics.task_first_byte_microseconds=static_cast<uint64_t>(std::max<int64_t>(1,std::chrono::duration_cast<std::chrono::microseconds>(now-t.submitted_at).count()));
                    t.transfer_started=true;
                }
            }
            return accepted==n?n:0;
        }catch(...){r.error=TD_ERROR_STORAGE;r.message="Destination write failed";return 0;}
    }
    static int progress_cb(void* user,curl_off_t,curl_off_t,curl_off_t,curl_off_t){return static_cast<Request*>(user)->task->command.load()!=0;}
    void start(Task& t,td::Range range,bool is_overlap_probe=false,std::vector<char> probe_expected={}){
        const auto budget=td::process_resources().buffer_ceiling();
        constexpr auto legacy_minimum=td::ResourceDomain::request_buffer_bytes;
        if(budget<legacy_minimum)return;
        const auto slots=t.sources.size()==1?std::min(t.connections,t.host_limit):t.connections;
        // High fan-out on tighter budgets (e.g. 256/512 connections under 16-32 MiB)
        // steps down to 16 KiB ping-pong blocks (48 KiB total reservation) so buffer
        // accounting never silently caps concurrency at 204 or 409, while low-slot tasks
        // retain the strict 80 KiB legacy contract.
        const uint64_t per_slot_budget=budget/std::max<uint32_t>(1u,slots);
        const uint64_t floor_cap=(slots>=128 && per_slot_budget<legacy_minimum)?16384ULL:32768ULL;
        const uint64_t minimum=(floor_cap<32768ULL)?(floor_cap*2+16384ULL):legacy_minimum;
        const auto request_budget=std::max(minimum,per_slot_budget);
        const bool large_low_slot=slots<=4 && (t.total<0 || t.total>64LL*1024*1024);
        const uint64_t tier_cap=large_low_slot?(512ULL*1024):slots<=16?(256ULL*1024):slots<=64?(128ULL*1024):(64ULL*1024);
        const uint64_t budget_cap=(request_budget-16384)/2;
        const uint64_t range_cap=std::max<uint64_t>(floor_cap,(range.end-range.begin)/2);
        const uint64_t raw_cap=std::min({tier_cap,budget_cap,range_cap,static_cast<uint64_t>(td::max_block_bytes)});
        uint64_t capacity=floor_cap;
        const uint64_t max_cap=large_low_slot?524288ULL:262144ULL;
        while(capacity*2<=raw_cap && capacity<max_cap)capacity*=2;
        const auto payload_bytes=std::max(minimum,capacity*2+16384);
        size_t selected=0;uint64_t lease=0;
        for(size_t i=0;i<t.sources.size();++i){
            selected=(t.next_source+i)%t.sources.size();auto& source=t.sources[selected];if(source.disabled)continue;
            if(source.rate_limit_ceiling && static_cast<uint32_t>(std::count_if(t.requests.begin(),t.requests.end(),[selected](const auto& request){
                return request->source_index==selected && !request->network_done;
            }))>=source.rate_limit_ceiling)continue;
            lease=td::process_resources().acquire(source.cached_budget_key,t.host_limit,source.is_ftp?2:1,payload_bytes);
            if(lease){t.next_source=(selected+1)%t.sources.size();break;}
        }
        if(!lease)return;
        auto& source=t.sources[selected];
        std::unique_ptr<Request> request;
        try{
            const auto cap=static_cast<size_t>(capacity);
            request=std::make_unique<Request>(t,*this,cap);
        }catch(...){td::process_resources().release(lease);throw;}
        auto& r=*request;r.task_slots=slots;r.source_index=selected;r.url=source.url;r.source_origin=source.cached_origin;r.source_identity=source.cached_identity;r.budget_key=source.cached_budget_key;r.lease_id=lease;r.headers=source.headers;r.assigned=range;r.cursor=range.begin;r.response_end=range.end;r.http=source.is_http;r.headers_ready=!r.http;r.is_overlap_probe=is_overlap_probe;r.probe_expected=std::move(probe_expected);if(r.is_overlap_probe)r.probe_received.reserve(r.probe_expected.size());
        if(!is_overlap_probe && t.connections==1 && t.source_offset==0 && range.begin==0 && t.coverage.bytes()==0 && !t.stream_hash && (!t.skip_final_hash || !t.expected.empty())){
            t.stream_hash=std::make_unique<td::Sha256State>();t.stream_hash_offset=0;t.stream_hash_valid=true;
        }
        {std::lock_guard l(t.mutex);r.generation=t.view.generation;}
        if(!idle_easies.empty()){r.easy=idle_easies.back();idle_easies.pop_back();curl_easy_reset(r.easy);}
        else{r.easy=curl_easy_init();if(!r.easy)throw std::bad_alloc();}
        auto set=[&](CURLoption option,auto value){
            auto result=curl_easy_setopt(r.easy,option,value);
            if(result!=CURLE_OK){
                auto* descriptor=curl_easy_option_by_id(option);
                std::string name=descriptor && descriptor->name?descriptor->name:"unknown";
                throw std::runtime_error("Unsupported HTTP option "+name+": "+curl_easy_strerror(result));
            }
        };
        set(CURLOPT_URL,r.url.c_str());set(CURLOPT_PROTOCOLS_STR,allowed_protocols().c_str());set(CURLOPT_FOLLOWLOCATION,0L);set(CURLOPT_PROXY,t.proxy.c_str());set(CURLOPT_NOSIGNAL,1L);
        set(CURLOPT_SUPPRESS_CONNECT_HEADERS,1L);
        if(t.range_retries.contains(range.begin) || t.fresh_connect_offsets.erase(range.begin))set(CURLOPT_FRESH_CONNECT,1L);
        if(r.source_index==0 && r.source_origin==t.authentication_origin){
            if(!t.username.empty())set(CURLOPT_USERNAME,t.username.c_str());if(!t.password.empty())set(CURLOPT_PASSWORD,t.password.c_str());
            if(!t.public_key.empty())set(CURLOPT_SSH_PUBLIC_KEYFILE,t.public_key.c_str());if(!t.private_key.empty())set(CURLOPT_SSH_PRIVATE_KEYFILE,t.private_key.c_str());
        }
        if(!t.ca_bundle.empty())set(CURLOPT_CAINFO,t.ca_bundle.c_str());if(!t.doh.empty())set(CURLOPT_DOH_URL,t.doh.c_str());
        if(!t.known_hosts.empty())set(CURLOPT_SSH_KNOWNHOSTS,t.known_hosts.c_str());
        // SSH trust files may change without their path changing. A new task or
        // resume must authenticate a new SSH session against the current file.
        if(source.is_sftp){set(CURLOPT_FRESH_CONNECT,1L);set(CURLOPT_FORBID_REUSE,1L);}
        uint32_t eff_http=t.http_version;
        if(eff_http==0 && t.connections>1 && r.http)eff_http=1;
        if(eff_http==1)set(CURLOPT_HTTP_VERSION,static_cast<long>(CURL_HTTP_VERSION_1_1));else if(eff_http==2)set(CURLOPT_HTTP_VERSION,static_cast<long>(CURL_HTTP_VERSION_2TLS));else if(eff_http==3)set(CURLOPT_HTTP_VERSION,static_cast<long>(CURL_HTTP_VERSION_3));
        set(CURLOPT_CONNECTTIMEOUT_MS,static_cast<long>(t.connect_ms));set(CURLOPT_LOW_SPEED_LIMIT,1L);set(CURLOPT_LOW_SPEED_TIME,static_cast<long>((t.read_ms+999)/1000));
        const long curl_buf=slots==1?524288L:slots<=4?262144L:slots<=16?65536L:slots<=64?32768L:16384L;
        set(CURLOPT_BUFFERSIZE,std::min<long>(static_cast<long>(capacity),curl_buf));
        set(CURLOPT_TCP_NODELAY,1L);set(CURLOPT_TCP_KEEPALIVE,1L);set(CURLOPT_DNS_CACHE_TIMEOUT,120L);
        set(CURLOPT_HEADERFUNCTION,&header_cb);set(CURLOPT_HEADERDATA,&r);set(CURLOPT_WRITEFUNCTION,&write_cb);set(CURLOPT_WRITEDATA,&r);set(CURLOPT_XFERINFOFUNCTION,&progress_cb);set(CURLOPT_XFERINFODATA,&r);set(CURLOPT_NOPROGRESS,0L);set(CURLOPT_PRIVATE,&r);
        set(CURLOPT_OPENSOCKETFUNCTION,&socket_cb);set(CURLOPT_OPENSOCKETDATA,&r);set(CURLOPT_ACCEPT_ENCODING,"identity");set(CURLOPT_HTTP_CONTENT_DECODING,0L);
        set(CURLOPT_SSL_VERIFYPEER,t.insecure_tls?0L:1L);set(CURLOPT_SSL_VERIFYHOST,t.insecure_tls?0L:2L);
#ifdef _WIN32
        set(CURLOPT_SSL_OPTIONS,static_cast<long>(CURLSSLOPT_NATIVE_CA));
#endif
        r.open_ended=r.http && range.end==max_offset;
        r.range_value=std::to_string(t.source_offset+range.begin)+"-"+(r.open_ended?"":std::to_string(t.source_offset+range.end-1));
        if(r.http && (!t.whole_file || t.source_length>=0))set(CURLOPT_RANGE,r.range_value.c_str());
        if(!r.http && range.begin>0)set(CURLOPT_RESUME_FROM_LARGE,static_cast<curl_off_t>(range.begin));
        bool has_ua=false;
        for(auto& [name,value]:r.headers){
            if(lower(name)=="user-agent")has_ua=true;
            auto* list=curl_slist_append(r.curl_headers,(name+": "+value).c_str());if(!list)throw std::bad_alloc();r.curl_headers=list;
        }
        if(r.http && !has_ua){
            auto* list=curl_slist_append(r.curl_headers,"User-Agent: TurboDL/" TD_ENGINE_VERSION);if(!list)throw std::bad_alloc();r.curl_headers=list;
        }
        if(range.begin>0 && !t.etag.empty() && r.source_identity==t.validator_origin){auto* list=curl_slist_append(r.curl_headers,("If-Range: "+t.etag).c_str());if(!list)throw std::bad_alloc();r.curl_headers=list;}
        set(CURLOPT_HTTPHEADER,r.curl_headers);
        if(curl_multi_add_handle(multi,r.easy)!=CURLM_OK)throw std::runtime_error("Cannot schedule request");
        t.requests.push_back(std::move(request));
        {
            std::lock_guard l(t.mutex);
            t.stats.range_bytes=range.end==max_offset?0:range.end-range.begin;
            ++t.view.request_count;
            ++t.view.active_requests;
            t.view.peak_active_requests=std::max(t.view.peak_active_requests,t.view.active_requests);
        }
    }
    void completion(Request& r,CURLcode result){
        Task& t=*r.task;auto& source=t.sources.at(r.source_index);
        if(t.command.load()!=0)return;
        if(r.redispatched){
            if(r.cursor>r.assigned.begin)t.range_retries.erase(r.assigned.begin);
            return;
        }
        if(!r.error && result==CURLE_COULDNT_CONNECT && r.address_rejected && !r.address_allowed){
            r.error=TD_ERROR_POLICY;
            r.message="Destination rejected by network policy";
        }
        if(r.tail_splits && r.cursor==r.assigned.end && (result==CURLE_WRITE_ERROR || result==CURLE_ABORTED_BY_CALLBACK))result=CURLE_OK;
        if(r.restart_whole){t.whole_file=true;t.identity_checked=false;return;}
        if(r.redirect){
            auto url=redirect_url(r.url,r.location);
            if(r.location.empty() || ++source.redirects>10 || !http_url(url) || (url_part(r.url,CURLUPART_SCHEME)=="https" && url_part(url,CURLUPART_SCHEME)!="https")){r.error=TD_ERROR_POLICY;r.message="Redirect rejected";}
            else{
                if(origin(url)!=origin(r.url))std::erase_if(source.headers,[](auto& h){auto n=lower(h.first);return n!="user-agent" && n!="accept" && n!="accept-language";});
                source.url=std::move(url);cache_source(t,source);return;
            }
        }
        auto alternative=[&](){return t.sources.size()>1 && std::any_of(t.sources.begin(),t.sources.end(),[&](const auto& other){return &other!=&source && !other.disabled;});};
        auto independent_alternative=[&](){
            return t.sources.size()>1 && std::any_of(t.sources.begin(),t.sources.end(),[&](const auto& other){
                return &other!=&source && !other.disabled && origin(other.url)!=r.source_origin;
            });
        };
        if(r.is_overlap_probe){
            if(r.error){fail(t,r.error,r.message);return;}
            if(r.status==429 || r.status==503){
                const auto now=Clock::now();
                const bool new_wave=r.started_at>source.last_rate_limit_wave;
                if(new_wave){
                    source.last_rate_limit_wave=now;
                    source.clean_completions_since_limit=0;
                    ++source.rate_limit_attempts;
                }
                const uint32_t shift=std::min<uint32_t>(source.rate_limit_attempts>0?source.rate_limit_attempts-1:0,5);
                const auto wait=std::max<uint64_t>(r.retry_ms,new_wave?(250ULL<<shift):0);
                if(wait){
                    td::process_resources().cooldown(r.budget_key,wait);
                    t.retry_at=std::max(t.retry_at,now+std::chrono::milliseconds(wait));
                }
                if(r.retry_ms>30000 || source.rate_limit_attempts>t.retry_count){
                    if(r.retry_ms>0){
                        const uint64_t wait_sec=(r.retry_ms+999)/1000;
                        fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited (retry_after="+std::to_string(wait_sec)+"s); saved bytes retained");
                    }else fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited; saved bytes retained");
                }
                return;
            }
            if(r.status>=400){
                {std::lock_guard lock(t.mutex);t.view.http_status=static_cast<uint32_t>(r.status);}
                if(r.status==401 || r.status==403)fail(t,TD_ERROR_AUTH,"Source authentication or authorization failed");
                else fail(t,TD_ERROR_HTTP,"Source returned an HTTP error");
                return;
            }
            if(result!=CURLE_OK){
                if(result==CURLE_PEER_FAILED_VERIFICATION || result==CURLE_SSL_CACERT_BADFILE || result==CURLE_SSL_ISSUER_ERROR){fail(t,TD_ERROR_TRUST,"Server identity verification failed");return;}
                if(result==CURLE_LOGIN_DENIED){fail(t,TD_ERROR_AUTH,"Source authentication failed");return;}
                fail(t,TD_ERROR_NETWORK,"Overlap probe network error; saved bytes retained");
                return;
            }
            if(r.status!=206 || r.probe_received.size()!=r.probe_expected.size() ||
               std::memcmp(r.probe_received.data(),r.probe_expected.data(),r.probe_expected.size())!=0){
                fail(t,TD_ERROR_SOURCE_CHANGED,"Replaced source content mismatch before write; saved bytes retained");
                return;
            }
            t.overlap_verified=true;
            t.source_was_replaced=false;
            t.validator_origin=r.source_identity;
            t.identity_checked=true;
            if(t.etag.empty() && !r.etag.empty() && r.etag.rfind("W/",0)!=0)t.etag=r.etag;
            if(t.etag.empty() && t.expected.empty())t.session_range_allowed=true;
            dispatch_ready=true;
            return;
        }
        if(r.error){if(alternative()){source.disabled=true;return;}fail(t,r.error,r.message);return;}
        if(r.empty_representation)return;
        if(r.status==429 || r.status==503){
            const auto now=Clock::now();
            // Requests admitted before the first rejection belong to the same
            // wave, even if some finish after the host starts cooling down.
            const bool new_wave=r.started_at>source.last_rate_limit_wave;
            if(new_wave){
                source.last_rate_limit_wave=now;
                source.clean_completions_since_limit=0;
                ++source.rate_limit_attempts;
                const uint32_t current=source.rate_limit_ceiling?source.rate_limit_ceiling:std::min(t.connections,t.host_limit);
                source.rate_limit_ceiling=std::max<uint32_t>(1,current/2);
            }
            const uint32_t shift=std::min<uint32_t>(source.rate_limit_attempts-1,5);
            const uint64_t backoff=250ULL<<shift;
            const auto wait=std::max<uint64_t>(r.retry_ms,new_wave?backoff:0);
            if(wait){
                td::process_resources().cooldown(r.budget_key,wait);
                if(!independent_alternative())t.retry_at=std::max(t.retry_at,now+std::chrono::milliseconds(wait));
            }
            if(r.retry_ms>30000 || source.rate_limit_attempts>t.retry_count){
                if(alternative())source.disabled=true;
                else if(r.retry_ms>0){
                    const uint64_t wait_sec=(r.retry_ms+999)/1000;
                    fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited (retry_after="+std::to_string(wait_sec)+"s); saved bytes retained");
                }
                else fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited; saved bytes retained");
            }
            return;
        }
        if(r.retry_416){
            const uint32_t max_416=std::min<uint32_t>(2u,t.retry_count);
            auto& retry=t.range_retries[r.assigned.begin];
            if(++retry.attempts<=max_416){
                retry.end=r.assigned.end;
                retry.ready_at=Clock::now()+std::chrono::milliseconds(50u*retry.attempts);
                t.fresh_connect_offsets.insert(r.assigned.begin);
                return;
            }
        }
        if(r.status>=400){
            if(alternative()){source.disabled=true;return;}
            // A validated parallel response can be followed by a transient
            // edge error. Retry only that hole, once, with unchanged headers.
            // Never loop on an expired URL or suppress a permanent failure.
            if((r.status==403 || r.status==404) && r.http && t.range_supported &&
               t.identity_checked && !t.whole_file && r.assigned.begin>0 && !r.body_bytes &&
               t.retry_count && !r.retry_ms && !t.range_retries.contains(r.assigned.begin) &&
               t.rejected_ranges<std::clamp(t.connections/8u,1u,64u)){
                ++t.rejected_ranges;
                t.range_retries[r.assigned.begin]={1,r.assigned.end,Clock::now()+std::chrono::milliseconds(200)};
                return;
            }
            {std::lock_guard lock(t.mutex);t.view.http_status=static_cast<uint32_t>(r.status);}
            if(r.status==401 || r.status==403)fail(t,TD_ERROR_AUTH,"Source authentication or authorization failed");
            else fail(t,TD_ERROR_HTTP,"Source returned an HTTP error");
            return;
        }
        if(result!=CURLE_OK){
            if(result==CURLE_PEER_FAILED_VERIFICATION || result==CURLE_SSL_CACERT_BADFILE || result==CURLE_SSL_ISSUER_ERROR){fail(t,TD_ERROR_TRUST,"Server identity verification failed");return;}
            if(result==CURLE_LOGIN_DENIED){fail(t,TD_ERROR_AUTH,"Source authentication failed");return;}
            if(alternative()){if(++source.failures>t.retry_count)source.disabled=true;else td::process_resources().cooldown(r.budget_key,500);return;}
            // RFC 9112 §9.8: a zero-byte EOF/reset on a reused HTTP/1.1 keep-alive
            // socket is a normal idle-close race. Retry once on a fresh socket
            // without spending the range's real network retry allowance.
            if(r.reused_connection && r.body_bytes==0 &&
               (result==CURLE_RECV_ERROR || result==CURLE_SEND_ERROR || result==CURLE_GOT_NOTHING) &&
               t.stale_reuse_retried.insert(r.cursor).second){
                t.fresh_connect_offsets.insert(r.cursor);
                return;
            }
            // Carry the budget forward when a short response advances this hole.
            uint32_t attempts=0;
            if(auto previous=t.range_retries.find(r.assigned.begin);previous!=t.range_retries.end()){
                attempts=previous->second.attempts;
                t.range_retries.erase(previous);
            }
            auto& retry=t.range_retries[r.cursor];
            retry.attempts=std::max(retry.attempts,attempts)+1;
            if(retry.attempts>t.retry_count){fail(t,TD_ERROR_NETWORK,"Network retry limit reached; saved bytes retained");return;}
            retry.end=r.assigned.end;
            if(retry.attempts==1 && r.reused_connection && r.body_bytes==0 &&
               (result==CURLE_RECV_ERROR || result==CURLE_SEND_ERROR || result==CURLE_GOT_NOTHING)){
                retry.ready_at={};
                return;
            }
            if(r.body_bytes>0 && (result==CURLE_PARTIAL_FILE || result==CURLE_RECV_ERROR || result==CURLE_GOT_NOTHING)){
                const uint64_t delay=retry.attempts==1?25u:(retry.attempts==2?100u:(250u<<std::min(retry.attempts-2,4u)));
                retry.ready_at=Clock::now()+std::chrono::milliseconds(delay);
                return;
            }
            retry.ready_at=Clock::now()+std::chrono::milliseconds(125u<<std::min(retry.attempts,5u));
            return;
        }
        if(t.total<0){t.total=static_cast<int64_t>(r.cursor);std::lock_guard lock(t.mutex);t.view.total_bytes=t.total;}
        if(r.body_bytes==0 && t.total!=0){fail(t,TD_ERROR_RANGE,"Response made no progress");return;}
        t.range_retries.erase(r.assigned.begin);
        if(r.body_bytes>=4096 && r.first_byte_at!=Clock::time_point{} &&
           !(t.total>=1024*1024 && t.connections>1 && r.assigned.begin==0 && r.body_bytes<=65536)){
            const auto finished_at=Clock::now();
            const auto seconds=std::chrono::duration<double>(finished_at-r.first_byte_at).count();
            const double measured=r.body_bytes/std::max(.001,seconds);
            auto& speed=t.speeds[r.source_identity];
            if(!r.forbid_reuse){
                const auto startup=std::chrono::duration<double>(r.first_byte_at-r.started_at).count();
                speed.observe(measured,startup,finished_at,r.body_bytes,r.reused_connection);
            }
            if(source.rate_limit_ceiling>0 && r.started_at>source.last_rate_limit_wave){
                ++source.clean_completions_since_limit;
                const uint32_t target_cap=std::min(t.connections,t.host_limit);
                // A full window of clean requests can leave short jobs throttled for their entire transfer.
                const uint32_t needed=std::clamp(source.rate_limit_ceiling/4u,2u,16u);
                constexpr auto recovery_interval=std::chrono::milliseconds(500);
                if(finished_at>=t.retry_at && finished_at-source.last_rate_limit_wave>=recovery_interval &&
                   (source.last_ceiling_raise==Clock::time_point{} || finished_at-source.last_ceiling_raise>=recovery_interval) &&
                   source.clean_completions_since_limit>=needed){
                    const uint32_t step_up=std::max<uint32_t>(1u,source.rate_limit_ceiling/4u);
                    source.rate_limit_ceiling=std::min(target_cap,source.rate_limit_ceiling+step_up);
                    if(source.rate_limit_ceiling>=target_cap)source.rate_limit_ceiling=0;
                    source.clean_completions_since_limit=0;
                    source.last_ceiling_raise=finished_at;
                    if(source.rate_limit_attempts>0)--source.rate_limit_attempts;
                }
            }
        }
    }
    static double effective_bps(const Request& r,Clock::time_point now){
        if(r.first_byte_at==Clock::time_point{})return 0.0;
        const double sample_elapsed=std::chrono::duration<double>(now-r.sample_at).count();
        const double uncounted=static_cast<double>(r.body_bytes-r.sampled_bytes);
        double base=r.bytes_per_second;
        if(base<=0.0){
            const double since_first=std::chrono::duration<double>(now-r.first_byte_at).count();
            if(since_first>=0.05 && r.body_bytes>0)base=static_cast<double>(r.body_bytes)/since_first;
            else return 0.0;
        }
        if(sample_elapsed>=0.20){
            const double recent=uncounted/sample_elapsed;
            const double idle=r.last_body_at!=Clock::time_point{}?std::chrono::duration<double>(now-r.last_body_at).count():sample_elapsed;
            if(idle>=0.60)return recent;
            return std::min(base,0.35*base+0.65*recent);
        }
        return base;
    }
    static std::pair<double,double> fast_peer_speed(const Task& t,const std::string& identity,Clock::time_point now){
        double speed=0.0,startup=0.0;
        if(auto found=t.speeds.find(identity);found!=t.speeds.end() && found->second.fresh(now)){
            speed=found->second.bytes_per_second;
            startup=found->second.startup_seconds;
        }
        std::vector<double> live;
        for(const auto& req:t.requests){
            const auto& p=*req;
            if(!p.easy || p.network_done || p.paused || !p.http || !p.headers_ready || p.error ||
               p.source_identity!=identity || p.first_byte_at==Clock::time_point{})continue;
            const double age=std::chrono::duration<double>(now-p.first_byte_at).count();
            const bool recent_io=p.last_body_at!=Clock::time_point{} && (now-p.last_body_at)<std::chrono::seconds(1);
            if(recent_io && age>=0.15 && p.body_bytes>=32768){
                const double bps=effective_bps(p,now);
                if(bps>0.0)live.push_back(bps);
                const double st=std::max(0.005,std::chrono::duration<double>(p.first_byte_at-p.started_at).count());
                if(startup==0.0 || st<startup)startup=st;
            }
        }
        const double hist_speed=speed;
        if(!live.empty()){
            const auto rank=live.begin()+(live.size()*3)/4;
            std::nth_element(live.begin(),rank,live.end());
            const double live_fast=*rank;
            // When >=4 live streams are running, compare against current active fair-share
            // peers rather than stale wave-1 peak speed. Only retain historical floor when
            // <=3 tail sockets remain so 99% stragglers are still reclaimed.
            if(live.size()>=4)speed=live_fast;
            else speed=hist_speed>0.0?std::max(live_fast,hist_speed*0.60):live_fast;
        }
        return {speed,startup};
    }
    using PeerSpeeds=std::map<std::string_view,std::pair<double,double>>;
    static const auto& peer_speed(PeerSpeeds& samples,const Task& t,const std::string& identity,Clock::time_point now){
        // All connections to this representation share a sample in this pass.
        auto [sample,inserted]=samples.try_emplace(identity);
        if(inserted)sample->second=fast_peer_speed(t,identity,now);
        return sample->second;
    }
    void change_route(Task& t){
        t.network_epoch=network_epoch.load(std::memory_order_relaxed);
        t.adaptive={};
        t.adaptive_cached_ceiling=0;
        t.next_adaptive_check={};
        t.speeds.clear();
        t.rejected_ranges=0;
        t.stale_reuse_retried.clear();
        const bool resumable=t.range_supported && !t.whole_file && (!t.expected.empty() || !t.etag.empty());
        for(auto& ptr:t.requests){
            auto& r=*ptr;
            if(!r.easy || !r.http || r.error || r.network_done || r.redirect)continue;
            // A GET still waiting for its first response has no accepted
            // bytes to splice. A stream in progress needs identity evidence.
            const bool probing=r.status==0 && !r.headers_ready && r.body_bytes==0;
            const bool partial=resumable && r.status==206 && r.headers_ready && r.cursor<r.assigned.end;
            if(!probing && !partial)continue;
            r.forbid_reuse=true;
            r.redispatched=true;
            t.fresh_connect_offsets.insert(r.cursor);
            detach(r);
            flush(r);
        }
    }
    void reclaim_stalled(Task& t){
        if(!t.range_supported || !t.retry_count || t.requests.empty())return;
        const auto now=Clock::now();
        if(now<t.next_stall_check)return;
        const uint32_t eff_cap=std::min(t.connections,t.host_limit);
        const bool warm_idle_pool=t.total>0 && t.metrics.finished_requests>=16 &&
            t.requests.size()<=32 && t.requests.size()<eff_cap;
        const bool final_tail=warm_idle_pool && t.requests.size()<=24 && !t.loopback;
        t.next_stall_check=now+std::chrono::milliseconds(final_tail?40:125);
        if(td::process_resources().speed_limited() || t.task_speed_limit.load(std::memory_order_relaxed))return;
        auto eligible=[](const Request& req){
            return req.easy && !req.network_done && !req.paused && req.http && req.headers_ready &&
                   !req.error && req.status==206 && req.first_byte_at!=Clock::time_point{} &&
                   req.last_body_at!=Clock::time_point{} && req.cursor<req.assigned.end;
        };
        size_t active_eligible=0;
        size_t all_stalled_count=0;
        const auto all_stalled_threshold=t.read_ms>=6000
            ? std::chrono::milliseconds(std::clamp<uint32_t>(t.read_ms/2,4000,10000))
            : std::chrono::milliseconds{};
        bool any_reclaimed=false;
        bool any_paused=false;
        for(const auto& request:t.requests)if(request->paused){any_paused=true;break;}
        const bool backpressured=any_paused || disk.pending_write_bytes()*4>=write_backpressure_ceiling()*3;
        const uint32_t max_task_throttled=std::max<uint32_t>(16u,t.connections*2u);
        size_t waiting_start=0;
        for(const auto& request:t.requests){
            const auto& r=*request;
            if(r.easy && !r.network_done && !r.error && r.first_byte_at==Clock::time_point{} &&
               (r.status==0 || (r.status==206 && r.headers_ready)))++waiting_start;
        }
        // Reclaim an isolated straggler, not a cohort still in the same
        // high-concurrency connection/TLS/header queue.
        const bool isolated_start=waiting_start<=std::max<size_t>(2,t.requests.size()/64);
        // Once most bytes are committed and only silent ranges remain,
        // recover a small batch per tick, even if more than two are stuck.
        const bool silent_tail=t.sources.size()==1 && t.total>0 &&
            t.coverage.bytes()>=static_cast<uint64_t>(t.total-t.total/4) &&
            waiting_start==t.requests.size();
        unsigned probes_left=std::clamp<unsigned>(static_cast<unsigned>(t.connections/32u),4u,16u);
        PeerSpeeds samples;
        for(const auto& request:t.requests){
            auto& slow=*request;
            if(!backpressured && slow.easy && slow.http && !slow.network_done && !slow.error &&
               slow.first_byte_at==Clock::time_point{} && !t.range_retries.contains(slow.assigned.begin) &&
               (slow.status==0 || (slow.status==206 && slow.headers_ready))){
                const auto since=slow.headers_ready?slow.headers_at:slow.started_at;
                const auto sample=t.speeds.find(slow.source_identity);
                const bool tail_wait_reclaim=warm_idle_pool && t.throttled_reclaims[slow.assigned.begin]<4 &&
                    t.total_throttled_reclaims<max_task_throttled;
                bool start_stalled=false;
                if(sample!=t.speeds.end()){
                    if(tail_wait_reclaim){
                        const double wait_sec=std::chrono::duration<double>(now-since).count();
                        // Use warm keep-alive startup latency (not polluted by Wave-1 512-TLS burst)
                        // so the last 1-24 tail sockets escape in 0.35-0.9s instead of 3.0s!
                        const double ref_warm=sample->second.warm_startup_seconds>0.0
                            ? sample->second.warm_startup_seconds
                            : std::min(sample->second.startup_seconds,0.45);
                        const double tail_grace=final_tail
                            ? std::clamp(ref_warm*3.5,0.35,0.95)
                            : std::clamp(ref_warm*4.5,1.0,2.2);
                        start_stalled=wait_sec>=tail_grace;
                    }else{
                        start_stalled=sample->second.stalled_start(since,now,static_cast<uint32_t>(t.requests.size()));
                    }
                }
                if(probes_left && (isolated_start || silent_tail || tail_wait_reclaim) && start_stalled){
                    --probes_left;
                    slow.forbid_reuse=true;
                    if(tail_wait_reclaim){
                        // Re-dispatch cleanly onto a warm keep-alive socket without
                        // burning network retry budget on a single tail straggler.
                        ++t.throttled_reclaims[slow.assigned.begin];
                        ++t.total_throttled_reclaims;
                        slow.redispatched=true;
                        slow.network_result=CURLE_OK;
                    }else{
                        slow.network_result=CURLE_OPERATION_TIMEDOUT;
                    }
                    detach(slow);
                    any_reclaimed=true;
                    continue;
                }
            }
            if(!eligible(slow))continue;
            ++active_eligible;
            const auto idle=now-slow.last_body_at;
            const auto found_speed=t.speeds.find(slow.source_identity);
            const bool slow_paced_source=found_speed!=t.speeds.end() && found_speed->second.bytes_per_second>0.0 && found_speed->second.bytes_per_second<64.0*1024.0;
            // In final_tail (last <=24 sockets with warm pool idle), reclaim stalled sockets
            // cleanly onto warm keep-alive sockets in 450-1100ms instead of waiting 2s + cold TLS!
            const double ref_warm=(found_speed!=t.speeds.end() && found_speed->second.warm_startup_seconds>0.0)
                ? found_speed->second.warm_startup_seconds
                : (found_speed!=t.speeds.end()?std::min(found_speed->second.startup_seconds,0.45):0.25);
            const bool can_warm_idle_reclaim=final_tail && !slow_paced_source &&
                t.throttled_reclaims[slow.cursor]<4 && t.total_throttled_reclaims<max_task_throttled;
            const auto warm_idle_limit=std::chrono::milliseconds(
                static_cast<int64_t>(std::clamp(ref_warm*4500.0,450.0,1100.0)));
            if(can_warm_idle_reclaim && !backpressured && probes_left && idle>=warm_idle_limit){
                --probes_left;
                ++t.throttled_reclaims[slow.cursor];
                ++t.total_throttled_reclaims;
                slow.forbid_reuse=true;
                slow.redispatched=true;
                slow.network_result=CURLE_OK;
                detach(slow);
                flush(slow);
                any_reclaimed=true;
                continue;
            }
            // Scale idle grace by CURRENT live fanout (not static cap), so shared-pipe
            // high concurrency avoids false timeouts while the last 1-16 tail sockets
            // still reclaim rapidly.
            const size_t live_fanout=t.requests.size();
            const auto peer_idle_limit=live_fanout>=128
                ? std::chrono::seconds(8)
                : (live_fanout>=32 || slow_paced_source)
                    ? std::chrono::seconds(5)
                    : std::chrono::seconds(2);
            bool should_reclaim=false;
            if(idle>=peer_idle_limit){
                should_reclaim=found_speed!=t.speeds.end() && found_speed->second.last_completed_at>slow.last_body_at;
            }
            if(!should_reclaim && idle>=std::max(peer_idle_limit,std::chrono::seconds(4))){
                for(const auto& other:t.requests){
                    const auto& peer=*other;
                    if(&peer==&slow || !eligible(peer) || peer.source_identity!=slow.source_identity)continue;
                    if(peer.last_body_at>slow.last_body_at && now-peer.last_body_at<std::chrono::seconds(2)){
                        should_reclaim=true;
                        break;
                    }
                }
            }
            if(should_reclaim && !backpressured && probes_left && !t.range_retries.contains(slow.assigned.begin)){
                --probes_left;
                slow.forbid_reuse=true;
                slow.network_result=CURLE_OPERATION_TIMEDOUT;
                detach(slow);
                flush(slow);
                any_reclaimed=true;
                continue;
            }
            if(all_stalled_threshold.count()>0 && idle>=all_stalled_threshold){
                ++all_stalled_count;
            }
            // Per-connection throttled straggler replacement: catch severe single-socket
            // crawls (including high-fanout 128-512 cloud-drive stragglers) AND
            // final_tail stragglers (eliminating the 1..4095 B dead zone!).
            if(!backpressured && probes_left && t.tail_assist && t.sources.size()==1 &&
               (slow.body_bytes>=4096 || (final_tail && slow.body_bytes>0))){
                const auto active_elapsed=now>slow.first_byte_at+slow.paused_total?(now-slow.first_byte_at-slow.paused_total):Clock::duration::zero();
                const double age=std::chrono::duration<double>(active_elapsed).count();
                const size_t live_now=t.requests.size();
                const bool tail_endgame=warm_idle_pool;
                const bool fast_final=final_tail;
                const double min_age=fast_final?0.25:(tail_endgame?1.0:(live_now>=128?2.0:1.0));
                if(age>=min_age){
                    const double slow_bps=effective_bps(slow,now);
                    const auto [fast_bps,ref_startup]=peer_speed(samples,t,slow.source_identity,now);
                    const double ratio_limit=fast_final?0.45:(tail_endgame?0.25:0.12);
                    const double crawl_ceiling=fast_final
                        ? std::clamp(fast_bps*0.45,192.0*1024.0,2048.0*1024.0)
                        : (tail_endgame
                            ? std::clamp(fast_bps*0.25,96.0*1024.0,512.0*1024.0)
                            : std::clamp(fast_bps*0.05,64.0*1024.0,256.0*1024.0));
                    if(fast_bps>=256.0*1024.0 && slow_bps<crawl_ceiling && slow_bps<fast_bps*ratio_limit){
                        const uint64_t remaining=slow.assigned.end-slow.cursor;
                        const double eta=static_cast<double>(remaining)/std::max(1.0,slow_bps);
                        const double startup=std::max(0.05,ref_startup);
                        const double min_eta=fast_final?0.35:(tail_endgame?1.2:std::max(1.2,startup*4.0));
                        const uint32_t max_offset_reclaims=fast_final?5u:2u;
                        if(eta>=min_eta && t.total_throttled_reclaims<max_task_throttled){
                            auto& reclaims=t.throttled_reclaims[slow.cursor];
                            if(reclaims<max_offset_reclaims){
                                slow.forbid_reuse=true;
                                --probes_left;
                                ++reclaims;
                                ++t.total_throttled_reclaims;
                                // In tail end-game with finished requests, let the replacement
                                // land on a warm keep-alive socket from libcurl's pool instead
                                // of forcing a brand-new cold TLS handshake!
                                if(!tail_endgame)t.fresh_connect_offsets.insert(slow.cursor);
                                slow.redispatched=true;
                                slow.network_result=CURLE_OK;
                                detach(slow);
                                flush(slow);
                                any_reclaimed=true;
                            }
                        }
                    }
                }
            }
        }
        if(!any_reclaimed && active_eligible>0 && active_eligible==t.requests.size() && all_stalled_count==active_eligible){
            for(const auto& request:t.requests){
                auto& slow=*request;
                if(!eligible(slow))continue;
                slow.forbid_reuse=true;
                slow.network_result=CURLE_OPERATION_TIMEDOUT;
                detach(slow);
                flush(slow);
            }
        }
    }
    bool assist_tail(Task& t,PeerSpeeds& samples){
        if(t.task_speed_limit.load(std::memory_order_relaxed) || td::process_resources().speed_limited())return false;
        if(t.sources.size()!=1 && t.expected.empty())return false;
        if(disk.pending_write_bytes()*4>=write_backpressure_ceiling()*3)return false;
        for(const auto& req:t.requests)if(req->paused)return false;
        const size_t live_count=t.requests.size();
        const bool high_concurrency=live_count>=64;
        const bool warm_pool=t.metrics.finished_requests>=8;
        const bool final_tail=warm_pool && live_count<=24 && !t.loopback;
        auto now=Clock::now();
        Request* best=nullptr;
        double best_eta=-1.0;
        uint64_t best_cut=0;
        for(const auto& request:t.requests){
            auto& slow=*request;
            if(!slow.easy || slow.network_done || slow.paused || !slow.http || !slow.headers_ready || slow.error || slow.first_byte_at==Clock::time_point{} || !t.range_supported || slow.cursor>=slow.assigned.end)continue;
            const auto remaining=slow.assigned.end-slow.cursor;
            const bool large_file=t.total>=16LL*1024*1024;
            const uint8_t max_splits=large_file?12:6;
            const uint64_t min_remaining=final_tail
                ? (16ULL*1024)
                : (warm_pool ? (high_concurrency?(48ULL*1024):(32ULL*1024)) : (large_file?(64ULL*1024):16384ULL));
            const auto split_cooldown=std::chrono::milliseconds(final_tail?60:120);
            if(slow.tail_splits>=max_splits || remaining<min_remaining ||
               (slow.last_tail_split_at!=Clock::time_point{} && (now-slow.last_tail_split_at)<split_cooldown))continue;
            const double measured_bps=effective_bps(slow,now);
            const double idle_sec=slow.last_body_at!=Clock::time_point{}?std::chrono::duration<double>(now-slow.last_body_at).count():0.0;
            if(measured_bps<=0.0 && idle_sec<0.35)continue;
            const auto [ref_speed,ref_startup]=peer_speed(samples,t,slow.source_identity,now);
            const bool has_sample=ref_speed>0.0;
            const double slow_bps=std::max(1.0,measured_bps);
            if(!has_sample && (slow.tail_splits || live_count!=1 || slow.assigned.begin!=0 ||
                               t.total<0 || slow.assigned.end!=static_cast<uint64_t>(t.total)))continue;
            const auto first_startup=std::chrono::duration<double>(slow.first_byte_at-slow.started_at).count();
            const auto startup=std::max(.005,ref_startup>0.0?ref_startup:first_startup);
            const auto speed_it=t.speeds.find(slow.source_identity);
            const double warm_st=(speed_it!=t.speeds.end() && speed_it->second.warm_startup_seconds>0.0)
                ? speed_it->second.warm_startup_seconds
                : 0.10;
            // Idle helpers reuse warm keep-alive sockets in curl_multi rather than
            // paying cold Wave-1 TCP+TLS handshake latency again.
            const double helper_startup=(large_file && warm_pool)?std::min(startup,std::min(warm_st,0.12)):startup;
            const double eta=static_cast<double>(remaining)/slow_bps;
            const auto active_elapsed=now>slow.first_byte_at+slow.paused_total?(now-slow.first_byte_at-slow.paused_total):Clock::duration::zero();
            const double age=std::chrono::duration<double>(active_elapsed).count();
            const bool outlier=large_file && has_sample && measured_bps>0 &&
                               ref_speed>=slow_bps*(warm_pool?3.5:6.0) && slow.body_bytes>=8192;
            if(high_concurrency){
                const double min_high_eta=outlier?0.75:(warm_pool?1.2:3.0);
                if((!warm_pool && !outlier) || eta<min_high_eta)continue;
            }
            if(outlier){slow.forbid_reuse=true;curl_easy_setopt(slow.easy,CURLOPT_FORBID_REUSE,1L);}
            if(final_tail){
                if(age<0.12 || eta<=std::max(0.22,helper_startup*1.8))continue;
            }else if(large_file){
                if(age<std::max(!outlier?0.25:0.15,helper_startup*1.5) || eta<=std::max(has_sample?0.35:0.25,helper_startup*2.0))continue;
            }else{
                if(age<std::max(0.18,startup*2.5) || eta<=std::max(has_sample?0.20:0.25,startup*3.5))continue;
            }
            const double fast=has_sample?ref_speed:slow_bps;
            const uint64_t min_keep=final_tail
                ? (remaining<=65536ULL?8192ULL:16384ULL)
                : (outlier
                    ? static_cast<uint64_t>(std::clamp(slow_bps*helper_startup,16384.0,65536.0))
                    : ((warm_pool && remaining<=131072ULL)
                        ? 16384ULL
                        : (large_file?std::clamp<uint64_t>(remaining/4,16384ULL,262144ULL):(remaining>=131072?32768ULL:8192ULL))));
            if(remaining<=min_keep*2)continue;
            uint64_t retained=min_keep;
            if(measured_bps>0.0 && slow_bps>=fast*0.15){
                const auto share=slow_bps*(remaining+fast*helper_startup)/(slow_bps+fast);
                retained=std::clamp<uint64_t>(static_cast<uint64_t>(share),min_keep,remaining-min_keep);
            }
            const double joint_eta=std::max(static_cast<double>(retained)/slow_bps,helper_startup+static_cast<double>(remaining-retained)/fast);
            const double min_gain=final_tail?0.08:(high_concurrency?0.25:(large_file?std::max(0.12,helper_startup*0.6):std::max(0.075,startup)));
            if(eta-joint_eta<min_gain)continue;
            if(large_file && joint_eta>eta*(high_concurrency?0.78:0.86))continue;
            if(eta>best_eta){
                best=&slow;
                best_eta=eta;
                best_cut=slow.cursor+retained;
            }
        }
        if(!best)return false;
        auto count=t.requests.size();start(t,{best_cut,best->assigned.end});
        if(t.requests.size()==count)return false;
        // The old response can only commit up to the new boundary. Its
        // buffered bytes precede cursor; in-flight disk jobs remain owned.
        best->assigned.end=best_cut;
        best->last_tail_split_at=now;
        ++best->tail_splits;
        {std::lock_guard guard(t.mutex);++t.stats.tail_handoffs;}
        return true;
    }
    static bool fast_http_eligible(const Task& t){
        if((t.source_was_replaced && !t.overlap_verified) || t.fast_http_fallback || t.media || t.torrent || t.sources.size()!=1)return false;
        if(t.has_proxy || !t.doh.empty() || !t.username.empty() || !t.password.empty())return false;
        if(t.http_version>=2)return false;
        const auto& url=t.sources.front().url;
        if(url.size()<=7)return false;
        return lower(url.substr(0,7))=="http://";
    }
    void sync_fast_http_progress(Task& t){
        if(!t.fast_http)return;
        const auto p=t.fast_http->poll_progress();
        std::lock_guard l(t.mutex);
        t.view.downloaded_bytes=p.downloaded_bytes;
        t.view.durable_bytes=std::max(t.view.durable_bytes,p.durable_bytes);
        t.view.wire_bytes=t.fast_base_wire+p.wire_bytes;
        if(p.total_bytes>=0)t.view.total_bytes=p.total_bytes;
        t.view.request_count=t.fast_base_reqs+p.request_count;
        t.view.active_requests=p.active_requests;
        t.view.peak_active_requests=std::max(t.view.peak_active_requests,p.peak_active_requests);
        if(p.http_status)t.view.http_status=p.http_status;
        if(p.transfer_started && !t.transfer_started){
            if(t.view.state!=TD_PAUSING){t.view.state=TD_TRANSFERRING;t.atomic_state.store(TD_TRANSFERRING,std::memory_order_release);}
            t.transfer_started=true;
        }
        t.metrics.finished_requests=t.fast_base_fin+p.finished_requests;
        t.metrics.new_connections=t.fast_base_newc+p.new_connections;
        t.metrics.dns_microseconds_sum=t.fast_base_dns+p.dns_us_sum;
        t.metrics.connect_microseconds_sum=t.fast_base_conn+p.connect_us_sum;
        t.metrics.request_first_byte_microseconds_sum=t.fast_base_fb+p.first_byte_us_sum;
        if(!t.metrics.task_first_byte_microseconds && p.task_first_byte_us)t.metrics.task_first_byte_microseconds=p.task_first_byte_us;
        if(p.request_count)t.metrics.negotiated_versions|=1u;
        t.metrics.active_streams=p.active_requests;
        t.metrics.active_connections=p.active_connections;
        t.metrics.peak_connections=std::max(t.metrics.peak_connections,p.peak_connections);
        t.stats.tail_handoffs=t.fast_base_tails+p.tail_handoffs;
        t.stats.range_bytes=p.range_bytes;
        t.stats.concurrency_target=p.concurrency_target;
        t.stats.identity=p.identity;
    }
    void start_fast_http(Task& t){
        {
            std::lock_guard l(t.mutex);
            t.fast_base_wire=t.view.wire_bytes;
            t.fast_base_reqs=t.view.request_count;
            t.fast_base_fin=t.metrics.finished_requests;
            t.fast_base_newc=t.metrics.new_connections;
            t.fast_base_dns=t.metrics.dns_microseconds_sum;
            t.fast_base_conn=t.metrics.connect_microseconds_sum;
            t.fast_base_fb=t.metrics.request_first_byte_microseconds_sum;
            t.fast_base_tails=t.stats.tail_handoffs;
        }
        td::FastHttpConfig c{};
        const auto& src=t.sources.front();
        c.url=src.url;
        c.target_path=t.target;
        c.key=t.key;
        c.expected_sha256=t.expected;
        c.representation_id=src.representation;
        c.source_origin=src.cached_origin;
        c.source_identity=src.cached_identity;
        c.budget_key=src.cached_budget_key;
        c.headers=src.headers;
        c.etag=t.etag;
        c.validator_origin=t.validator_origin;
        c.initial_coverage=t.coverage;
        c.total=t.total;
        c.expected_length=t.expected_length;
        c.source_offset=t.source_offset;
        c.source_length=t.source_length;
        c.maximum_bytes=t.maximum_bytes;
        c.window=t.window;
        c.connections=t.connections;
        c.host_limit=t.host_limit;
        c.retry_count=t.retry_count;
        c.connect_ms=t.connect_ms;
        c.read_ms=t.read_ms;
        c.buffer_budget=buffer_budget;
        c.loopback=t.loopback;
        c.whole_file=t.whole_file;
        c.internal=t.internal;
        c.identity_checked=t.identity_checked;
        c.range_supported=t.range_supported;
        c.session_range_allowed=t.session_range_allowed;
        c.disk_space_checked=t.disk_space_checked;
        c.preallocated=t.preallocated;
        c.skip_final_hash=t.skip_final_hash;
        c.auto_concurrency=t.auto_concurrency;
        c.slow_start=t.slow_start;
        c.dynamic_split=t.dynamic_split;
        c.tail_assist=t.tail_assist;
        c.version_string=TD_ENGINE_VERSION;
        c.file=t.file;
        c.journal=journal.get();
        c.command=&t.command;
        c.engine_stopping=&stopping;
        c.task_speed_limit=&t.task_speed_limit;
        c.network_epoch=&network_epoch;
        c.initial_network_epoch=t.network_epoch;
        c.submitted_at=t.submitted_at;
        c.wake_reactor=[this]{if(multi)curl_multi_wakeup(multi);};
        t.fast_http=std::make_unique<td::FastHttpSession>(std::move(c));
    }
    void collect_fast_http(Task& t){
        if(!t.fast_http)return;
        auto res=t.fast_http->finish_and_collect();
        t.fast_http.reset();
        t.coverage=std::move(res.coverage);
        if(!res.pending_blocks.empty()){
            t.pending.insert(t.pending.end(),res.pending_blocks.begin(),res.pending_blocks.end());
        }
        t.etag=std::move(res.etag);
        t.validator_origin=std::move(res.validator_origin);
        t.total=res.total;
        t.whole_file=res.whole_file;
        t.identity_checked=res.identity_checked;
        t.range_supported=res.range_supported;
        t.session_range_allowed=res.session_range_allowed;
        t.disk_space_checked=res.disk_space_checked;
        t.preallocated=res.preallocated;
        t.fast_stream_sha256_valid=res.stream_sha256_valid;
        t.fast_stream_sha256=std::move(res.stream_sha256);
        {
            const auto& p=res.progress;
            std::lock_guard l(t.mutex);
            t.view.downloaded_bytes=t.coverage.bytes();
            t.view.durable_bytes=std::max(t.view.durable_bytes,res.durable_bytes);
            t.view.wire_bytes=t.fast_base_wire+p.wire_bytes;
            t.view.total_bytes=t.total;
            t.view.request_count=t.fast_base_reqs+p.request_count;
            t.view.active_requests=0;
            t.view.peak_active_requests=std::max(t.view.peak_active_requests,p.peak_active_requests);
            if(p.http_status)t.view.http_status=p.http_status;
            t.metrics.finished_requests=t.fast_base_fin+p.finished_requests;
            t.metrics.new_connections=t.fast_base_newc+p.new_connections;
            t.metrics.dns_microseconds_sum=t.fast_base_dns+p.dns_us_sum;
            t.metrics.connect_microseconds_sum=t.fast_base_conn+p.connect_us_sum;
            t.metrics.request_first_byte_microseconds_sum=t.fast_base_fb+p.first_byte_us_sum;
            if(!t.metrics.task_first_byte_microseconds && p.task_first_byte_us)t.metrics.task_first_byte_microseconds=p.task_first_byte_us;
            if(p.request_count)t.metrics.negotiated_versions|=1u;
            t.metrics.active_streams=0;
            t.metrics.active_connections=0;
            t.metrics.peak_connections=std::max(t.metrics.peak_connections,p.peak_connections);
            t.stats.tail_handoffs=t.fast_base_tails+p.tail_handoffs;
            t.stats.range_bytes=p.range_bytes;
            t.stats.concurrency_target=p.concurrency_target;
            t.stats.identity=p.identity;
        }
        if(res.outcome==td::FastHttpOutcome::FALLBACK_TO_CURL){
            t.fast_http_fallback=true;
            if((res.fallback_http_status==429 || res.fallback_http_status==503) && !t.sources.empty() && t.command.load()==0){
                auto& source=t.sources.front();
                const auto now=Clock::now();
                source.last_rate_limit_wave=now;
                source.clean_completions_since_limit=0;
                ++source.rate_limit_attempts;
                const uint32_t current=source.rate_limit_ceiling?source.rate_limit_ceiling:std::min(t.connections,t.host_limit);
                source.rate_limit_ceiling=std::max<uint32_t>(1,current/2);
                const uint32_t shift=std::min<uint32_t>(source.rate_limit_attempts-1,5);
                const uint64_t wait=std::max<uint64_t>(res.fallback_retry_ms,250ULL<<shift);
                if(wait){
                    td::process_resources().cooldown(source.cached_budget_key,wait);
                    t.retry_at=std::max(t.retry_at,now+std::chrono::milliseconds(wait));
                }
                if(res.fallback_retry_ms>30000 || source.rate_limit_attempts>t.retry_count){
                    if(res.fallback_retry_ms>0){
                        const uint64_t wait_sec=(res.fallback_retry_ms+999)/1000;
                        fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited (retry_after="+std::to_string(wait_sec)+"s); saved bytes retained");
                    }else{
                        fail(t,TD_ERROR_RATE_LIMITED,"Source rate limited; saved bytes retained");
                    }
                }
            }else{
                dispatch_ready=true;
            }
        }else if(res.outcome==td::FastHttpOutcome::FAILED && t.command.load()==0){
            fail(t,res.error_code,res.error_message);
        }
    }
    void start_checkpoint(Task& t,bool fast_mid_transfer=false){
        if(t.io.valid() || !t.file)return;
        std::vector<td::BlockDigest> blocks;
        blocks.swap(t.pending);
        auto saved=td::Saved{t.target,t.etag,t.expected,t.validator_origin,t.coverage.bytes(),t.total};
        t.committing_bytes=saved.durable;t.committing_total=saved.total;
        t.io_purpose=2;auto* db=journal.get();auto key=t.key;
        t.io=disk.submit([db,key,saved,blocks=std::move(blocks),fast_mid_transfer]{
            if(fast_mid_transfer)db->append_fast(key,saved,blocks);
            else db->save(key,saved,blocks);
            return std::string{};
        });
    }
    bool collect_io(Task& t,bool wait=false){
        if(!t.io.valid())return true;
        if(!wait && t.io.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return false;
        auto purpose=t.io_purpose;t.io_purpose=0;
        try{
            auto value=t.io.get();
            if(purpose==1)t.prepared=true;
            else if(purpose==4)t.prepared=true;
            else if(purpose==2){
                t.checkpoint_bytes=t.committing_bytes;
                t.checkpoint_total=t.committing_total;
                t.checkpoint_at=Clock::now();
                std::lock_guard lock(t.mutex);
                t.view.durable_bytes=t.checkpoint_bytes;
            }
            else if(purpose==3 && !t.command.load() && !stopping.load()){
                {std::lock_guard lock(t.mutex);text(t.view.sha256,value);}
                close_target(t);
                if(!t.expected.empty() && value!=t.expected){
                    try{
                        journal->reset_task(t.key,t.target,t.expected,t.source_length>=0?t.source_length:t.expected_length);
                        t.coverage.clear();t.pending.clear();t.etag.clear();t.validator_origin.clear();
                        t.checkpoint_bytes=0;t.checkpoint_total=-1;
                        std::lock_guard lock(t.mutex);t.view.durable_bytes=0;
                    }catch(...){}
                    state(t,TD_FAILED,TD_ERROR_INTEGRITY,"SHA-256 mismatch; file is not complete");
                }else state(t,TD_COMPLETED);
            }
        }catch(const td::ResourceBusy&){t.prepared=false;release_task(t);t.retry_at=Clock::now()+std::chrono::milliseconds(50);state(t,TD_QUEUED);}
        catch(const td::IntegrityError&){
            if(purpose==3 && t.ed2k){
                try{
                    journal->reset_task(t.key,t.target,t.expected,t.source_length>=0?t.source_length:t.expected_length);
                    t.coverage.clear();t.pending.clear();t.etag.clear();t.validator_origin.clear();
                    t.checkpoint_bytes=0;t.checkpoint_total=-1;
                    std::lock_guard lock(t.mutex);t.view.durable_bytes=0;
                }catch(...){}
            }
            fail(t,TD_ERROR_INTEGRITY,purpose==3 && t.ed2k?"ED2K integrity verification failed":"Saved bytes failed integrity verification");
        }
        catch(const ResumeIdentityError&){fail(t,TD_ERROR_IDENTITY_UNVERIFIABLE,"Saved source identity cannot be verified; cache retained");}
        catch(const std::invalid_argument&){fail(t,purpose==4?TD_ERROR_POLICY:TD_ERROR_STORAGE,purpose==4?"Invalid torrent metadata or selection":"Invalid storage request");}
        catch(...){if(purpose==2){t.checkpoint_failed=true;t.failure_code=TD_ERROR_STORAGE;t.failure_message="Disk checkpoint failed; prior checkpoint retained";t.command=4;}else if(!t.command.load())fail(t,TD_ERROR_STORAGE,"Disk operation failed; prior checkpoint retained");}
        return true;
    }
    void controls(Task& t){
        auto command=t.command.load();if(!command)return;
        if(command==TD_PAUSE || command==TD_CANCEL || command==4){
            if(t.fast_http){collect_fast_http(t);}
            bool pending=false;
            for(auto& r:t.requests){detach(*r);collect_write(*r);flush(*r);pending=pending || pending_writes(*r) || r->block_used;}
            if(pending)return;
            t.requests.clear();refresh_http_metrics(t);
            if(t.file && !t.checkpoint_failed && (t.coverage.bytes()!=t.checkpoint_bytes || !t.pending.empty())){start_checkpoint(t,false);return;}
            close_target(t);t.command=0;
            if(command==4)state(t,TD_FAILED,t.failure_code,t.failure_message);else state(t,command==TD_PAUSE?TD_PAUSED:TD_CANCELLED);
        }
        else if(command==TD_RESUME){t.command=0;t.range_retries.clear();t.stale_reuse_retried.clear();t.speeds.clear();t.checkpoint_failed=false;t.fast_http_fallback=false;t.retry_at={};{std::lock_guard l(t.mutex);if(t.source_replaced){t.url=std::move(t.replacement_url);t.headers=std::move(t.replacement_headers);t.representation_id=std::move(t.replacement_representation);t.sources={{t.url,t.representation_id,t.headers}};cache_source(t,t.sources.front());t.source_replaced=false;t.redirects=0;t.whole_file=false;if(t.coverage.bytes()>0){t.source_was_replaced=true;t.overlap_verified=false;t.identity_checked=false;t.session_range_allowed=false;}else{t.source_was_replaced=false;t.overlap_verified=false;}}for(auto& source:t.sources){source.disabled=false;source.failures=0;source.rate_limit_attempts=0;source.rate_limit_ceiling=0;source.last_rate_limit_wave={};}++t.view.generation;}state(t,TD_QUEUED);}
    }
    static void resume_write(Request& request){
        if(can_resume_write(request)){
            const auto now=Clock::now();
            if(request.paused_at!=Clock::time_point{} && now>request.paused_at){
                const auto dur=now-request.paused_at;
                request.paused_total+=dur;
                if(request.sample_at!=Clock::time_point{})request.sample_at+=dur;
            }
            request.paused=false;
            request.paused_at={};
            request.resume_at={};
            request.last_body_at=now;
            curl_easy_pause(request.easy,CURLPAUSE_CONT);
        }
    }
    void apply_pending_policy_on_reactor(Task& t){
        if(!t.has_pending_policy.load(std::memory_order_acquire))return;
        td_task_policy_update u{};
        {
            std::lock_guard lock(t.mutex);
            if(!t.has_pending_policy.load(std::memory_order_relaxed))return;
            u=t.pending_policy;
            t.pending_policy={};
            t.has_pending_policy.store(false,std::memory_order_release);
        }
        if(u.mask & TD_POLICY_CONNECTIONS){
            t.connections=u.connections;
            t.adaptive_cached_ceiling=0;
        }
        if(u.mask & TD_POLICY_REQUEST_WINDOW)t.window=u.request_window_bytes;
        if(u.mask & TD_POLICY_TRANSFER_FLAGS){
            const bool want_whole=(u.transfer_flags & TD_TRANSFER_WHOLE_FILE)!=0;
            // Preserve the submit_task invariant: do not toggle whole_file on ranged/known-length or active tasks.
            if(t.source_length<0 && t.requests.empty()){
                t.whole_file=want_whole;
            }
            t.restart_unverifiable=(u.transfer_flags & TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE)!=0;
            t.skip_final_hash=(u.transfer_flags & TD_TRANSFER_SKIP_FINAL_HASH)!=0;
            t.auto_concurrency=(u.transfer_flags & TD_TRANSFER_AUTO_CONCURRENCY)!=0;
            t.dynamic_split=(u.transfer_flags & TD_TRANSFER_DISABLE_DYNAMIC_SPLIT)==0;
            t.tail_assist=(u.transfer_flags & TD_TRANSFER_DISABLE_TAIL_ASSIST)==0;
            t.slow_start=(u.transfer_flags & TD_TRANSFER_SLOW_START)!=0;
        }
        if(u.mask & TD_POLICY_HTTP_VERSION)t.http_version=u.http_version;
        if(u.mask & TD_POLICY_SPEED_LIMIT)t.task_speed_limit.store(u.speed_limit_bytes_per_second,std::memory_order_relaxed);
        if(u.mask & TD_POLICY_RETRY_DELAY_MS){
            t.retry_at=u.retry_delay_ms==0?Clock::time_point{}:Clock::now()+std::chrono::milliseconds(u.retry_delay_ms);
        }
    }
    void step(Task& t,bool allow_task){
        apply_pending_policy_on_reactor(t);
        if(t.media){step_media(t);return;}
        const bool io_complete=collect_io(t);
        if(!io_complete && t.io_purpose!=2)return;
        if(t.torrent){step_torrent(t,allow_task);return;}
        const auto flush_now=Clock::now();
        bool any_collected=false;
        for(auto& r:t.requests){
            if(collect_write(*r,false,false))any_collected=true;
            if(r->network_done && r->block_used)flush(*r);
            else if(!r->network_done && r->block_used>=4096 && block_available(*r) && !pending_writes(*r) &&
                    r->block_started_at!=Clock::time_point{} &&
                    flush_now-r->block_started_at>=std::chrono::milliseconds(150)){
                flush(*r);
            }
            if(!io_complete && !t.command.load())resume_write(*r);
        }
        if(any_collected){
            std::lock_guard lock(t.mutex);
            t.view.downloaded_bytes=t.coverage.bytes();
        }
        // Only block on non-checkpoint I/O (prepare/verify); mid-transfer WAL
        // checkpoints run concurrently without stalling request dispatch.
        const bool checkpoint_in_flight=!io_complete && t.io_purpose==2;
        if(!io_complete && !checkpoint_in_flight)return;
        if(!checkpoint_in_flight){controls(t);}
        auto s=state_of(t);if(terminal(s) || s==TD_PAUSED)return;
        if(t.command.load()!=0)return;
        if(!allow_task && !t.prepared)return;
        if(!t.prepared){if(t.io.valid())return;if(!admit_task(t))return;state(t,TD_PROBING);t.io_purpose=1;t.io=disk.submit([this,&t]{prepare(t);return std::string{};});return;}
        if(t.fast_http){
            if(t.fast_http->finished()){
                collect_fast_http(t);
                if(t.command.load()!=0){controls(t);return;}
            }else{
                sync_fast_http_progress(t);
                return;
            }
        }
        if(t.network_epoch!=network_epoch.load(std::memory_order_relaxed))change_route(t);
        reclaim_stalled(t);
        for(auto& r:t.requests){
            if(r->network_done && !pending_writes(*r) && !r->block_used)completion(*r,r->network_result);
            if(t.command.load()!=0)break;
            resume_write(*r);
        }
        std::erase_if(t.requests,[](auto& r){return r->network_done && !pending_writes(*r) && !r->block_used;});
        if(t.command.load()!=0)return;
        if(t.coverage.bytes()>0 && t.etag.empty() && t.expected.empty() && !t.identity_checked && !(t.source_was_replaced && !t.overlap_verified)){fail(t,TD_ERROR_IDENTITY_UNVERIFIABLE,"Resume identity cannot be verified; saved bytes retained");return;}
        if(t.source_was_replaced && !t.overlap_verified && t.coverage.bytes()>0 && t.file && !t.sources.empty() && t.sources.front().is_http){
            if(Clock::now()<t.retry_at)return;
            if(!t.requests.empty())return;
            auto covered=t.coverage.last_range();
            if(covered && covered->end>covered->begin){
                const uint64_t span=std::min<uint64_t>(4096ULL,covered->end-covered->begin);
                const uint64_t begin=covered->end-span;
                std::vector<char> expected(static_cast<size_t>(span));
                td::read_target_at(t.file,begin,expected.data(),expected.size());
                start(t,td::Range{begin,covered->end},true,std::move(expected));
                return;
            }
        }
        if(t.total>=0 && t.coverage.bytes()==static_cast<uint64_t>(t.total) && t.requests.empty()){
            if(t.io.valid())return;
            if(t.coverage.bytes()!=t.checkpoint_bytes || t.total!=t.checkpoint_total || !t.pending.empty()){start_checkpoint(t,false);return;}
            state(t,TD_VERIFYING);t.io_purpose=3;
            std::string stream_digest;bool stream_verified=false;
            if(t.fast_stream_sha256_valid && !t.fast_stream_sha256.empty()){
                stream_digest=t.fast_stream_sha256;stream_verified=true;
            }else if(t.stream_hash_valid && t.stream_hash && t.stream_hash_offset==static_cast<uint64_t>(t.total)){
                stream_digest=t.stream_hash->finish();stream_verified=true;
            }
            const bool skip_hash=t.expected.empty() && !stream_verified;
            t.io=disk.submit_write([this,&t,stream_digest=std::move(stream_digest),stream_verified,skip_hash]{
                const auto target = path_of(t.target);
                const auto size = static_cast<uint64_t>(t.total);
                if(td::target_size(target)!=size){
                    td::fs::resize_file(target,size);
                }
                if(t.ed2k)td::ed2k::verify_file(target,*t.ed2k,[this,&t]{return stopping.load() || t.command.load()!=0;});
                if(stream_verified)return stream_digest;
                if(skip_hash)return std::string{};
                return td::sha256_file(target,[this,&t]{return stopping.load() || t.command.load()!=0;});
            });return;
        }
        if(Clock::now()<t.retry_at)return;
        // Launch TurboCore direct native HTTP/1.1 multi-shard data plane when eligible.
        if(t.requests.empty() && fast_http_eligible(t)){
            start_fast_http(t);
            return;
        }
        // High-frequency non-blocking binary .tdj sidecar checkpointing minimizes
        // crash-resume re-downloads with ZERO SQLite B-tree/ext4 fsync barriers.
        const auto cp_now=Clock::now();
        const uint64_t cp_delta=t.coverage.bytes()>t.checkpoint_bytes?(t.coverage.bytes()-t.checkpoint_bytes):0;
        const auto cp_elapsed=cp_now-t.checkpoint_at;
        const bool first_cp=t.checkpoint_bytes==0 && cp_delta>=256ULL*1024 && cp_elapsed>=std::chrono::milliseconds(150);
        const bool small_cp=t.total>0 && t.total<=64LL*1024*1024 && cp_delta>=1024ULL*1024 && cp_elapsed>=std::chrono::milliseconds(250);
        const bool periodic_cp=cp_delta>0 && cp_elapsed>=std::chrono::milliseconds(750);
        const bool burst_cp=cp_delta>=32ULL*1024*1024 && cp_elapsed>=std::chrono::milliseconds(300);
        if(!t.io.valid() && (first_cp || small_cp || periodic_cp || burst_cp)){
            start_checkpoint(t,true);
        }
        uint32_t ceiling=t.identity_checked && t.range_supported && (!t.etag.empty() || !t.expected.empty() || t.session_range_allowed)?t.connections:1;
        if(t.sources.size()==1 && t.sources.front().rate_limit_ceiling)ceiling=std::min(ceiling,t.sources.front().rate_limit_ceiling);
        if(t.sources.size()==1)ceiling=std::min(ceiling,t.host_limit);
        const uint32_t max_ceiling=ceiling;
        uint32_t active_net=0;
        for(const auto& r:t.requests)if(!r->network_done)++active_net;
        if(ceiling>2 && (t.auto_concurrency || t.slow_start) && !td::process_resources().speed_limited()){
            if(t.adaptive_cached_ceiling && cp_now<t.next_adaptive_check){
                ceiling=std::min(ceiling,t.adaptive_cached_ceiling);
            }else{
                uint32_t blocked=0,streaming=0;
                double startup_sum=0.0;
                uint32_t startup_n=0;
                for(const auto& r:t.requests){
                    if(r->network_done)continue;
                    if(r->paused && !can_resume_write(*r))++blocked;
                    if(r->first_byte_at!=Clock::time_point{}){
                        ++streaming;
                        startup_sum+=std::chrono::duration<double>(r->first_byte_at-r->started_at).count();
                        ++startup_n;
                    }
                }
                double startup_sec=startup_n?startup_sum/static_cast<double>(startup_n):0.0;
                if(startup_sec<=0.0 && t.sources.size()==1 && !t.speeds.empty())startup_sec=t.speeds.begin()->second.startup_seconds;
                ceiling=t.adaptive.update(cp_now,ceiling,live_bytes(t),
                                          active_net,blocked,
                                          streaming,startup_sec,t.slow_start,t.auto_concurrency);
                t.adaptive_cached_ceiling=ceiling;
                t.next_adaptive_check=cp_now+std::chrono::milliseconds(50);
            }
        }
        if(t.stats.concurrency_target!=ceiling || (!t.etag.empty() && t.stats.identity==TD_UNVERIFIED)){
            std::lock_guard guard(t.mutex);
            t.stats.concurrency_target=ceiling;
            if(!t.etag.empty() && t.expected.empty())t.stats.identity=TD_VALIDATOR;
        }
        const size_t max_in_flight=static_cast<size_t>(ceiling)+std::min<size_t>(ceiling,8u);
        if(active_net>=ceiling || t.requests.size()>=max_in_flight)return;
        auto& occupied=t.occupied_scratch;
        occupied=t.coverage;
        for(const auto& request:t.requests){
            // A redispatched request only owns its already-buffered prefix [begin, cursor);
            // its remaining suffix [cursor, end) is immediately available for a warm socket.
            const uint64_t end=(request->network_done && request->redispatched)?request->cursor:request->assigned.end;
            if(end>request->assigned.begin)occupied.add(request->assigned.begin,end);
        }
        const auto now=Clock::now();
        for(const auto& [begin,retry]:t.range_retries){
            if(retry.ready_at<=now)continue;
            if(ceiling==1)return;
            occupied.add(begin,retry.end);
        }
        const auto total=t.total>=0?static_cast<uint64_t>(t.total):max_offset;
        auto request_window=total;
        if(!t.whole_file && !t.sources.empty() && t.sources.front().is_http){
            if((t.expected_length>=0 || t.source_length>=0) && t.total>0 && t.speeds.empty()){
                request_window=td::discovery_span_for_size(total,t.connections,t.window,max_offset);
            }else if(t.total<0){
                request_window=td::discovery_span(t.connections,t.window,max_offset);
            }else if(t.total>0 && ceiling>1){
                if(!t.dynamic_split){
                    request_window=std::max<uint64_t>(65536ULL,t.window);
                }else{
                    const auto* sample=t.sources.size()==1 && !t.speeds.empty()?&t.speeds.begin()->second:nullptr;
                    const uint64_t span_cap=t.window>=1024ULL*1024?std::min<uint64_t>(t.window,64ULL*1024*1024):32ULL*1024*1024;
                    request_window=td::transfer_span(total,occupied.bytes(),ceiling,
                                                 active_net,sample,now,span_cap);
                    if((t.auto_concurrency || t.slow_start) && ceiling<max_ceiling && (!sample || !sample->fresh(now))){
                        const uint32_t probe_slots=std::min(max_ceiling,std::max<uint32_t>(ceiling*2u,8u));
                        const uint64_t cap_share=std::clamp<uint64_t>((total+probe_slots-1)/probe_slots,512ULL*1024,8ULL*1024*1024);
                        const uint64_t aligned=((cap_share+65535ULL)/65536ULL)*65536ULL;
                        request_window=std::min(request_window,std::min(aligned,span_cap));
                    }
                    if(!t.loopback && ceiling>=16){
                        // Guided Self-Scheduling (multi-wave work queue): reserve 2-3 waves
                        // of unassigned chunks so fast warm keep-alive sockets immediately
                        // pull fresh chunks cleanly (0% wasted wire bytes) instead of exiting
                        // after Wave 1, while scaling min chunk floor by fanout so 16-64
                        // thread high-RTT cloud drives never suffer stop-and-wait RTT loss.
                        const uint64_t remaining=total>occupied.bytes()?(total-occupied.bytes()):0;
                        const uint64_t fair_wave=remaining/std::max<uint32_t>(1u,ceiling);
                        const uint32_t target_waves=ceiling>=64?3u:2u;
                        const uint64_t min_wave_span=ceiling>=256
                            ? (65536ULL)
                            : (ceiling>=64 ? (131072ULL) : (262144ULL));
                        const uint64_t wave_span=std::max<uint64_t>(min_wave_span,fair_wave/target_waves);
                        const uint64_t aligned_wave=std::max<uint64_t>(min_wave_span,(wave_span/16384ULL)*16384ULL);
                        request_window=std::min(request_window,aligned_wave);
                    }
                }
            }
        }
        PeerSpeeds tail_samples;
        // Measure the discovery probe's real first-byte latency (already recorded
        // before Wave 1 fans out) so fast direct links (e.g. 5G/CDN < 1.2s) open
        // full ceiling immediately, while congested cross-border routes (>= 1.2s),
        // proxy relays (t.has_proxy), or retry waves pace concurrent COLD handshakes
        // without ever limiting warm keep-alive socket reuse.
        const bool is_https_source=!t.sources.empty() && t.sources.front().is_http &&
            t.sources.front().url.size()>=8 && lower(t.sources.front().url.substr(0,8))=="https://";
        double probe_fb_sec=t.metrics.task_first_byte_microseconds
            ? static_cast<double>(t.metrics.task_first_byte_microseconds)/1e6
            : 0.0;
        if(probe_fb_sec<=0.0){
            for(const auto& req:t.requests){
                if(req->headers_ready && req->headers_at!=Clock::time_point{}){
                    probe_fb_sec=std::chrono::duration<double>(req->headers_at-req->started_at).count();
                    break;
                }
            }
        }
        const bool congested_route=probe_fb_sec>=1.5;
        const bool severe_retry_storm=t.range_retries.size()>=std::max<size_t>(32,ceiling/8) &&
            t.metrics.finished_requests<64;
        const bool pace_cold=is_https_source && ceiling>64 &&
            (t.has_proxy || (congested_route && t.metrics.finished_requests<64) || severe_retry_storm);
        const uint32_t cold_handshake_cap=!pace_cold
            ? ceiling
            : (t.has_proxy
                ? std::clamp<uint32_t>(ceiling/8u,32u,48u)
                : (probe_fb_sec>=2.0 || severe_retry_storm
                    ? std::clamp<uint32_t>(ceiling/8u,48u,64u)
                    : std::clamp<uint32_t>(ceiling/4u,64u,128u)));
        uint32_t in_flight_handshakes=0;
        uint32_t idle_warm_est=0;
        if(pace_cold){
            for(const auto& req:t.requests){
                if(!req->network_done && !req->headers_ready)++in_flight_handshakes;
            }
            const uint32_t pool_est=std::min<uint32_t>(
                std::min<uint32_t>(t.view.peak_active_requests,512u),
                static_cast<uint32_t>(std::min<uint64_t>(t.metrics.finished_requests,512u)));
            if(pool_est>active_net)idle_warm_est=pool_est-active_net;
        }
        while(active_net<ceiling && t.requests.size()<max_in_flight){
            if(pace_cold && idle_warm_est==0 && in_flight_handshakes>=cold_handshake_cap)break;
            auto gap=occupied.gap(total,request_window);
            if(!gap){
                if(!t.tail_assist || !assist_tail(t,tail_samples))break;
                ++active_net;
                if(idle_warm_est>0)--idle_warm_est; else ++in_flight_handshakes;
                continue;
            }
            if(auto retry=t.range_retries.lower_bound(gap->begin);retry!=t.range_retries.end()){
                const auto boundary=retry->first==gap->begin?retry->second.end:retry->first;
                if(boundary>gap->begin){
                    // Retry the original hole intact when possible. Never
                    // stretch it across a live or already completed extent.
                    if(retry->first==gap->begin && boundary>gap->end && boundary-gap->begin<=t.window)
                        gap=occupied.gap(total,boundary-gap->begin);
                    else gap->end=std::min(gap->end,boundary);
                }
            }
            auto before=t.requests.size();start(t,*gap);
            if(t.requests.size()==before)break;
            ++active_net;
            if(idle_warm_est>0)--idle_warm_est; else ++in_flight_handshakes;
            occupied.add(gap->begin,gap->end);
        }
    }
    void step_media(Task& t){
#ifdef TD_WITH_MEDIA
        auto command=t.command.exchange(0);
        if(command==TD_RESUME){t.media_job.reset();{std::lock_guard lock(t.mutex);++t.view.generation;}state(t,TD_QUEUED);}
        else if(command==TD_PAUSE || command==TD_CANCEL){if(t.media_job)t.media_job->control(command);else state(t,command==TD_CANCEL?TD_CANCELLED:TD_PAUSED);}
        else if(command==4){if(t.media_job)t.media_job->fail(t.failure_code,t.failure_message);else state(t,TD_FAILED,t.failure_code,t.failure_message);}
        auto current=state_of(t);if(terminal(current) || current==TD_PAUSED)return;
        if(!t.media_job){
            td::MediaHost host;
            host.submit=[this,&t](const td::MediaFetch& fetch){
                Headers headers=t.headers;bool same=origin(fetch.url)==t.authentication_origin;
                if(!same)std::erase_if(headers,[](const auto& h){auto n=lower(h.first);return n!="user-agent" && n!="accept" && n!="accept-language";});
                std::vector<td_header> values;for(const auto& [name,value]:headers)values.push_back({name.c_str(),value.c_str()});
                td_network_options network{sizeof(network),TD_ABI_VERSION,same?t.username.c_str():nullptr,same?t.password.c_str():nullptr,t.proxy.c_str(),t.ca_bundle.c_str(),nullptr,nullptr,nullptr,t.doh.c_str(),t.http_version,0};
                td_transfer_policy policy{sizeof(policy),TD_ABI_VERSION,t.retry_count,t.host_limit,t.caller_group.c_str()};
                td_request_slice slice{};slice.struct_size=sizeof(slice);slice.abi_version=TD_ABI_VERSION;
                if(fetch.range){slice.offset=fetch.range->offset;slice.length=fetch.range->length;}
                auto destination=td::utf8(fetch.path);td_task_options request{};request.struct_size=sizeof(request);request.abi_version=TD_ABI_VERSION;request.url=fetch.url.c_str();request.destination=destination.c_str();request.stable_key=fetch.key.c_str();request.headers=values.data();request.header_count=static_cast<uint32_t>(values.size());request.connections=1;request.request_window_bytes=67108864;request.connect_timeout_ms=t.connect_ms;request.read_timeout_ms=t.read_ms;request.network=&network;request.policy=&policy;request.maximum_response_bytes=fetch.maximum_bytes;request.representation_id=fetch.key.c_str();
                if(fetch.range)request.slice=&slice;else request.transfer_flags=TD_TRANSFER_WHOLE_FILE|TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE;
                if(fetch.expected_size>=0)request.expected_size=&fetch.expected_size;
                td_task_id id=0;auto result=submit_task(this,&request,&id,nullptr,true);
                if(result==TD_BUSY)throw td::ResourceBusy("Media fetch admission is busy");if(result!=TD_OK)throw std::invalid_argument("Media fetch options rejected");return id;
            };
            host.query=[this](uint64_t id){
                std::lock_guard lock(mutex);auto found=tasks.find(id);if(found==tasks.end())throw std::runtime_error("Media child task missing");auto& child=*found->second;
                std::lock_guard child_lock(child.mutex);td::MediaFetchState result;result.snapshot=child.view;result.metrics=child.metrics;result.effective_url=child.sources.empty()?child.url:child.sources.front().url;
                for(const auto& request:child.requests)if(request->easy){curl_off_t connection=-1;curl_easy_getinfo(request->easy,CURLINFO_CONN_ID,&connection);if(connection>=0)result.connections.push_back(connection);}
                return result;
            };
            host.control=[this](uint64_t id,uint32_t value){auto result=td_task_control(this,id,value);if(result!=TD_OK && result!=TD_BUSY)throw std::runtime_error("Media child control failed");};
            host.forget=[this](uint64_t id){if(td_task_forget(this,id)!=TD_OK)throw std::runtime_error("Media child retirement failed");};
            host.erase_checkpoint=[this](const std::string& key){journal->erase(td::sha256(key));};
            t.media_job=td::create_media_job(t.media_options,directory/"media",disk,std::move(host));
        }
        if(t.finish_media.exchange(false))t.media_job->finish();
        auto old=state_of(t);t.media_job->tick();auto value=t.media_job->snapshot();
        {std::lock_guard lock(t.mutex);value.task_id=t.id;value.generation=t.view.generation;t.view=value;t.atomic_state.store(value.state,std::memory_order_release);t.metrics=t.media_job->metrics();t.media_details=t.media_job->details();}
        emit(t,old==value.state?TD_EVENT_PROGRESS:TD_EVENT_STATE);
#else
        state(t,TD_FAILED,TD_ERROR_POLICY,"Media support was not built");
#endif
    }
    void step_torrent(Task& t,bool allow_task){
#ifdef TD_WITH_BITTORRENT
        auto command=t.command.load();
        if(command==TD_RESUME){t.torrent_job.reset();t.prepared=false;t.command=0;{std::lock_guard lock(t.mutex);++t.view.generation;}state(t,TD_QUEUED);}
        else if(command==4){t.torrent_job.reset();t.prepared=false;release_task(t);t.command=0;state(t,TD_FAILED,t.failure_code,t.failure_message);return;}
        else if(command==TD_PAUSE || command==TD_CANCEL){if(t.torrent_job)t.torrent_job->control(command);else{state(t,command==TD_PAUSE?TD_PAUSED:TD_CANCELLED);t.prepared=false;}t.command=0;}
        if(!t.torrent_job){if(terminal(state_of(t)) || state_of(t)==TD_PAUSED || !allow_task || Clock::now()<t.retry_at)return;if(!admit_task(t))return;state(t,TD_PROBING);t.io_purpose=4;t.io=disk.submit([this,&t]{t.torrent_job=td::create_torrent_job(t.torrent_options,directory/"torrent");return std::string{};});return;}
        std::vector<std::pair<std::string,uint16_t>> peers;{std::lock_guard lock(t.mutex);peers.swap(t.peer_requests);}
        for(auto& [host,port]:peers)t.torrent_job->connect_peer(host,port);
        auto old=state_of(t);t.torrent_job->tick();auto value=t.torrent_job->snapshot();
        {std::lock_guard lock(t.mutex);value.task_id=t.id;value.generation=t.view.generation;t.view=value;t.atomic_state.store(value.state,std::memory_order_release);}
        if(value.state==TD_PAUSED || terminal(value.state)){t.prepared=false;release_task(t);}
        emit(t,old==value.state?TD_EVENT_PROGRESS:TD_EVENT_STATE);
#else
        (void)allow_task;state(t,TD_FAILED,TD_ERROR_POLICY,"BitTorrent module was not built");
#endif
    }
    void run() noexcept{
        try{
            while(!stopping){
                disk.clear_wakeup();
                if(network_changed.exchange(false)){
#ifdef CURLMNWC_CLEAR_ALL
                    if(curl_multi_setopt(multi,CURLMOPT_NETWORK_CHANGED,CURLMNWC_CLEAR_ALL)!=CURLM_OK)
                        throw std::runtime_error("Cannot reset transport caches");
#endif
                    network_epoch.fetch_add(1,std::memory_order_release);
                    dispatch_ready=true;
                }
                const auto tv=tasks_version.load(std::memory_order_acquire);
                if(tv!=cached_tasks_version){fill_tasks(loop_tasks);cached_tasks_version=tv;}
                auto& current=loop_tasks;if(current.size()>1)std::rotate(current.begin(),current.begin()+(rotation++%current.size()),current.end());
                uint32_t admitted=0;for(auto& t:current)if(t->prepared || t->io_purpose==1 || t->io_purpose==4)++admitted;
                const uint32_t task_cap=max_tasks.load(std::memory_order_relaxed);
                for(auto& t:current){try{bool before=t->prepared || t->io_purpose==1 || t->io_purpose==4;step(*t,admitted<task_cap);bool after=t->prepared || t->io_purpose==1 || t->io_purpose==4;if(!before && after)++admitted;if(before && !after && admitted)--admitted;}catch(const td::IntegrityError&){fail(*t,TD_ERROR_INTEGRITY,"Saved bytes failed integrity verification");}catch(const std::exception& e){if(t->command.load()==0 && !stopping.load())fail(*t,TD_ERROR_STORAGE,std::string("Storage operation failed: ")+e.what()+"; checkpoint retained");}catch(...){if(t->command.load()==0 && !stopping.load())fail(*t,TD_ERROR_STORAGE,"Storage operation failed; checkpoint retained");}}
                int running=0;auto performed=curl_multi_perform(multi,&running);if(performed!=CURLM_OK)throw std::runtime_error(std::string("HTTP event loop failed: ")+curl_multi_strerror(performed));
                int left=0;
                while(auto* message=curl_multi_info_read(multi,&left))if(message->msg==CURLMSG_DONE){Request* r=nullptr;curl_easy_getinfo(message->easy_handle,CURLINFO_PRIVATE,&r);if(!r)continue;r->network_result=message->data.result;detach(*r);flush(*r);if(r->network_result==CURLE_OK && !r->error && !r->redirect && !r->restart_whole && r->status==206)dispatch_ready=true;}
                // Throttle per-tick HTTP metric scraping & progress event queuing
                // to every 80ms so high-throughput reactor loops stay zero-overhead.
                const auto emit_now=Clock::now();
                for(auto& t:current)if((!t->requests.empty() || t->fast_http) && (t->last_progress_emit==Clock::time_point{} || emit_now-t->last_progress_emit>=std::chrono::milliseconds(80))){
                    t->last_progress_emit=emit_now;
                    if(t->fast_http)sync_fast_http_progress(*t);
                    else refresh_http_metrics(*t);
                    emit(*t,TD_EVENT_PROGRESS);
                }
                // Network, completed disk work and resource release wake the
                // reactor. Only protocol/rate/retry timers require a deadline.
                long timeout=dispatch_ready?0:1000;dispatch_ready=false;auto now=Clock::now();
                for(const auto& t:current){
                    auto status=state_of(*t);if(terminal(status) || status==TD_PAUSED)continue;
                    if(t->fast_http){
                        if(t->fast_http->finished())timeout=0;
                        else timeout=std::min(timeout,50L);
                    }
                    if(t->torrent_job)timeout=std::min(timeout,50L);
                    if(t->media_job)timeout=std::min(timeout,t->media_job->next_timer());
                    if(t->retry_at>now)timeout=std::min(timeout,static_cast<long>(std::max<int64_t>(1,std::chrono::duration_cast<std::chrono::milliseconds>(t->retry_at-now).count())));
                    for(const auto& [offset,retry]:t->range_retries){
                        (void)offset;
                        if(retry.ready_at>now)timeout=std::min(timeout,static_cast<long>(std::max<int64_t>(
                            1,std::chrono::duration_cast<std::chrono::milliseconds>(retry.ready_at-now).count())));
                    }
                    if(t->command.load() && !t->io.valid() && t->requests.empty())timeout=0;
                    if(t->range_supported && !t->requests.empty()){
                        const bool fast_tail=!t->loopback && t->total>0 && t->metrics.finished_requests>=16 && t->requests.size()<=24;
                        timeout=std::min(timeout,fast_tail?40L:125L);
                    }
                    else if(!t->requests.empty())timeout=std::min(timeout,250L);
                    for(const auto& request:t->requests){
                        if(can_resume_write(*request))timeout=0;
                        else if(request->paused && request->resume_at>now)
                            timeout=std::min(timeout,static_cast<long>(std::chrono::ceil<std::chrono::milliseconds>(request->resume_at-now).count()));
                        if(request->network_done && !pending_writes(*request) && !request->block_used)timeout=0;
                    }
                }
                timeout=td::process_resources().next_timer(timeout);
                if(running==0 && current.empty())trim_idle_pools();
                if(timeout>0){
                    if(!disk.enter_poll()){
                        int n=0;curl_multi_poll(multi,nullptr,0,timeout,&n);
                        disk.leave_poll();
                    }
                }else{
                    int n=0;curl_multi_poll(multi,nullptr,0,0,&n);
                }
            }
        }catch(...){for(auto& t:list())if(!terminal(state_of(*t)))try{fail(*t,TD_ERROR_NETWORK,"Engine loop failed");}catch(...) {}}
        for(auto& t:list()){
            try{
                if(t->media_job)t->media_job->shutdown();
                collect_io(*t,true);
                if(t->torrent_job){
                    auto s=t->torrent_job->snapshot();
                    if(!terminal(s.state) && s.state!=TD_PAUSED){
                        t->torrent_job->control(TD_PAUSE);
                        auto deadline=Clock::now()+std::chrono::seconds(5);
                        while(Clock::now()<deadline){
                            t->torrent_job->tick();
                            if(t->torrent_job->snapshot().state==TD_PAUSED)break;
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                    }
                    t->torrent_job.reset();
                }
                stop_requests(*t);
                checkpoint(*t);
                close_target(*t);
                if(!terminal(state_of(*t)) && state_of(*t)!=TD_PAUSED)state(*t,TD_PAUSED);
            }catch(...){
                stop_requests(*t);
                try{close_target(*t);}catch(...){}
            }
        }
    }
};

namespace {
Request::~Request(){
    if(engine){
        for(auto& write:writes)if(write.valid())try{engine->disk.wait_slot(write);}catch(...){}
        for(auto& block:blocks)engine->recycle_buffer(block_capacity,std::move(block));
    }
    if(easy)curl_easy_cleanup(easy);if(curl_headers)curl_slist_free_all(curl_headers);if(lease_id)td::process_resources().release(lease_id);
}
}

extern "C" {
#ifndef TD_WITH_METALINK
int32_t td_metalink_submit(td_engine*,const char*,uint32_t,const char*,const char*,const td_task_options*,td_task_id*){return TD_UNSUPPORTED;}
#endif
uint32_t td_abi_version(void){return TD_ABI_VERSION;}
int32_t td_engine_resources(td_resource_snapshot* out){
    if(!out || out->struct_size<offsetof(td_resource_snapshot,queued_tasks) || out->abi_version!=TD_ABI_VERSION)return TD_INVALID;
    try{auto value=td::process_resources().snapshot();out->admitted_tasks=value.tasks;out->reserved_connections=value.connections;out->admitted_payload_bytes=value.buffers;out->external_transfers=value.external_transfers;if(out->struct_size>=sizeof(*out))out->queued_tasks=value.queued_tasks;return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_engine_create(const td_engine_options* o,td_engine** out){
    if(!out)return TD_INVALID;*out=nullptr;
    if(!o || o->struct_size<offsetof(td_engine_options,global_speed_limit_bytes_per_second) || o->abi_version!=TD_ABI_VERSION || !o->checkpoint_directory || !*o->checkpoint_directory || o->max_active_tasks<1 || o->max_active_tasks>64 || o->max_total_connections<1 || o->max_total_connections>4096 || o->buffer_budget_bytes<td::ResourceDomain::request_buffer_bytes || (o->flags&~TD_TEST_ALLOW_LOOPBACK))return TD_INVALID;
    try{curl_ready();*out=new td_engine(*o);return TD_OK;}catch(...){return TD_IO_ERROR;}
}
int32_t td_engine_destroy(td_engine* e){try{delete e;return TD_OK;}catch(...){return TD_INTERNAL;}}
int32_t td_engine_network_changed(td_engine* e){
    if(!e)return TD_INVALID;
    e->network_changed=true;
    return curl_multi_wakeup(e->multi)==CURLM_OK?TD_OK:TD_INTERNAL;
}
int32_t td_engine_set_speed_limit(td_engine* e,uint64_t speed){if(!e || speed>max_offset)return TD_INVALID;try{td::process_resources().set_speed(e->domain_id,speed);return TD_OK;}catch(...){return TD_INTERNAL;}}
int32_t td_engine_set_max_active_tasks(td_engine* e,uint32_t max_active_tasks){
    if(!e || max_active_tasks<1 || max_active_tasks>64)return TD_INVALID;
    try{
        e->max_tasks.store(max_active_tasks,std::memory_order_relaxed);
        td::process_resources().set_max_tasks(e->domain_id,max_active_tasks);
        return curl_multi_wakeup(e->multi)==CURLM_OK?TD_OK:TD_INTERNAL;
    }catch(...){return TD_INTERNAL;}
}
int32_t td_task_set_speed_limit(td_engine* e,td_task_id id,uint64_t speed){
    if(!e || speed>max_offset)return TD_INVALID;
    std::shared_ptr<Task> task;
    {std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;task=it->second;}
    task->task_speed_limit.store(speed,std::memory_order_relaxed);
    return curl_multi_wakeup(e->multi)==CURLM_OK?TD_OK:TD_INTERNAL;
}
int32_t td_task_apply_policy(td_engine* e,td_task_id id,const td_task_policy_update* u){
    if(!e || !u || u->struct_size<sizeof(td_task_policy_update) || u->abi_version!=TD_ABI_VERSION || u->reserved!=0)return TD_INVALID;
    const uint32_t known_mask=TD_POLICY_CONNECTIONS|TD_POLICY_REQUEST_WINDOW|TD_POLICY_TRANSFER_FLAGS|TD_POLICY_HTTP_VERSION|TD_POLICY_SPEED_LIMIT|TD_POLICY_RETRY_DELAY_MS;
    if((u->mask & ~known_mask)!=0)return TD_INVALID;
    const uint32_t known_transfer_flags=TD_TRANSFER_WHOLE_FILE|TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE|TD_TRANSFER_SKIP_FINAL_HASH|TD_TRANSFER_AUTO_CONCURRENCY|TD_TRANSFER_DISABLE_DYNAMIC_SPLIT|TD_TRANSFER_DISABLE_TAIL_ASSIST|TD_TRANSFER_SLOW_START;
    if((u->mask & TD_POLICY_TRANSFER_FLAGS) && (u->transfer_flags & ~known_transfer_flags)!=0)return TD_INVALID;
    if((u->mask & TD_POLICY_CONNECTIONS) && (u->connections<1 || u->connections>512))return TD_INVALID;
    if((u->mask & TD_POLICY_REQUEST_WINDOW) && (u->request_window_bytes<8192 || u->request_window_bytes>67108864))return TD_INVALID;
    if((u->mask & TD_POLICY_HTTP_VERSION) && u->http_version>3)return TD_INVALID;
    if((u->mask & TD_POLICY_SPEED_LIMIT) && u->speed_limit_bytes_per_second>max_offset)return TD_INVALID;
    if((u->mask & TD_POLICY_RETRY_DELAY_MS) && u->retry_delay_ms>300000)return TD_INVALID;
    std::shared_ptr<Task> task;
    {std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;task=it->second;}
    // Queue the update under task->mutex and let the single reactor thread apply all
    // fields inside step(), preventing any cross-thread data race or stale speed-limit overwrite.
    {
        std::lock_guard task_lock(task->mutex);
        auto& dst=task->pending_policy;
        dst.struct_size=sizeof(dst);
        dst.abi_version=TD_ABI_VERSION;
        dst.mask|=u->mask;
        if(u->mask & TD_POLICY_CONNECTIONS)dst.connections=u->connections;
        if(u->mask & TD_POLICY_REQUEST_WINDOW)dst.request_window_bytes=u->request_window_bytes;
        if(u->mask & TD_POLICY_TRANSFER_FLAGS)dst.transfer_flags=u->transfer_flags;
        if(u->mask & TD_POLICY_HTTP_VERSION)dst.http_version=u->http_version;
        if(u->mask & TD_POLICY_SPEED_LIMIT)dst.speed_limit_bytes_per_second=u->speed_limit_bytes_per_second;
        if(u->mask & TD_POLICY_RETRY_DELAY_MS)dst.retry_delay_ms=u->retry_delay_ms;
        task->has_pending_policy.store(true,std::memory_order_release);
    }
    return curl_multi_wakeup(e->multi)==CURLM_OK?TD_OK:TD_INTERNAL;
}
static int32_t submit_task(td_engine* e,const td_task_options* o,td_task_id* out,const td::MediaOptions* media,bool internal,const char* ed2k_link){
    clear_last_error();
    if(!e || !o || !out || o->struct_size<offsetof(td_task_options,network) || o->abi_version!=TD_ABI_VERSION || !o->url || !o->destination || !*o->destination || !o->stable_key || !*o->stable_key || o->connections<1 || o->connections>512 || o->request_window_bytes<8192 || o->request_window_bytes>67108864 || o->header_count>64 || (o->header_count && !o->headers)){set_last_error("invalid task options");return TD_INVALID;}
    try{
        if(!url_ok(o->url)){set_last_error("unsupported or malformed url");return TD_UNSUPPORTED;}
        auto t=std::make_shared<Task>();t->url=o->url;
        try{t->target=td::logical_path(td::canonical_target(path_of(o->destination)));}catch(const std::exception& ex){set_last_error(std::string("canonical_target: ")+ex.what());return TD_IO_ERROR;}
        t->key=td::sha256(o->stable_key);t->expected=o->expected_sha256?lower(o->expected_sha256):"";
        if(!t->expected.empty() && (t->expected.size()!=64 || t->expected.find_first_not_of("0123456789abcdef")!=std::string::npos))return TD_INVALID;
        t->headers=copy_headers(o->headers,o->header_count);
        t->authentication_origin=origin(t->url);
        if(o->struct_size>=offsetof(td_task_options,network)+sizeof(o->network) && o->network){const auto& n=*o->network;if(n.struct_size<sizeof(n) || n.abi_version!=TD_ABI_VERSION || n.http_version>3 || (n.reserved&~TD_NET_INSECURE_TLS))return TD_INVALID;auto copy=[](const char* value){return value?std::string(value):std::string{};};t->username=copy(n.username);t->password=copy(n.password);t->proxy=copy(n.proxy);t->ca_bundle=copy(n.ca_bundle);t->known_hosts=copy(n.ssh_known_hosts);t->public_key=copy(n.ssh_public_key);t->private_key=copy(n.ssh_private_key);t->doh=copy(n.doh_url);t->http_version=n.http_version;t->insecure_tls=(n.reserved&TD_NET_INSECURE_TLS)!=0;if(!t->proxy.empty()){t->has_proxy=true;t->proxy_port=proxy_port_of(t->proxy);}}
        if(o->struct_size>=offsetof(td_task_options,policy)+sizeof(o->policy) && o->policy){auto& p=*o->policy;if(p.struct_size<sizeof(p) || p.abi_version!=TD_ABI_VERSION || p.retry_count>50 || p.max_connections_per_host>4096)return TD_INVALID;t->retry_count=p.retry_count;t->host_limit=p.max_connections_per_host?p.max_connections_per_host:512;if(p.cooldown_group){t->caller_group=p.cooldown_group;t->cooldown_group=td::sha256(t->caller_group);}}
        if(o->struct_size>=offsetof(td_task_options,slice)+sizeof(o->slice) && o->slice){auto& s=*o->slice;if(s.struct_size<sizeof(s) || s.abi_version!=TD_ABI_VERSION || !s.length || s.offset>max_offset || s.length>max_offset-s.offset || !http_url(t->url))return TD_INVALID;t->source_offset=s.offset;t->source_length=static_cast<int64_t>(s.length);}
        if(o->struct_size>=offsetof(td_task_options,maximum_response_bytes)+sizeof(o->maximum_response_bytes))t->maximum_bytes=o->maximum_response_bytes;
        if(o->struct_size>=offsetof(td_task_options,representation_id)+sizeof(o->representation_id) && o->representation_id)t->representation_id=o->representation_id;
        t->sources.push_back({t->url,t->representation_id,t->headers});
        if(o->struct_size>=offsetof(td_task_options,expected_size) && o->mirror_count){
            if(o->mirror_count>32 || !o->mirrors || t->expected.empty() || !http_url(t->url))return TD_INVALID;
            for(uint32_t i=0;i<o->mirror_count;++i){
                const auto& source=o->mirrors[i];
                if(source.struct_size<offsetof(td_source_options,representation_id) || source.abi_version!=TD_ABI_VERSION || !source.url || !http_url(source.url) || !url_ok(source.url))return TD_INVALID;
                t->sources.push_back({source.url,source.struct_size>=sizeof(source) && source.representation_id?source.representation_id:"",copy_headers(source.headers,source.header_count)});
            }
        }
        if(o->struct_size>=offsetof(td_task_options,transfer_flags) && o->expected_size){if(*o->expected_size<0)return TD_INVALID;t->expected_length=*o->expected_size;}
        if(o->struct_size>=sizeof(td_task_options)){
            constexpr uint32_t valid_flags=TD_TRANSFER_WHOLE_FILE|TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE|TD_TRANSFER_SKIP_FINAL_HASH|TD_TRANSFER_AUTO_CONCURRENCY|TD_TRANSFER_DISABLE_DYNAMIC_SPLIT|TD_TRANSFER_DISABLE_TAIL_ASSIST|TD_TRANSFER_SLOW_START;
            if(o->transfer_flags&~valid_flags)return TD_INVALID;
            t->whole_file=(o->transfer_flags&TD_TRANSFER_WHOLE_FILE)!=0;
            t->restart_unverifiable=(o->transfer_flags&TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE)!=0;
            t->skip_final_hash=(o->transfer_flags&TD_TRANSFER_SKIP_FINAL_HASH)!=0;
            t->auto_concurrency=(o->transfer_flags&TD_TRANSFER_AUTO_CONCURRENCY)!=0;
            t->slow_start=(o->transfer_flags&TD_TRANSFER_SLOW_START)!=0;
            t->dynamic_split=(o->transfer_flags&TD_TRANSFER_DISABLE_DYNAMIC_SPLIT)==0;
            t->tail_assist=(o->transfer_flags&TD_TRANSFER_DISABLE_TAIL_ASSIST)==0;
            if(t->whole_file && t->source_length>=0)return TD_INVALID;
        }
        if(ed2k_link){
            if(!http_url(t->url) || t->source_length>=0)return TD_INVALID;
            auto link=td::ed2k::parse_ed2k_file_link(ed2k_link);
            if(t->expected_length>=0 && link.size!=static_cast<uint64_t>(t->expected_length))return TD_INVALID;
            t->expected_length=static_cast<int64_t>(link.size);
            t->maximum_bytes=t->maximum_bytes?std::min(t->maximum_bytes,link.size):link.size;
            t->key=td::sha256(t->key+"-ed2k-"+std::string(reinterpret_cast<const char*>(link.file_hash.data()),link.file_hash.size()));
            t->ed2k=std::move(link);
        }
        t->internal=internal;
        if(media){
            if(e->buffer_budget<4*1024*1024)return TD_UNSUPPORTED;
            if(!http_url(t->url) || t->sources.size()>1 || t->source_length>=0)return TD_UNSUPPORTED;
            t->media=true;t->media_options=*media;t->media_options.url=t->url;t->media_options.target=t->target;t->media_options.key=t->key;t->media_options.expected_sha256=t->expected;t->media_options.expected_size=t->expected_length;
            t->media_options.parallel=std::min(t->media_options.parallel,o->connections);
            std::string identity;for(const auto& part:{t->representation_id.empty()?t->url:t->representation_id,t->cooldown_group,t->expected,std::to_string(t->expected_length),std::to_string(media->protocol),std::to_string(media->maximum_bandwidth),media->audio_language,media->video_id,media->audio_id})identity+=std::to_string(part.size())+":"+part;
            t->media_options.identity=td::sha256(identity);
        }
        if(url_part(t->url,CURLUPART_SCHEME)=="sftp" && t->known_hosts.empty())return TD_INVALID;
        for(auto& src:t->sources)cache_source(*t,src);
        t->connections=o->connections;t->window=o->request_window_bytes;t->connect_ms=o->connect_timeout_ms?o->connect_timeout_ms:10000;t->read_ms=o->read_timeout_ms?o->read_timeout_ms:30000;t->loopback=(e->flags&TD_TEST_ALLOW_LOOPBACK)!=0;
        std::lock_guard lock(e->mutex);if(e->tasks.size()>=128 || e->events.size()>1900)return TD_BUSY;
        for(auto& [id,old]:e->tasks){(void)id;std::lock_guard task_lock(old->mutex);if(!terminal(old->view.state) && (old->key==t->key || old->target==t->target))return TD_BUSY;}
        t->id=++e->next_id;t->view.struct_size=sizeof(td_snapshot);t->view.abi_version=TD_ABI_VERSION;t->view.task_id=t->id;t->view.generation=1;t->view.total_bytes=-1;e->tasks[t->id]=t;e->tasks_version.fetch_add(1,std::memory_order_release);*out=t->id;curl_multi_wakeup(e->multi);return TD_OK;
    }catch(const std::invalid_argument& ex){set_last_error(ex.what());return TD_INVALID;}catch(const std::exception& ex){set_last_error(ex.what());return TD_INTERNAL;}catch(...){set_last_error("unknown C++ exception in submit_task");return TD_INTERNAL;}
}
int32_t td_ed2k_http_submit(td_engine* e,const char* link,const td_task_options* o,td_task_id* out){
    if(!link || !*link)return TD_INVALID;
    return submit_task(e,o,out,nullptr,false,link);
}
int32_t td_task_submit(td_engine* e,const td_task_options* o,td_task_id* out){return submit_task(e,o,out,nullptr,false);}
int32_t td_media_submit(td_engine* e,const td_media_options* o,td_task_id* out){
#ifdef TD_WITH_MEDIA
    if(!e || !o || !out || o->struct_size<sizeof(*o) || o->abi_version!=TD_ABI_VERSION || !o->transfer || o->protocol>TD_MEDIA_DASH || o->parallel_segments>16 || o->maximum_segment_bytes>1073741824 || o->recording_seconds>604800)return TD_INVALID;
    try{
        td::MediaOptions media;media.protocol=o->protocol;media.parallel=o->parallel_segments?o->parallel_segments:4;media.maximum_bandwidth=o->maximum_bandwidth;media.maximum_segment_bytes=o->maximum_segment_bytes?o->maximum_segment_bytes:67108864;media.record_seconds=o->recording_seconds;
        if(media.maximum_segment_bytes<16)return TD_INVALID;
        if(o->audio_language)media.audio_language=o->audio_language;if(o->video_representation)media.video_id=o->video_representation;if(o->audio_representation)media.audio_id=o->audio_representation;
        if(media.audio_language.size()>32 || media.video_id.size()>128 || media.audio_id.size()>128)return TD_INVALID;
        return submit_task(e,o->transfer,out,&media,false);
    }catch(...){return TD_INTERNAL;}
#else
    (void)e;(void)o;(void)out;return TD_UNSUPPORTED;
#endif
}
int32_t td_media_finish(td_engine* e,td_task_id id){
    if(!e)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto found=e->tasks.find(id);if(found==e->tasks.end())return TD_NOT_FOUND;auto& t=*found->second;std::lock_guard task_lock(t.mutex);if(!t.media)return TD_UNSUPPORTED;if(terminal(t.view.state) || t.view.state==TD_PAUSED)return TD_BUSY;t.finish_media=true;curl_multi_wakeup(e->multi);return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_media_query(td_engine* e,td_task_id id,td_media_details* out){
    if(!e || !out || out->struct_size<sizeof(*out) || out->abi_version!=TD_ABI_VERSION)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto found=e->tasks.find(id);if(found==e->tasks.end())return TD_NOT_FOUND;std::lock_guard task_lock(found->second->mutex);if(!found->second->media)return TD_UNSUPPORTED;*out=found->second->media_details;out->struct_size=sizeof(*out);out->abi_version=TD_ABI_VERSION;return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_torrent_submit(td_engine* e,const td_torrent_options* o,td_task_id* out){
#ifdef TD_WITH_BITTORRENT
    if(!e || !o || !out || o->struct_size<sizeof(*o) || o->abi_version!=TD_ABI_VERSION || !o->torrent_file_or_magnet || !*o->torrent_file_or_magnet || !o->destination_directory || !*o->destination_directory || !o->stable_key || !*o->stable_key || o->peer_limit<1 || o->peer_limit>256 || o->seed_seconds>86400 || o->selected_file_count>10000 || (o->selected_file_count && !o->selected_files))return TD_INVALID;
    try{auto t=std::make_shared<Task>();t->torrent=true;t->key=td::sha256(o->stable_key);t->target=td::utf8(td::fs::weakly_canonical(td::fs::absolute(path_of(o->destination_directory))));t->torrent_options.source=o->torrent_file_or_magnet;t->torrent_options.destination=t->target;t->torrent_options.key=o->stable_key;t->torrent_options.peers=o->peer_limit;t->torrent_options.seed_seconds=o->seed_seconds;t->torrent_options.test_loopback=(e->flags&TD_TEST_ALLOW_LOOPBACK)!=0;t->torrent_options.notify=[e]{curl_multi_wakeup(e->multi);};for(uint32_t i=0;i<o->selected_file_count;++i){if(o->selected_files[i]<0)return TD_INVALID;t->torrent_options.selected_files.push_back(o->selected_files[i]);}
        auto& selected=t->torrent_options.selected_files;std::sort(selected.begin(),selected.end());selected.erase(std::unique(selected.begin(),selected.end()),selected.end());
        if(o->struct_size>=sizeof(td_torrent_limits)){auto* limits=reinterpret_cast<const td_torrent_limits*>(o);if(limits->download_bytes_per_second>INT32_MAX || limits->upload_bytes_per_second>INT32_MAX)return TD_INVALID;t->torrent_options.download_limit=limits->download_bytes_per_second;t->torrent_options.upload_limit=limits->upload_bytes_per_second;}
        std::lock_guard lock(e->mutex);if(e->tasks.size()>=128)return TD_BUSY;for(auto& [id,old]:e->tasks){(void)id;std::lock_guard task_lock(old->mutex);if(!terminal(old->view.state) && (old->key==t->key || old->target==t->target))return TD_BUSY;}
        t->id=++e->next_id;t->view.struct_size=sizeof(td_snapshot);t->view.abi_version=TD_ABI_VERSION;t->view.task_id=t->id;t->view.generation=1;t->view.total_bytes=-1;e->tasks[t->id]=t;e->tasks_version.fetch_add(1,std::memory_order_release);*out=t->id;curl_multi_wakeup(e->multi);return TD_OK;
    }catch(...){return TD_INTERNAL;}
#else
    (void)e;(void)o;(void)out;return TD_UNSUPPORTED;
#endif
}
int32_t td_torrent_connect_peer(td_engine* e,td_task_id id,const char* address,uint16_t port){
    if(!e || !address || !*address || !port)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;auto& t=*it->second;std::lock_guard task_lock(t.mutex);if(!t.torrent)return TD_UNSUPPORTED;if(t.peer_requests.size()>=256)return TD_BUSY;t.peer_requests.emplace_back(address,port);curl_multi_wakeup(e->multi);return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_task_replace_source(td_engine* e,td_task_id id,const td_source_options* source){
    if(!e || !source || source->struct_size<offsetof(td_source_options,representation_id) || source->abi_version!=TD_ABI_VERSION || !source->url)return TD_INVALID;
    try{if(!url_ok(source->url))return TD_UNSUPPORTED;auto headers=copy_headers(source->headers,source->header_count);std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;auto& t=*it->second;std::lock_guard task_lock(t.mutex);if(t.torrent || t.media)return TD_UNSUPPORTED;if(http_url(t.url)!=http_url(source->url) || (!http_url(t.url) && url_part(t.url,CURLUPART_SCHEME)!=url_part(source->url,CURLUPART_SCHEME)) || (url_part(t.url,CURLUPART_SCHEME)=="https" && url_part(source->url,CURLUPART_SCHEME)!="https"))return TD_UNSUPPORTED;if(t.view.state!=TD_PAUSED && t.view.state!=TD_FAILED)return TD_BUSY;if(t.command.load())return TD_BUSY;t.replacement_url=source->url;t.replacement_headers=std::move(headers);t.replacement_representation=(source->struct_size>=sizeof(*source) && source->representation_id)?source->representation_id:t.representation_id;t.source_replaced=true;return TD_OK;}catch(const std::invalid_argument&){return TD_INVALID;}catch(...){return TD_INTERNAL;}
}
int32_t td_task_forget(td_engine* e,td_task_id id){
    if(!e)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;{std::lock_guard task_lock(it->second->mutex);if(!terminal(it->second->view.state) && it->second->view.state!=TD_PAUSED)return TD_BUSY;if(it->second->command.load())return TD_BUSY;}e->tasks.erase(it);e->tasks_version.fetch_add(1,std::memory_order_release);std::erase_if(e->events,[&](auto& event){return event.snapshot.task_id==id;});return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_task_control(td_engine* e,td_task_id id,uint32_t command){
    if(!e || command<TD_PAUSE || command>TD_CANCEL)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;auto& t=*it->second;std::lock_guard task_lock(t.mutex);
        if(command==TD_RESUME){if(t.view.state!=TD_PAUSED && t.view.state!=TD_FAILED)return TD_BUSY;}else if(terminal(t.view.state))return TD_BUSY;
        if(t.command.load()!=0)return TD_BUSY;if(command==TD_PAUSE){t.view.state=TD_PAUSING;t.atomic_state.store(TD_PAUSING,std::memory_order_release);}t.command=command;curl_multi_wakeup(e->multi);return TD_OK;
    }catch(...){return TD_INTERNAL;}
}
int32_t td_task_query(td_engine* e,td_task_id id,td_snapshot* out){
    if(!e || !out || out->struct_size<sizeof(*out) || out->abi_version!=TD_ABI_VERSION)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;std::lock_guard task_lock(it->second->mutex);*out=it->second->view;return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_task_transfer_stats(td_engine* e,td_task_id id,td_transfer_stats* out){
    if(!e || !out || out->struct_size<sizeof(*out) || out->abi_version!=TD_ABI_VERSION)return TD_INVALID;
    try{
        std::lock_guard lock(e->mutex);
        auto it=e->tasks.find(id);
        if(it==e->tasks.end())return TD_NOT_FOUND;
        auto& task=*it->second;
        std::lock_guard task_lock(task.mutex);
        if(task.media || task.torrent)return TD_UNSUPPORTED;
        *out=task.stats;
        out->struct_size=sizeof(*out);out->abi_version=TD_ABI_VERSION;
        return TD_OK;
    }catch(...){return TD_INTERNAL;}
}
int32_t td_task_http_metrics(td_engine* e,td_task_id id,td_http_metrics* out){
    if(!e || !out || out->struct_size<sizeof(*out) || out->abi_version!=TD_ABI_VERSION)return TD_INVALID;
    try{std::lock_guard lock(e->mutex);auto it=e->tasks.find(id);if(it==e->tasks.end())return TD_NOT_FOUND;std::lock_guard task_lock(it->second->mutex);if(it->second->torrent)return TD_UNSUPPORTED;*out=it->second->metrics;out->struct_size=sizeof(*out);out->abi_version=TD_ABI_VERSION;return TD_OK;}catch(...){return TD_INTERNAL;}
}
int32_t td_engine_wait(td_engine* e,td_event* out,uint32_t capacity,uint32_t* count,uint32_t timeout_ms){
    if(!e || !count || (capacity && !out) || capacity>2048)return TD_INVALID;
    try{
        std::unique_lock lock(e->mutex);
        if(timeout_ms && capacity)e->event_ready.wait_for(lock,std::chrono::milliseconds(timeout_ms),
                                                          [&]{return !e->events.empty();});
        *count=std::min(capacity,static_cast<uint32_t>(e->events.size()));
        for(uint32_t i=0;i<*count;++i){out[i]=e->events.front();e->events.pop_front();}
        if(!e->events.empty() && *count)e->event_ready.notify_one();
        return TD_OK;
    }catch(...){return TD_INTERNAL;}
}
int32_t td_engine_poll(td_engine* e,td_event* out,uint32_t capacity,uint32_t* count){
    return td_engine_wait(e,out,capacity,count,0);
}
const char* td_last_error(void){
    return g_last_error.c_str();
}
}
