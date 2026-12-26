#include "file_textures.h"
#include <windows.h>
#include <bcrypt.h>
#include <share.h>
#include <cstring>

namespace ef {
namespace {
using Digest=std::array<unsigned char,32>;
using Block=std::array<unsigned char,16384>;

// Journaled files can be re-opened and proved unchanged. Read only a
// few short windows on the common path, then compare every candidate byte.
std::optional<Digest> sample(std::FILE *file,uint64_t size) {
    Digest stamp{};
    unsigned char window[256];
    const auto n=std::min<uint64_t>(sizeof(window),size);
    for (unsigned i=0;i<8;++i) {
        if (_fseeki64(file,(size-n)*i/7,SEEK_SET) || std::fread(window,1,n,file)!=n) return {};
        const auto hash=crc32c(window,n);
        std::memcpy(stamp.data()+4*i,&hash,4);
        if (size==n) break;
    }
    return stamp;
}

bool identical(std::FILE *file,const std::filesystem::path &path,const FileVersion &before) {
    BinaryFile original(_wfsopen(path.c_str(),L"rb",_SH_DENYWR));
    if (!original || file_version(path)!=before || _fseeki64(file,0,SEEK_SET)) return false;
    Block a,b;
    for (uint64_t left=before.size;left;) {
        const auto count=std::min<uint64_t>(left,a.size());
        if (std::fread(a.data(),1,count,file)!=count || std::fread(b.data(),1,count,original.get())!=count ||
            std::memcmp(a.data(),b.data(),count)) return false;
        left-=count;
    }
    return true;
}

// Without a change journal the original path is not evidence of the
// resident bytes. Save a full digest while the incoming file is locked.
std::optional<Digest> digest(std::FILE *file) {
    if (_fseeki64(file,0,SEEK_END) || _ftelli64(file)>(512ll<<20) || _fseeki64(file,0,SEEK_SET)) return {};
    BCRYPT_HASH_HANDLE hash{};
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&hash,nullptr,0,nullptr,0,0)<0) return {};
    Block block;
    Digest result;
    bool ok=true;
    while (auto n=std::fread(block.data(),1,block.size(),file)) {
        if (BCryptHashData(hash,block.data(),ULONG(n),0)<0) {ok=false;break;}
    }
    ok=ok && std::feof(file) && BCryptFinishHash(hash,result.data(),ULONG(result.size()),0)>=0;
    BCryptDestroyHash(hash);
    if (!ok) return {};
    return result;
}
}

bool FileTextures::insert(Data &d,u32 limit,Entry entry) {
    const auto color=format(d);
    const auto [it,added]=files.emplace(Key{d.file,color,limit},entry);
    if (!added) return false;
    if (entry.version) sources.emplace(Source{entry.version,color,limit},&*it);
    if (entry.stamp) contents.emplace(Content{entry.version.size,*entry.stamp,color,limit},&*it);
    refresh(d);
    auto &t=entry.resident->texture;
    t->lastSampleMs=now;
    link(d,t,limit);
    return true;
}

void FileTextures::Probe::open(const std::filesystem::path &path) {
    stream.reset(_wfsopen(path.c_str(),L"rb",_SH_DENYWR));
    version=file_version(path);
    stamp.reset();
}

std::shared_ptr<Texture> FileTextures::alias(Data &d,Probe &probe,u32 limit) {
    const auto color=format(d);
    const auto &version=probe.version;
    auto share=[&](const Entry &other) -> std::shared_ptr<Texture> {
        if (!insert(d,limit,{other.resident,generation,version,other.stamp})) return {};
        ++shared;
        return other.resident->texture;
    };
    if (version) {
        auto it=sources.find({version,color,limit});
        if (it!=sources.end()) return share(it->second->second);
    }
    auto *file=probe.stream.get();
    if (!file || version.size>(512ull<<20)) return {};
    probe.stamp=version?sample(file,version.size):digest(file);
    if (!probe.stamp) return {};
    const auto [first,last]=contents.equal_range({version.size,*probe.stamp,color,limit});
    for (auto it=first;it!=last;++it) {
        const auto &[key,entry]=*it->second;
        if (!version || identical(file,std::get<0>(key),entry.version)) return share(entry);
    }
    return {};
}
} // namespace ef
