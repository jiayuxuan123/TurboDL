#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>

namespace td {
struct Range { uint64_t begin=0,end=0; };

// Persistent byte coverage is independent from the number and size of requests.
// End offsets are exclusive. No range is inferred from the logical file size.
class Coverage {
public:
    void add(uint64_t begin,uint64_t end) {
        if(begin>=end)return;
        auto it=ranges_.lower_bound(begin);
        if(it!=ranges_.begin()) {
            auto previous=std::prev(it);
            if(previous->second>=begin){
                // Sequential writes normally extend one node. Keep its allocation.
                if(end<=previous->second)return;
                if(it==ranges_.end() || it->first>end){
                    bytes_+=end-previous->second;
                    previous->second=end;
                    return;
                }
                it=previous;
            }
        }
        while(it!=ranges_.end() && it->first<=end) {
            begin=std::min(begin,it->first);end=std::max(end,it->second);
            bytes_-=it->second-it->first;it=ranges_.erase(it);
        }
        ranges_[begin]=end;bytes_+=end-begin;
    }
    uint64_t bytes()const{return bytes_;}
    std::optional<Range> gap(uint64_t total,uint64_t window)const {
        auto next=ranges_.begin();
        uint64_t cursor=0;
        if(next!=ranges_.end() && next->first==0){
            cursor=next->second;
            ++next;
        }
        if(cursor>=total)return std::nullopt;
        const auto end=next==ranges_.end()?total:std::min(total,next->first);
        return Range{cursor,cursor+std::min(window,end-cursor)};
    }
    std::optional<Range> last_range()const {
        if(ranges_.empty())return std::nullopt;
        auto it=std::prev(ranges_.end());
        return Range{it->first,it->second};
    }
    void merge(const Coverage& other) {
        for (const auto& [b, e] : other.ranges_) add(b, e);
    }
    void clear(){ranges_.clear();bytes_=0;}
private:
    std::map<uint64_t,uint64_t> ranges_;
    uint64_t bytes_=0;
};
}
