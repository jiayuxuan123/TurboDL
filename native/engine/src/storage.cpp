#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "storage.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#else
#include <fcntl.h>
#if defined(__linux__)
#include <linux/falloc.h>
#endif
#include <sys/file.h>
#include <unistd.h>
#include <openssl/evp.h>
#endif
namespace td {
namespace {
#ifdef _WIN32
class SoftSha256 {
public:
    SoftSha256(){reset();}
    void reset(){
        state_={0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
        total_=0;buf_len_=0;
    }
    void update(const void* data,size_t n){
        const auto* p=reinterpret_cast<const unsigned char*>(data);
        total_+=n;
        if(buf_len_>0){
            size_t take=std::min(n,64-buf_len_);
            std::memcpy(buf_.data()+buf_len_,p,take);
            buf_len_+=take;p+=take;n-=take;
            if(buf_len_==64){transform(buf_.data());buf_len_=0;}
        }
        while(n>=64){transform(p);p+=64;n-=64;}
        if(n>0){std::memcpy(buf_.data(),p,n);buf_len_=n;}
    }
    void finish(unsigned char* out){
        uint64_t bits=total_*8u;
        unsigned char pad=0x80;update(&pad,1);
        unsigned char zero=0;
        while(buf_len_!=56)update(&zero,1);
        unsigned char len[8];
        for(int i=0;i<8;++i)len[i]=static_cast<unsigned char>((bits>>(56-8*i))&0xffu);
        update(len,8);
        for(int i=0;i<8;++i){
            out[4*i]=static_cast<unsigned char>((state_[i]>>24)&0xffu);
            out[4*i+1]=static_cast<unsigned char>((state_[i]>>16)&0xffu);
            out[4*i+2]=static_cast<unsigned char>((state_[i]>>8)&0xffu);
            out[4*i+3]=static_cast<unsigned char>(state_[i]&0xffu);
        }
    }
private:
    static uint32_t rotr(uint32_t x,unsigned r){return (x>>r)|(x<<(32-r));}
    void transform(const unsigned char* block){
        static constexpr uint32_t k[64]={
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        uint32_t w[64];
        for(int i=0;i<16;++i)w[i]=(uint32_t(block[4*i])<<24)|(uint32_t(block[4*i+1])<<16)|(uint32_t(block[4*i+2])<<8)|uint32_t(block[4*i+3]);
        for(int i=16;i<64;++i){
            uint32_t s0=rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3);
            uint32_t s1=rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);
            w[i]=w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=state_[0],b=state_[1],c=state_[2],d=state_[3],e=state_[4],f=state_[5],g=state_[6],h=state_[7];
        for(int i=0;i<64;++i){
            uint32_t S1=rotr(e,6)^rotr(e,11)^rotr(e,25);
            uint32_t ch=(e&f)^((~e)&g);
            uint32_t t1=h+S1+ch+k[i]+w[i];
            uint32_t S0=rotr(a,2)^rotr(a,13)^rotr(a,22);
            uint32_t maj=(a&b)^(a&c)^(b&c);
            uint32_t t2=S0+maj;
            h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        state_[0]+=a;state_[1]+=b;state_[2]+=c;state_[3]+=d;state_[4]+=e;state_[5]+=f;state_[6]+=g;state_[7]+=h;
    }
    std::array<uint32_t,8> state_{};
    std::array<unsigned char,64> buf_{};
    uint64_t total_=0;
    size_t buf_len_=0;
};
#endif
class Digest {
public:
#ifdef _WIN32
    Digest(){
        auto alg=algorithm();
        if(!alg || BCryptCreateHash(alg,&hash_,nullptr,0,nullptr,0,0)<0){
            hash_=nullptr;use_soft_=true;soft_.reset();
        }
    }
    ~Digest(){if(hash_)BCryptDestroyHash(hash_);}
    void update(const void* p,size_t n){
        if(use_soft_){soft_.update(p,n);return;}
        if(BCryptHashData(hash_,reinterpret_cast<PUCHAR>(const_cast<void*>(p)),static_cast<ULONG>(n),0)<0)throw std::runtime_error("SHA-256 update failed");
    }
    void finish(unsigned char* p){
        if(use_soft_){soft_.finish(p);return;}
        if(BCryptFinishHash(hash_,p,32,0)<0)throw std::runtime_error("SHA-256 finalization failed");
    }
 private:
    static BCRYPT_ALG_HANDLE algorithm(){
        struct Provider {
            BCRYPT_ALG_HANDLE value=nullptr;
            Provider(){if(BCryptOpenAlgorithmProvider(&value,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)value=nullptr;}
            ~Provider(){if(value)BCryptCloseAlgorithmProvider(value,0);}
        };
        static Provider provider;
        return provider.value;
    }
    BCRYPT_HASH_HANDLE hash_=nullptr;
    bool use_soft_=false;
    SoftSha256 soft_{};
#else
    Digest(){ctx_=EVP_MD_CTX_new();if(!ctx_ || EVP_DigestInit_ex(ctx_,EVP_sha256(),nullptr)!=1)throw std::runtime_error("SHA-256 initialization failed");}
    ~Digest(){EVP_MD_CTX_free(ctx_);}
    void update(const void* p,size_t n){if(EVP_DigestUpdate(ctx_,p,n)!=1)throw std::runtime_error("SHA-256 update failed");}
    void finish(unsigned char* p){unsigned int n=0;if(EVP_DigestFinal_ex(ctx_,p,&n)!=1 || n!=32)throw std::runtime_error("SHA-256 finalization failed");}
private:EVP_MD_CTX* ctx_=nullptr;
#endif
};
std::string finish(Digest& d){std::array<unsigned char,32> raw{};d.finish(raw.data());static constexpr char hex[]="0123456789abcdef";std::string out;out.reserve(64);for(auto b:raw){out+=hex[b>>4];out+=hex[b&15];}return out;}
uint64_t read64le(const unsigned char* p){
    return static_cast<uint64_t>(p[0])|static_cast<uint64_t>(p[1])<<8|
        static_cast<uint64_t>(p[2])<<16|static_cast<uint64_t>(p[3])<<24|
        static_cast<uint64_t>(p[4])<<32|static_cast<uint64_t>(p[5])<<40|
        static_cast<uint64_t>(p[6])<<48|static_cast<uint64_t>(p[7])<<56;
}
uint32_t read32le(const unsigned char* p){
    return static_cast<uint32_t>(p[0])|static_cast<uint32_t>(p[1])<<8|
        static_cast<uint32_t>(p[2])<<16|static_cast<uint32_t>(p[3])<<24;
}
uint64_t rotl64(uint64_t value,unsigned count){return (value<<count)|(value>>(64-count));}
uint64_t xx_round(uint64_t accumulator,uint64_t input){
    constexpr uint64_t p1=11400714785074694791ULL,p2=14029467366897019727ULL;
    accumulator+=input*p2;accumulator=rotl64(accumulator,31);return accumulator*p1;
}
uint64_t xx_merge(uint64_t accumulator,uint64_t value){
    constexpr uint64_t p1=11400714785074694791ULL,p4=9650029242287828579ULL;
    accumulator^=xx_round(0,value);return accumulator*p1+p4;
}
uint64_t xxhash64(std::string_view data){
    constexpr uint64_t p1=11400714785074694791ULL,p2=14029467366897019727ULL;
    constexpr uint64_t p3=1609587929392839161ULL,p4=9650029242287828579ULL;
    constexpr uint64_t p5=2870177450012600261ULL;
    const auto* p=reinterpret_cast<const unsigned char*>(data.data());
    const auto* end=p+data.size();uint64_t hash;
    if(data.size()>=32){
        uint64_t v1=p1+p2,v2=p2,v3=0,v4=0-p1;
        const auto* limit=end-32;
        do{
            v1=xx_round(v1,read64le(p));p+=8;
            v2=xx_round(v2,read64le(p));p+=8;
            v3=xx_round(v3,read64le(p));p+=8;
            v4=xx_round(v4,read64le(p));p+=8;
        }while(p<=limit);
        hash=rotl64(v1,1)+rotl64(v2,7)+rotl64(v3,12)+rotl64(v4,18);
        hash=xx_merge(hash,v1);hash=xx_merge(hash,v2);hash=xx_merge(hash,v3);hash=xx_merge(hash,v4);
    }else hash=p5;
    hash+=data.size();
    while(end-p>=8){hash^=xx_round(0,read64le(p));hash=rotl64(hash,27)*p1+p4;p+=8;}
    if(end-p>=4){hash^=static_cast<uint64_t>(read32le(p))*p1;hash=rotl64(hash,23)*p2+p3;p+=4;}
    while(p<end){hash^=static_cast<uint64_t>(*p++)*p5;hash=rotl64(hash,11)*p1;}
    hash^=hash>>33;hash*=p2;hash^=hash>>29;hash*=p3;hash^=hash>>32;
    return hash;
}
class Statement {
public:
    Statement(sqlite3* db,const char* sql){if(sqlite3_prepare_v2(db,sql,-1,&s,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint statement failed");}
    ~Statement(){sqlite3_finalize(s);}
    void text(int n,const std::string& v){if(sqlite3_bind_text(s,n,v.c_str(),static_cast<int>(v.size()),SQLITE_STATIC)!=SQLITE_OK)throw std::runtime_error("Checkpoint bind failed");}
    sqlite3_stmt* s=nullptr;
};
struct StmtReset {
    sqlite3_stmt* s;
    ~StmtReset(){if(s){sqlite3_reset(s);sqlite3_clear_bindings(s);}}
};
sqlite3_stmt* prepare_cached(sqlite3* db,const char* sql){
    sqlite3_stmt* s=nullptr;
    if(sqlite3_prepare_v2(db,sql,-1,&s,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint statement failed");
    return s;
}
void bind_text_static(sqlite3_stmt* s,int n,const std::string& v){
    if(sqlite3_bind_text(s,n,v.c_str(),static_cast<int>(v.size()),SQLITE_STATIC)!=SQLITE_OK)
        throw std::runtime_error("Checkpoint bind failed");
}
}
struct Sha256State::Impl {Digest digest;};
Sha256State::Sha256State():impl_(std::make_unique<Impl>()){}
Sha256State::~Sha256State()=default;
void Sha256State::update(const void* data,size_t size){impl_->digest.update(data,size);}
std::string Sha256State::finish(){return td::finish(impl_->digest);}
std::string utf8(const fs::path& path){auto s=path.u8string();return std::string(reinterpret_cast<const char*>(s.data()),s.size());}
fs::path native_path(const fs::path& path){
#ifdef _WIN32
    auto value=path.native();
    if(value.starts_with(L"\\\\?\\"))return fs::path(value);
    auto required=GetFullPathNameW(value.c_str(),0,nullptr,nullptr);
    if(!required)throw std::runtime_error("Cannot resolve target path");
    std::wstring absolute(required,L'\0');auto length=GetFullPathNameW(value.c_str(),required,absolute.data(),nullptr);
    if(!length || length>=required)throw std::runtime_error("Cannot resolve target path");
    absolute.resize(length);value=std::move(absolute);
    if(value.starts_with(L"\\\\"))return fs::path(L"\\\\?\\UNC\\"+value.substr(2));
    return fs::path(L"\\\\?\\"+value);
#else
    return path;
#endif
}
fs::path canonical_target(const fs::path& path){
#ifdef _WIN32
    auto candidate=native_path(path);std::vector<fs::path> missing;
    auto rebuild=[&](fs::path base){
        for(auto it=missing.rbegin();it!=missing.rend();++it)base/=*it;
        return base;
    };
    while(true){
        auto file=CreateFileW(candidate.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        if(file!=INVALID_HANDLE_VALUE){
            auto required=GetFinalPathNameByHandleW(file,nullptr,0,FILE_NAME_NORMALIZED);
            if(!required){CloseHandle(file);return rebuild(candidate);}
            std::wstring name(required,L'\0');auto length=GetFinalPathNameByHandleW(file,name.data(),required,FILE_NAME_NORMALIZED);CloseHandle(file);
            if(!length || length>=required)return rebuild(candidate);
            name.resize(length);return rebuild(fs::path(name));
        }
        auto error=GetLastError();
        if(error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND){
            // Exotic filesystems (RAMDisk/VirtualBox/network mounts/restricted ACLs) may reject attribute opens;
            // keep the resolved absolute path instead of failing task submission.
            return rebuild(candidate);
        }
        auto parent=candidate.parent_path();
        if(parent==candidate || parent.empty())return rebuild(candidate);
        missing.push_back(candidate.filename());candidate=std::move(parent);
    }
#else
    return fs::weakly_canonical(fs::absolute(path));
#endif
}
std::string logical_path(const fs::path& path){
    auto value=utf8(path);
#ifdef _WIN32
    if(value.starts_with("\\\\?\\UNC\\"))return "\\\\"+value.substr(8);
    if(value.starts_with("\\\\?\\"))return value.substr(4);
#endif
    return value;
}
uint64_t target_size(const fs::path& path){
#ifdef _WIN32
    auto native=native_path(path);
    auto file=CreateFileW(native.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)throw std::runtime_error("Cannot query target size");
    LARGE_INTEGER size{};auto success=GetFileSizeEx(file,&size);CloseHandle(file);
    if(!success || size.QuadPart<0)throw std::runtime_error("Cannot query target size");
    return static_cast<uint64_t>(size.QuadPart);
#else
    return fs::file_size(path);
#endif
}
uint64_t available_disk_space(const fs::path& path){
    std::error_code ec;
    auto probe=path;
    while(!probe.empty() && !fs::exists(probe,ec)){
        auto parent=probe.parent_path();
        if(parent==probe)break;
        probe=std::move(parent);
    }
    if(probe.empty())probe=fs::current_path(ec);
    auto info=fs::space(probe,ec);
    if(ec || info.available==static_cast<uintmax_t>(-1))return UINT64_MAX;
    return static_cast<uint64_t>(info.available);
}
std::string sha256(std::string_view value){Digest d;d.update(value.data(),value.size());return finish(d);}
uint64_t block_digest_u64(std::string_view value) noexcept {return xxhash64(value);}
void format_hex64(uint64_t raw,char out[16]) noexcept {
    static constexpr char hex[]="0123456789abcdef";
    for(int i=0;i<16;++i)out[i]=hex[(raw>>(60-4*i))&15];
}
std::string block_digest(std::string_view value){
    char out[16];
    format_hex64(xxhash64(value),out);
    return std::string(out,16);
}
std::string sha256_file(const fs::path& path,const std::function<bool()>& cancelled){
#ifdef _WIN32
    // FILE reads default to a small CRT buffer. Hash verification is on the
    // critical path for completed multi-range transfers, so use the native
    // sequential reader with a large buffer instead of rereading via fread.
    HANDLE file=CreateFileW(native_path(path).c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if(file==INVALID_HANDLE_VALUE)throw std::runtime_error("Cannot open file for verification");
    try{
        Digest d;std::vector<unsigned char> buffer(512*1024);
        DWORD count=0;
        for(;;){
            if(!ReadFile(file,buffer.data(),static_cast<DWORD>(buffer.size()),&count,nullptr)){
                if(GetLastError()==ERROR_HANDLE_EOF)break;
                throw std::runtime_error("File verification read failed");
            }
            if(!count)break;
            if(cancelled && cancelled())throw std::runtime_error("Verification cancelled");
            d.update(buffer.data(),count);
        }
        auto result=finish(d);
        CloseHandle(file);
        return result;
    }catch(...){CloseHandle(file);throw;}
#else
    FILE* file=open_target(path,true);if(!file)throw std::runtime_error("Cannot open file for verification");
#if defined(POSIX_FADV_SEQUENTIAL)
    (void)posix_fadvise(fileno(file),0,0,POSIX_FADV_SEQUENTIAL);
#endif
    try{Digest d;std::vector<unsigned char> buf(512*1024);size_t n;while((n=std::fread(buf.data(),1,buf.size(),file))>0){if(cancelled && cancelled())throw std::runtime_error("Verification cancelled");d.update(buf.data(),n);}if(std::ferror(file))throw std::runtime_error("File verification read failed");auto result=finish(d);std::fclose(file);return result;}catch(...){std::fclose(file);throw;}
#endif
}
FileLock::FileLock(const fs::path& path){
#ifdef _WIN32
    HANDLE h=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("Target already owned or lock unavailable");handle_=reinterpret_cast<intptr_t>(h);
#else
    int fd=::open(path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC,0600);if(fd<0)throw std::runtime_error("Cannot open target lock");
    if(flock(fd,LOCK_EX|LOCK_NB)!=0){::close(fd);throw std::runtime_error("Target already owned");}handle_=fd;
#endif
}
FileLock::~FileLock(){if(handle_==-1)return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    flock(static_cast<int>(handle_),LOCK_UN);::close(static_cast<int>(handle_));
#endif
}
Journal::Journal(const fs::path& path):dir_(path.parent_path()){
    if(sqlite3_open_v2(utf8(path).c_str(),&db_,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_FULLMUTEX,nullptr)!=SQLITE_OK){if(db_)sqlite3_close(db_);db_=nullptr;throw std::runtime_error("Cannot open checkpoint database");}
    sqlite3_busy_timeout(db_,3000);
    try{Statement v(db_,"PRAGMA user_version");if(sqlite3_step(v.s)!=SQLITE_ROW || sqlite3_column_int(v.s,0)>1)throw std::runtime_error("Unsupported checkpoint version");}catch(...){sqlite3_close(db_);db_=nullptr;throw;}
    const char* setup="PRAGMA journal_mode=WAL;PRAGMA synchronous=NORMAL;PRAGMA temp_store=MEMORY;PRAGMA cache_size=-4096;PRAGMA mmap_size=0;PRAGMA journal_size_limit=8388608;PRAGMA wal_autocheckpoint=4000;CREATE TABLE IF NOT EXISTS task_checkpoints(stable_key TEXT PRIMARY KEY,target TEXT NOT NULL,etag TEXT NOT NULL,expected_sha256 TEXT NOT NULL,source_origin TEXT NOT NULL,durable INTEGER NOT NULL CHECK(durable>=0),total INTEGER NOT NULL);CREATE TABLE IF NOT EXISTS block_digests(stable_key TEXT NOT NULL,offset INTEGER NOT NULL,length INTEGER NOT NULL,sha256 TEXT NOT NULL,PRIMARY KEY(stable_key,offset));PRAGMA user_version=1;";
    if(sqlite3_exec(db_,setup,nullptr,nullptr,nullptr)!=SQLITE_OK){sqlite3_close(db_);db_=nullptr;throw std::runtime_error("Checkpoint initialization failed");}
    // Avoid synchronous WAL checkpoint + fsync barrier on sqlite3_close() right
    // behind a large target file's dirty page-cache flush. Any new reader still
    // reads all committed WAL frames seamlessly, and long-lived engines compact
    // via wal_autocheckpoint=4000 and compact_wal().
    int persist_wal = 1;
    (void)sqlite3_file_control(db_, "main", SQLITE_FCNTL_PERSIST_WAL, &persist_wal);
    try{
        load_stmt_=prepare_cached(db_,"SELECT target,etag,expected_sha256,source_origin,durable,total FROM task_checkpoints WHERE stable_key=?");
        upsert_task_stmt_=prepare_cached(db_,"INSERT INTO task_checkpoints(stable_key,target,etag,expected_sha256,source_origin,durable,total) VALUES(?,?,?,?,?,?,?) ON CONFLICT(stable_key) DO UPDATE SET target=excluded.target,etag=excluded.etag,expected_sha256=excluded.expected_sha256,source_origin=excluded.source_origin,durable=excluded.durable,total=excluded.total");
        delete_block_stmt_=prepare_cached(db_,"DELETE FROM block_digests WHERE stable_key=? AND offset=?");
        upsert_block_stmt_=prepare_cached(db_,"INSERT INTO block_digests(stable_key,offset,length,sha256) VALUES(?,?,?,?) ON CONFLICT(stable_key,offset) DO UPDATE SET length=excluded.length,sha256=excluded.sha256");
        erase_blocks_stmt_=prepare_cached(db_,"DELETE FROM block_digests WHERE stable_key=?");
        erase_task_stmt_=prepare_cached(db_,"DELETE FROM task_checkpoints WHERE stable_key=?");
        select_blocks_stmt_=prepare_cached(db_,"SELECT offset,length,sha256 FROM block_digests WHERE stable_key=? ORDER BY offset");
    }catch(...){
        sqlite3_finalize(load_stmt_);sqlite3_finalize(upsert_task_stmt_);
        sqlite3_finalize(delete_block_stmt_);sqlite3_finalize(upsert_block_stmt_);
        sqlite3_finalize(erase_blocks_stmt_);sqlite3_finalize(erase_task_stmt_);
        sqlite3_finalize(select_blocks_stmt_);
        sqlite3_close(db_);db_=nullptr;throw;
    }
}
Journal::~Journal(){
    sqlite3_finalize(load_stmt_);
    sqlite3_finalize(upsert_task_stmt_);
    sqlite3_finalize(delete_block_stmt_);
    sqlite3_finalize(upsert_block_stmt_);
    sqlite3_finalize(erase_blocks_stmt_);
    sqlite3_finalize(erase_task_stmt_);
    sqlite3_finalize(select_blocks_stmt_);
    if(db_){
        if(writes_since_compact_>=128)compact_wal();
        sqlite3_close(db_);
    }
}
void Journal::compact_wal() noexcept{
    if(!db_)return;
    sqlite3_wal_checkpoint_v2(db_,nullptr,SQLITE_CHECKPOINT_TRUNCATE,nullptr,nullptr);
    writes_since_compact_=0;
}
namespace {
constexpr uint32_t kTdjFrameMagic = 0x54444246u; // "FBDT"
void put_u32(std::string& out, uint32_t v) {
    char b[4] = {char(v & 0xffu), char((v >> 8) & 0xffu), char((v >> 16) & 0xffu), char((v >> 24) & 0xffu)};
    out.append(b, 4);
}
void put_u64(std::string& out, uint64_t v) {
    char b[8];
    for (int i = 0; i < 8; ++i) b[i] = char((v >> (8 * i)) & 0xffu);
    out.append(b, 8);
}
void put_str(std::string& out, const std::string& s) {
    put_u32(out, static_cast<uint32_t>(s.size()));
    out.append(s.data(), s.size());
}
bool get_u32(const unsigned char*& p, const unsigned char* end, uint32_t& v) {
    if (static_cast<size_t>(end - p) < 4) return false;
    v = read32le(p); p += 4; return true;
}
bool get_u64(const unsigned char*& p, const unsigned char* end, uint64_t& v) {
    if (static_cast<size_t>(end - p) < 8) return false;
    v = read64le(p); p += 8; return true;
}
bool get_str(const unsigned char*& p, const unsigned char* end, std::string& s) {
    uint32_t len = 0;
    if (!get_u32(p, end, len) || len > 1024u * 1024u || static_cast<size_t>(end - p) < len) return false;
    s.assign(reinterpret_cast<const char*>(p), len);
    p += len;
    return true;
}
bool parse_sidecar_file(const fs::path& path, const std::string& expected_key,
                        std::optional<Saved>& latest_saved, std::vector<BlockDigest>& out_blocks) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;
    FILE* f = open_target(path, true);
    if (!f) return false;
    std::string raw;
    try {
        std::array<char, 65536> buf{};
        size_t n = 0;
        while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) raw.append(buf.data(), n);
    } catch (...) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    const auto* p = reinterpret_cast<const unsigned char*>(raw.data());
    const auto* end = p + raw.size();
    bool any_valid = false;
    while (static_cast<size_t>(end - p) >= 12) {
        const auto* frame_start = p;
        uint32_t magic = 0, payload_len = 0;
        if (!get_u32(p, end, magic) || !get_u32(p, end, payload_len)) break;
        if (magic != kTdjFrameMagic) break;
        if (static_cast<size_t>(end - p) < static_cast<size_t>(payload_len) + 8) break; // torn tail -> stop cleanly
        const auto* payload_end = p + payload_len;
        const uint64_t stored_hash = read64le(payload_end);
        const uint64_t actual_hash = xxhash64(std::string_view(
            reinterpret_cast<const char*>(frame_start), static_cast<size_t>(payload_end - frame_start)));
        if (stored_hash != actual_hash) break; // corrupted or torn frame -> discard tail
        const auto* cur = p;
        std::string key;
        Saved rec{};
        uint64_t total_u64 = 0;
        uint32_t count = 0;
        if (!get_str(cur, payload_end, key) || key != expected_key ||
            !get_str(cur, payload_end, rec.target) ||
            !get_str(cur, payload_end, rec.etag) ||
            !get_str(cur, payload_end, rec.expected) ||
            !get_str(cur, payload_end, rec.source_origin) ||
            !get_u64(cur, payload_end, rec.durable) ||
            !get_u64(cur, payload_end, total_u64) ||
            !get_u32(cur, payload_end, count)) {
            break;
        }
        rec.total = static_cast<int64_t>(total_u64);
        if (static_cast<size_t>(payload_end - cur) != static_cast<size_t>(count) * 20u) break;
        out_blocks.reserve(out_blocks.size() + count);
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t off = 0, h = 0;
            uint32_t len = 0;
            if (!get_u64(cur, payload_end, off) || !get_u32(cur, payload_end, len) || !get_u64(cur, payload_end, h)) break;
            out_blocks.push_back(BlockDigest{off, len, h});
        }
        latest_saved = std::move(rec);
        any_valid = true;
        p = payload_end + 8;
    }
    return any_valid;
}
} // namespace
fs::path Journal::sidecar_path(const std::string& key) const {
    return dir_ / (sha256(key).substr(0, 24) + ".tdj");
}
void Journal::remove_sidecar(const std::string& key) noexcept {
    std::error_code ec;
    fs::remove(sidecar_path(key), ec);
}
void Journal::append_fast(const std::string& key,const Saved& r,const std::vector<BlockDigest>& blocks){
    std::string payload;
    payload.reserve(128 + key.size() + r.target.size() + r.etag.size() + r.expected.size() + r.source_origin.size() + blocks.size() * 20);
    put_str(payload, key);
    put_str(payload, r.target);
    put_str(payload, r.etag);
    put_str(payload, r.expected);
    put_str(payload, r.source_origin);
    put_u64(payload, r.durable);
    put_u64(payload, static_cast<uint64_t>(r.total));
    put_u32(payload, static_cast<uint32_t>(blocks.size()));
    for (const auto& b : blocks) {
        put_u64(payload, b.offset);
        put_u32(payload, b.length);
        put_u64(payload, b.xxh64);
    }
    std::string frame;
    frame.reserve(payload.size() + 16);
    put_u32(frame, kTdjFrameMagic);
    put_u32(frame, static_cast<uint32_t>(payload.size()));
    frame.append(payload);
    const uint64_t checksum = xxhash64(frame);
    put_u64(frame, checksum);

    const auto path = native_path(sidecar_path(key));
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open fast checkpoint sidecar");
    DWORD written = 0;
    const BOOL ok = WriteFile(h, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != frame.size()) throw std::runtime_error("Fast checkpoint write failed");
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) throw std::runtime_error("Cannot open fast checkpoint sidecar");
    const char* ptr = frame.data();
    size_t left = frame.size();
    while (left) {
        const ssize_t w = ::write(fd, ptr, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { ::close(fd); throw std::runtime_error("Fast checkpoint write failed"); }
        ptr += w; left -= static_cast<size_t>(w);
    }
    ::close(fd);
#endif
}
void Journal::fold_sidecar_if_present(const std::string& key){
    const auto path = sidecar_path(key);
    std::error_code ec;
    if (!fs::exists(path, ec)) return;
    std::optional<Saved> recovered;
    std::vector<BlockDigest> blocks;
    if (!parse_sidecar_file(path, key, recovered, blocks) || !recovered) {
        fs::remove(path, ec);
        return;
    }
    // Check existing SQLite row so an idempotent replay after a crash between
    // COMMIT and unlink never downgrades durable_bytes.
    uint64_t existing_durable = 0;
    {
        StmtReset guard{load_stmt_};
        bind_text_static(load_stmt_, 1, key);
        if (sqlite3_step(load_stmt_) == SQLITE_ROW) {
            existing_durable = static_cast<uint64_t>(sqlite3_column_int64(load_stmt_, 4));
        }
    }
    if (recovered->durable < existing_durable) {
        fs::remove(path, ec);
        return;
    }
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("Checkpoint recovery transaction failed");
    try {
        {
            StmtReset guard{upsert_task_stmt_};
            bind_text_static(upsert_task_stmt_, 1, key);
            bind_text_static(upsert_task_stmt_, 2, recovered->target);
            bind_text_static(upsert_task_stmt_, 3, recovered->etag);
            bind_text_static(upsert_task_stmt_, 4, recovered->expected);
            bind_text_static(upsert_task_stmt_, 5, recovered->source_origin);
            sqlite3_bind_int64(upsert_task_stmt_, 6, static_cast<sqlite3_int64>(recovered->durable));
            sqlite3_bind_int64(upsert_task_stmt_, 7, recovered->total);
            if (sqlite3_step(upsert_task_stmt_) != SQLITE_DONE) throw std::runtime_error("Checkpoint recovery commit failed");
        }
        if (!blocks.empty()) {
            StmtReset guard{upsert_block_stmt_};
            bind_text_static(upsert_block_stmt_, 1, key);
            char hex[16];
            for (const auto& block : blocks) {
                sqlite3_bind_int64(upsert_block_stmt_, 2, static_cast<sqlite3_int64>(block.offset));
                sqlite3_bind_int(upsert_block_stmt_, 3, static_cast<int>(block.length));
                format_hex64(block.xxh64, hex);
                sqlite3_bind_text(upsert_block_stmt_, 4, hex, 16, SQLITE_STATIC);
                if (sqlite3_step(upsert_block_stmt_) != SQLITE_DONE || sqlite3_reset(upsert_block_stmt_) != SQLITE_OK)
                    throw std::runtime_error("Checkpoint block recovery failed");
            }
        }
        if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error("Checkpoint recovery commit failed");
        ++writes_since_compact_;
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
    fs::remove(path, ec);
}
std::optional<Saved> Journal::load(const std::string& key){
    fold_sidecar_if_present(key);
    StmtReset guard{load_stmt_};
    bind_text_static(load_stmt_,1,key);
    int rc=sqlite3_step(load_stmt_);if(rc==SQLITE_DONE)return std::nullopt;if(rc!=SQLITE_ROW)throw std::runtime_error("Checkpoint read failed");
    auto text=[&](int n){const auto* p=sqlite3_column_text(load_stmt_,n);return p?std::string(reinterpret_cast<const char*>(p),static_cast<size_t>(sqlite3_column_bytes(load_stmt_,n))):std::string{};};
    Saved v;v.target=text(0);v.etag=text(1);v.expected=text(2);v.source_origin=text(3);v.durable=static_cast<uint64_t>(sqlite3_column_int64(load_stmt_,4));v.total=sqlite3_column_int64(load_stmt_,5);return v;
}
void Journal::save(const std::string& key,const Saved& r,const std::vector<BlockDigest>& blocks,const std::vector<uint64_t>& discard){
    std::vector<BlockDigest> sidecar_blocks;
    std::optional<Saved> sidecar_saved;
    const auto sc_path = sidecar_path(key);
    std::error_code ec;
    const bool has_sidecar = discard.empty() && fs::exists(sc_path, ec);
    if (has_sidecar) {
        parse_sidecar_file(sc_path, key, sidecar_saved, sidecar_blocks);
    }
    if(sqlite3_exec(db_,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint transaction failed");
    try{
    {
        StmtReset guard{upsert_task_stmt_};
        bind_text_static(upsert_task_stmt_,1,key);bind_text_static(upsert_task_stmt_,2,r.target);bind_text_static(upsert_task_stmt_,3,r.etag);bind_text_static(upsert_task_stmt_,4,r.expected);bind_text_static(upsert_task_stmt_,5,r.source_origin);
        sqlite3_bind_int64(upsert_task_stmt_,6,static_cast<sqlite3_int64>(r.durable));sqlite3_bind_int64(upsert_task_stmt_,7,r.total);
        if(sqlite3_step(upsert_task_stmt_)!=SQLITE_DONE)throw std::runtime_error("Checkpoint commit failed");
    }
    // Publish holes and the reduced byte count in the same transaction.
    if(!discard.empty()){
        StmtReset guard{delete_block_stmt_};
        bind_text_static(delete_block_stmt_,1,key);
        for(auto offset:discard){
            if(sqlite3_bind_int64(delete_block_stmt_,2,static_cast<sqlite3_int64>(offset))!=SQLITE_OK ||
               sqlite3_step(delete_block_stmt_)!=SQLITE_DONE || sqlite3_changes(db_)!=1 || sqlite3_reset(delete_block_stmt_)!=SQLITE_OK)
                throw std::runtime_error("Cannot invalidate damaged checkpoint block");
        }
    }
    auto insert_blocks = [&](const std::vector<BlockDigest>& list) {
        if (list.empty()) return;
        StmtReset guard{upsert_block_stmt_};
        bind_text_static(upsert_block_stmt_,1,key);
        char hex[16];
        for(const auto& block:list){
            if(sqlite3_bind_int64(upsert_block_stmt_,2,static_cast<sqlite3_int64>(block.offset))!=SQLITE_OK ||
               sqlite3_bind_int(upsert_block_stmt_,3,static_cast<int>(block.length))!=SQLITE_OK)
                throw std::runtime_error("Checkpoint block bind failed");
            format_hex64(block.xxh64,hex);
            if(sqlite3_bind_text(upsert_block_stmt_,4,hex,16,SQLITE_STATIC)!=SQLITE_OK)
                throw std::runtime_error("Checkpoint bind failed");
            if(sqlite3_step(upsert_block_stmt_)!=SQLITE_DONE || sqlite3_reset(upsert_block_stmt_)!=SQLITE_OK)
                throw std::runtime_error("Checkpoint block commit failed");
        }
    };
    insert_blocks(sidecar_blocks);
    insert_blocks(blocks);
    if(sqlite3_exec(db_,"COMMIT",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint commit failed");
    ++writes_since_compact_;
    }catch(...){sqlite3_exec(db_,"ROLLBACK",nullptr,nullptr,nullptr);throw;}
    if (has_sidecar) fs::remove(sc_path, ec);
}
void Journal::reset_task(const std::string& key,const std::string& target,const std::string& expected,int64_t total){
    remove_sidecar(key);
    if(sqlite3_exec(db_,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint reset transaction failed");
    try{
        {StmtReset guard{erase_blocks_stmt_};bind_text_static(erase_blocks_stmt_,1,key);if(sqlite3_step(erase_blocks_stmt_)!=SQLITE_DONE)throw std::runtime_error("Checkpoint block reset failed");}
        {
            StmtReset guard{upsert_task_stmt_};
            const std::string empty;
            bind_text_static(upsert_task_stmt_,1,key);bind_text_static(upsert_task_stmt_,2,target);
            bind_text_static(upsert_task_stmt_,3,empty);bind_text_static(upsert_task_stmt_,4,expected);
            bind_text_static(upsert_task_stmt_,5,empty);
            sqlite3_bind_int64(upsert_task_stmt_,6,0);sqlite3_bind_int64(upsert_task_stmt_,7,total);
            if(sqlite3_step(upsert_task_stmt_)!=SQLITE_DONE)throw std::runtime_error("Checkpoint reset commit failed");
        }
        if(sqlite3_exec(db_,"COMMIT",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint reset commit failed");
        ++writes_since_compact_;
    }catch(...){sqlite3_exec(db_,"ROLLBACK",nullptr,nullptr,nullptr);throw;}
}
void Journal::erase(const std::string& key){
    remove_sidecar(key);
    if(sqlite3_exec(db_,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint cleanup transaction failed");
    try{
        {StmtReset guard{erase_blocks_stmt_};bind_text_static(erase_blocks_stmt_,1,key);if(sqlite3_step(erase_blocks_stmt_)!=SQLITE_DONE)throw std::runtime_error("Checkpoint block cleanup failed");}
        {StmtReset guard{erase_task_stmt_};bind_text_static(erase_task_stmt_,1,key);if(sqlite3_step(erase_task_stmt_)!=SQLITE_DONE)throw std::runtime_error("Checkpoint cleanup failed");}
        if(sqlite3_exec(db_,"COMMIT",nullptr,nullptr,nullptr)!=SQLITE_OK)throw std::runtime_error("Checkpoint cleanup commit failed");
        if(++writes_since_compact_>=128)compact_wal();
    }catch(...){sqlite3_exec(db_,"ROLLBACK",nullptr,nullptr,nullptr);throw;}
}
std::optional<Coverage> Journal::verified_coverage(const std::string& key,const fs::path& path,
    uint64_t durable,int64_t total,const std::function<bool()>& cancelled,std::vector<uint64_t>* damaged){
    StmtReset guard{select_blocks_stmt_};
    bind_text_static(select_blocks_stmt_,1,key);
    int rc=sqlite3_step(select_blocks_stmt_);
    if(rc!=SQLITE_ROW && rc!=SQLITE_DONE)throw std::runtime_error("Checkpoint block read failed");
    if(durable==0){
        if(rc==SQLITE_DONE)return Coverage{};
        return std::nullopt;
    }
    if(rc==SQLITE_DONE)return std::nullopt;

    std::unique_ptr<FILE,decltype(&std::fclose)> file(open_target(path,true),std::fclose);
    if(!file)return std::nullopt;
    std::vector<char> buffer(max_block_bytes);
    const auto limit=static_cast<uint64_t>(total>=0?total:INT64_MAX);
    Coverage coverage;
    uint64_t begin=0,end=0,sum=0;
    do{
        if(cancelled())throw std::runtime_error("Checkpoint verification cancelled");
        if(sqlite3_column_type(select_blocks_stmt_,0)!=SQLITE_INTEGER || sqlite3_column_type(select_blocks_stmt_,1)!=SQLITE_INTEGER)return std::nullopt;
        const auto offset=static_cast<uint64_t>(sqlite3_column_int64(select_blocks_stmt_,0));
        const auto length=static_cast<uint64_t>(sqlite3_column_int64(select_blocks_stmt_,1));
        if(length==0 || length>max_block_bytes || length>durable-sum ||
           offset<end || offset>limit || length>limit-offset)return std::nullopt;
        const auto* digest=sqlite3_column_text(select_blocks_stmt_,2);
        if(!digest)return std::nullopt;
        std::string_view expected(reinterpret_cast<const char*>(digest),sqlite3_column_bytes(select_blocks_stmt_,2));
        if(offset!=end){
            coverage.add(begin,end);
            seek_target(file.get(),offset);
            begin=offset;
        }
        if(std::fread(buffer.data(),1,length,file.get())!=length)return std::nullopt;
        std::string_view value(buffer.data(),length);
        bool matches=false;
        if(expected.size()==16){
            char actual[16];
            format_hex64(xxhash64(value),actual);
            matches=std::memcmp(actual,expected.data(),16)==0;
        }else if(expected.size()==64){
            matches=sha256(value)==expected;
        }
        if(!matches){
            if(!damaged || (expected.size()!=16 && expected.size()!=64))return std::nullopt;
            coverage.add(begin,offset);
            damaged->push_back(offset);
            begin=offset+length;
        }
        end=offset+length;
        sum+=length;
    }while((rc=sqlite3_step(select_blocks_stmt_))==SQLITE_ROW);
    if(rc!=SQLITE_DONE)throw std::runtime_error("Checkpoint block read failed");
    if(sum!=durable)return std::nullopt;
    coverage.add(begin,end);
    return coverage;
}
FILE* open_target(const fs::path& path,bool existing){
#ifdef _WIN32
    return _wfopen(path.c_str(),existing?L"r+b":L"w+b");
#else
    return std::fopen(path.c_str(),existing?"r+b":"w+b");
#endif
}
void seek_target(FILE* file,uint64_t offset){
#ifdef _WIN32
    if(_fseeki64(file,static_cast<__int64>(offset),SEEK_SET)!=0)throw std::runtime_error("Target seek failed");
#elif defined(__ANDROID__)
    if(fseeko64(file,static_cast<off64_t>(offset),SEEK_SET)!=0)throw std::runtime_error("Target seek failed");
#else
    if(fseeko(file,static_cast<off_t>(offset),SEEK_SET)!=0)throw std::runtime_error("Target seek failed");
#endif
}
intptr_t native_file_handle(FILE* file) noexcept {
    if(!file)return -1;
#ifdef _WIN32
    return _get_osfhandle(_fileno(file));
#else
    return static_cast<intptr_t>(fileno(file));
#endif
}
void write_target_handle_at(intptr_t handle,uint64_t offset,const char* data,size_t length){
#ifdef _WIN32
    auto h=reinterpret_cast<HANDLE>(handle);
    while(length){
        const DWORD chunk=static_cast<DWORD>(std::min<size_t>(length,0x7fffffffULL));
        OVERLAPPED position{};
        position.Offset=static_cast<DWORD>(offset);
        position.OffsetHigh=static_cast<DWORD>(offset>>32);
        DWORD written=0;
        if(!WriteFile(h,data,chunk,&written,&position) || written!=chunk)
            throw std::runtime_error("Destination write failed");
        data+=written;offset+=written;length-=written;
    }
#else
    const int fd=static_cast<int>(handle);
    while(length){
#ifdef __ANDROID__
        const auto written=pwrite64(fd,data,length,static_cast<off64_t>(offset));
#else
        const auto written=pwrite(fd,data,length,static_cast<off_t>(offset));
#endif
        if(written<0 && errno==EINTR)continue;
        if(written<=0)throw std::runtime_error("Destination write failed");
        data+=written;offset+=static_cast<uint64_t>(written);length-=static_cast<size_t>(written);
    }
#endif
}
void write_target_at(FILE* file,uint64_t offset,const char* data,size_t length){
    write_target_handle_at(native_file_handle(file),offset,data,length);
}
void read_target_at(FILE* file,uint64_t offset,char* data,size_t length){
    const auto handle=native_file_handle(file);
#ifdef _WIN32
    auto h=reinterpret_cast<HANDLE>(handle);
    while(length){
        const DWORD chunk=static_cast<DWORD>(std::min<size_t>(length,0x7fffffffULL));
        OVERLAPPED position{};
        position.Offset=static_cast<DWORD>(offset);
        position.OffsetHigh=static_cast<DWORD>(offset>>32);
        DWORD read_bytes=0;
        if(!ReadFile(h,data,chunk,&read_bytes,&position) || read_bytes!=chunk)
            throw std::runtime_error("Destination read failed");
        data+=read_bytes;offset+=read_bytes;length-=read_bytes;
    }
#else
    const int fd=static_cast<int>(handle);
    while(length){
#ifdef __ANDROID__
        const auto read_bytes=pread64(fd,data,length,static_cast<off64_t>(offset));
#else
        const auto read_bytes=pread(fd,data,length,static_cast<off_t>(offset));
#endif
        if(read_bytes<0 && errno==EINTR)continue;
        if(read_bytes<=0)throw std::runtime_error("Destination read failed");
        data+=read_bytes;offset+=static_cast<uint64_t>(read_bytes);length-=static_cast<size_t>(read_bytes);
    }
#endif
}
void preallocate_target(FILE* file,uint64_t size) noexcept {
    if(!file || size<1024ULL*1024)return;
#ifdef _WIN32
    auto handle=reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file)));
    if(handle==INVALID_HANDLE_VALUE)return;
    LARGE_INTEGER current{};
    if(!GetFileSizeEx(handle,&current) || static_cast<uint64_t>(std::max<LONGLONG>(0,current.QuadPart))>=size)return;
    FILE_ALLOCATION_INFO info{};
    info.AllocationSize.QuadPart=static_cast<LONGLONG>(size);
    (void)SetFileInformationByHandle(handle,FileAllocationInfo,&info,sizeof(info));
#elif defined(__linux__) && defined(FALLOC_FL_KEEP_SIZE)
    (void)fallocate(fileno(file),FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(size));
#else
    (void)size;
#endif
}
void sync_target(FILE* file){if(std::fflush(file)!=0)throw std::runtime_error("Target flush failed");
#ifdef _WIN32
    if(_commit(_fileno(file))!=0)throw std::runtime_error("Target synchronization failed");
#else
    if(fsync(fileno(file))!=0)throw std::runtime_error("Target synchronization failed");
#endif
}
}
