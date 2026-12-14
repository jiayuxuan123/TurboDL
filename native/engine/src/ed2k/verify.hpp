#pragma once
#include "ed2k_hash.hpp"
#include "../storage.hpp"
#include <algorithm>
#include <fstream>

namespace td::ed2k {
// Read at most one ED2K block at a time. The last leaf of a part is
// short even if there is more file data in the following part.
inline void verify_file(const fs::path& path,const Ed2kFileLink& link,
                        const std::function<bool()>& cancelled) {
    if(target_size(path)!=link.size)throw IntegrityError("ED2K length mismatch");
    std::ifstream file(path,std::ios::binary);
    if(!file)throw std::runtime_error("Cannot open ED2K payload");
    std::vector<uint8_t> buffer(kBlockSize);
    std::vector<AichHash> leaves;
    Ed2kFileHasher hash;
    while(hash.size()<link.size){
        if(cancelled())throw std::runtime_error("ED2K verification cancelled");
        const auto count=std::min({link.size-hash.size(),kPartSize-hash.size()%kPartSize,kBlockSize});
        if(!file.read(reinterpret_cast<char*>(buffer.data()),static_cast<std::streamsize>(count)))
            throw std::runtime_error("ED2K payload read failed");
        const std::span<const uint8_t> data(buffer.data(),static_cast<size_t>(count));
        hash.update(data);
        if(link.aich_hash)leaves.push_back(sha1_digest(data));
    }
    if(hash.file_hash()!=link.file_hash ||
       (!link.part_hashes.empty() && hash.part_hashes()!=link.part_hashes) ||
       (link.aich_hash && aich_root_from_leaves(hash.size(),leaves)!=*link.aich_hash))
        throw IntegrityError("ED2K file, part or AICH digest mismatch");
}
}
