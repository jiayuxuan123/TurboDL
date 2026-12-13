// Direct source ED2K client. No peer discovery, uploads or persistent peer ID.
#include "ed2k_hash.hpp"
#include <curl/curl.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <thread>

namespace {
using namespace td::ed2k;
using Bytes=std::vector<uint8_t>;
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;
struct PeerError:std::runtime_error{using std::runtime_error::runtime_error;};
void put(Bytes& b,uint64_t v,unsigned n){
    for(unsigned i=0;i<n;i++)b.push_back(static_cast<uint8_t>(v>>(8*i)));
}
uint64_t read_number(const Bytes& b,size_t pos,unsigned n){
    if(pos+n>b.size())throw PeerError("Truncated peer message");
    uint64_t v=0;
    for(unsigned i=0;i<n;i++)v|=uint64_t(b[pos+i])<<(8*i);
    return v;
}
std::string address(const Ed2kSource& peer,bool local){
    const auto& ip=peer.address;
    std::string host;
    if(peer.ipv6){
        const bool loop=std::all_of(ip.begin(),ip.end()-1,[](auto v){return v==0;}) && ip[15]==1;
        if((ip[0]&0xe0)!=0x20 && !(loop && local))throw PeerError("Non-public peer");
        if(ip[0]==0x20 && ip[1]==1 && ip[2]==13 && ip[3]==184)throw PeerError("Reserved peer");
        host="[";
        for(size_t i=0;i<16;i+=2){
            if(i)host+=":";
            for(size_t j=i;j<i+2;j++){
                host+="0123456789abcdef"[ip[j]>>4];host+="0123456789abcdef"[ip[j]&15];
            }
        }
        host+="]";
    }else{
        if((!local && ip[0]==127) || ip[0]==0 || ip[0]==10 || ip[0]>=224 ||
           (ip[0]==169 && ip[1]==254) || (ip[0]==172 && (ip[1]>>4)==1) ||
           (ip[0]==192 && (ip[1]==168 || ip[1]==0)) || (ip[0]==100 && (ip[1]>>6)==1) ||
           (ip[0]==198 && (ip[1]==18 || ip[1]==19 || ip[1]==51)) ||
           (ip[0]==203 && ip[1]==0 && ip[2]==113))throw PeerError("Non-public peer");
        for(unsigned i=0;i<4;i++){if(i)host+=".";host+=std::to_string(ip[i]);}
    }
    return "http://"+host+":"+std::to_string(peer.port);
}

class Peer {
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> socket{curl_easy_init(),curl_easy_cleanup};
    Bytes hash,availability;
    void transfer(std::span<uint8_t> bytes,bool send,Clock::time_point until){
        while(!bytes.empty()){
            if(Clock::now()>until)throw PeerError("Peer timed out");
            size_t count=0;
            auto rc=send?curl_easy_send(socket.get(),bytes.data(),bytes.size(),&count)
                        :curl_easy_recv(socket.get(),bytes.data(),bytes.size(),&count);
            if(rc==CURLE_AGAIN){std::this_thread::sleep_for(std::chrono::milliseconds(2));continue;}
            if(rc!=CURLE_OK || !count)throw PeerError("Peer disconnected");
            bytes=bytes.subspan(count);
        }
    }
    void send(uint8_t op,const Bytes& body,uint8_t proto=0xe3){
        Bytes msg{proto};
        put(msg,body.size()+1,4);msg.push_back(op);
        msg.insert(msg.end(),body.begin(),body.end());
        transfer(msg,true,Clock::now()+std::chrono::seconds(15));
    }
    Bytes receive(uint8_t op,Clock::time_point until){
        for(int skip=0;skip<64;skip++){
            Bytes header(5);transfer(header,false,until);
            const auto len=read_number(header,1,4);
            if((header[0]!=0xe3 && header[0]!=0xc5) || len<1 || len>kBlockSize+1024)
                throw PeerError("Invalid peer frame");
            Bytes payload(static_cast<size_t>(len));transfer(payload,false,until);
            if(payload[0]==0x48 || payload[0]==0x57)throw PeerError("Source cannot serve this file");
            if(payload[0]!=op)continue;
            if(header[0]!=(op==0xa2?0xc5:0xe3))throw PeerError("Incorrect frame protocol");
            return payload;
        }
        throw PeerError("Peer sent unrelated messages");
    }
    void check_hash(const Bytes& b){
        if(b.size()<17 || !std::equal(hash.begin(),hash.end(),b.begin()+1))
            throw PeerError("Peer returned a different file");
    }
public:
    Peer(const Ed2kSource& source,const Ed2kFileLink& link,bool local):hash(link.file_hash.begin(),link.file_hash.end()){
        auto url=address(source,local);
        if(!socket || curl_easy_setopt(socket.get(),CURLOPT_URL,url.c_str()) ||
           curl_easy_setopt(socket.get(),CURLOPT_PROXY,"") ||
           curl_easy_setopt(socket.get(),CURLOPT_CONNECT_ONLY,1L) ||
           curl_easy_setopt(socket.get(),CURLOPT_CONNECTTIMEOUT_MS,10000L) ||
           curl_easy_perform(socket.get())!=CURLE_OK)throw PeerError("Cannot connect to direct source");
        Bytes hello{16};
        std::random_device random;
        for(int i=0;i<16;i++)hello.push_back(static_cast<uint8_t>(random()));
        put(hello,0,4);put(hello,4662,2);put(hello,2,4);
        const std::string nickname="TurboDL";
        hello.insert(hello.end(),{2,1,0,1});
        put(hello,nickname.size(),2);hello.insert(hello.end(),nickname.begin(),nickname.end());
        hello.insert(hello.end(),{3,1,0,0x11});put(hello,60,4);put(hello,0,6);
        send(0x01,hello);
        auto until=Clock::now()+std::chrono::seconds(20);
        if(receive(0x4c,until).size()<33)throw PeerError("Invalid peer greeting");
        send(0x58,hash);check_hash(receive(0x59,until));
        send(0x4f,hash);
        auto status=receive(0x50,until);check_hash(status);
        const auto parts=read_number(status,17,2);
        if(parts && (parts!=part_count(link.size) || status.size()<19+(parts+7)/8))
            throw PeerError("Invalid part availability");
        if(parts)availability.assign(status.begin()+19,status.end());
        send(0x54,hash);
        receive(0x55,Clock::now()+std::chrono::seconds(60));
    }
    bool has_part(size_t index)const{
        return availability.empty() || (availability[index/8] & (1u<<(index%8)));
    }
    Bytes block(uint64_t begin,uint64_t end){
        const bool large=end>UINT32_MAX;
        const unsigned width=large?8:4;
        Bytes request=hash;
        put(request,begin,width);put(request,0,width);put(request,0,width);
        put(request,end,width);put(request,0,width);put(request,0,width);
        send(large?0xa3:0x47,request,large?0xc5:0xe3);
        Bytes data;
        auto until=Clock::now()+std::chrono::seconds(45);
        while(data.size()<end-begin){
            auto reply=receive(large?0xa2:0x46,until);check_hash(reply);
            auto start=read_number(reply,17,width),stop=read_number(reply,17+width,width);
            if(start!=begin+data.size() || stop<=start || stop>end || stop-start!=reply.size()-17-2*width)
                throw PeerError("Peer returned an invalid range");
            data.insert(data.end(),reply.begin()+17+2*width,reply.end());
        }
        return data;
    }
};

void download(const Ed2kFileLink& link,const fs::path& output,bool local){
    if(link.sources.empty())throw PeerError("Direct mode needs an ED2K sources list");
    if(fs::exists(output))throw std::runtime_error("Destination exists");
    auto temp=output;
    temp+=".tdl-"+std::to_string(std::random_device{}());
    if(!fs::create_directory(temp))throw std::runtime_error("Cannot create staging directory");
    const auto path=temp/"partial";
    struct Cleanup {
        const fs::path& file;const fs::path& dir;
        ~Cleanup(){std::error_code ec;fs::remove(file,ec);fs::remove(dir,ec);}
    } cleanup{path,temp};
    std::ofstream file(path,std::ios::binary);
    if(!file)throw std::runtime_error("Cannot open staging file");
    std::string last="No usable source";
    const auto parts=part_count(link.size);
    std::vector<bool> verified(parts,false);
    size_t missing=parts;
    for(const auto& source:link.sources){
        try{
            Peer peer(source,link,local);
            // Only a validated part list permits mixing peers before the
            // final full-file check. A bare hash requires a complete source.
            if(link.part_hashes.empty()){
                std::fill(verified.begin(),verified.end(),false);
                missing=parts;
                for(size_t i=0;i<parts;i++)if(!peer.has_part(i))throw PeerError("Incomplete source and no part hashes");
            }
            for(size_t i=0;i<parts;i++){
                if(verified[i] || !peer.has_part(i))continue;
                Md4 part;
                auto pos=part_offset(link.size,i);
                const auto limit=pos+part_length(link.size,i);
                file.seekp(static_cast<std::streamoff>(pos));
                while(pos<limit){
                    auto data=peer.block(pos,std::min(pos+kBlockSize,limit));
                    part.update(data);
                    file.write(reinterpret_cast<const char*>(data.data()),static_cast<std::streamsize>(data.size()));
                    if(!file)throw std::runtime_error("Cannot write payload");
                    pos+=data.size();
                }
                if(!link.part_hashes.empty() && part.finish()!=link.part_hashes[i])
                    throw PeerError("Peer supplied a corrupt part");
                verified[i]=true;
                --missing;
            }
            if(missing){last="No peer has the remaining parts";continue;}
            file.flush();
            if(!file || fs::file_size(path)!=link.size)throw std::runtime_error("Staging file incomplete");
            {
                std::ifstream check(path,std::ios::binary);
                Ed2kFileHasher hash;
                std::vector<AichHash> leaves;
                Bytes buf(kBlockSize);
                while(hash.size()<link.size){
                    auto count=std::min({kBlockSize,kPartSize-hash.size()%kPartSize,link.size-hash.size()});
                    if(!check.read(reinterpret_cast<char*>(buf.data()),static_cast<std::streamsize>(count)))
                        throw std::runtime_error("Cannot verify staged payload");
                    std::span<const uint8_t> bytes(buf.data(),static_cast<size_t>(count));
                    hash.update(bytes);
                    if(link.aich_hash)leaves.push_back(sha1_digest(bytes));
                }
                if(hash.file_hash()!=link.file_hash ||
                   (link.aich_hash && aich_root_from_leaves(link.size,leaves)!=*link.aich_hash))
                    throw PeerError("Peer content failed integrity verification");
            }
            file.close();
            if(!file)throw std::runtime_error("Cannot close staging file");
            fs::create_hard_link(path,output);
            return;
        }catch(const PeerError& e){last=e.what();}
    }
    throw PeerError(last);
}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** args){
    std::vector<std::string> utf8;
    std::vector<const char*> argv;
    utf8.reserve(argc);
    for(int i=0;i<argc;i++){
        auto bytes=std::filesystem::path(args[i]).u8string();
        utf8.emplace_back(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        argv.push_back(utf8.back().c_str());
    }
#else
int main(int argc,char** argv){
#endif
    if((argc!=4 && argc!=5) || std::string_view(argv[2])!="-o" ||
       (argc==5 && std::string_view(argv[4])!="--allow-loopback-fixture")){
        std::cerr<<"tdl-ed2k LINK_WITH_SOURCES -o NEW_FILE\n";return 2;
    }
    try{
        auto link=td::ed2k::parse_ed2k_file_link(argv[1]);
        if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 3;
        struct Global{~Global(){curl_global_cleanup();}} global;
        const auto* utf8path=reinterpret_cast<const char8_t*>(argv[3]);
        download(link,fs::path(std::u8string(utf8path)),argc==5);
        std::cout<<"Verified "<<link.size<<" bytes\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 3;}
}
