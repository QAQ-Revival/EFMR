#pragma once
#include "vulkan/resources/images.h"
#include "efmi/file_version.h"
#include <algorithm>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace ef {
// Only file-backed, immutable images have a reproducible source. The
// cache holds their residency, recordings hold actual GPU lifetime.
class FileTextures {
    // A nonzero size limit keys a reduced material copy of the same file.
    using Key=std::tuple<std::filesystem::path,int,u32>;
    using Stamp=std::array<unsigned char,32>;
    struct Resident {std::shared_ptr<Texture> texture;};
    struct Entry {
        std::shared_ptr<Resident> resident;
        uint64_t generation;
        FileVersion version;
        std::optional<Stamp> stamp;
    };
    using Table=std::map<Key,Entry>;
    Table files;
    // A path may be a hard link or pass through a directory junction.
    // Index the underlying file only when the filesystem provides a USN.
    using Source=std::tuple<FileVersion,int,u32>;
    using Content=std::tuple<uint64_t,Stamp,int,u32>;
    std::multimap<Source,const Table::value_type *> sources;
    std::multimap<Content,const Table::value_type *> contents;
    std::vector<Table::iterator> cold;
    uint64_t now{},remaining{},generation=1;
    static int format(const Data &d) {
        // Only these two overrides alter the uploaded format. A view's
        // linear/sRGB selection is handled separately by Texture::sampled.
        return d.format=="r8g8b8a8_unorm_srgb"?29:d.format=="r8g8b8a8_unorm"?28:0;
    }
    // Validate paths independently after reload. One alias can be replaced
    // while another still names the original file.
    void refresh(Data &d) const {
        if (d.fileGeneration==generation) return;
        d.fileGeneration=generation;
        d.fileTexture.reset();
        d.reducedTexture.reset();
        d.reducedLimit=0;
    }
    bool unlink(const Table::value_type &item) {
        const auto &[key,entry]=item;
        const auto color=std::get<1>(key);
        const auto limit=std::get<2>(key);
        auto remove=[&](auto &index,const auto &id) {
            const auto [first,last]=index.equal_range(id);
            for (auto it=first;it!=last;++it) if (it->second==&item) {index.erase(it);break;}
        };
        if (entry.version) remove(sources,Source{entry.version,color,limit});
        if (entry.stamp) remove(contents,Content{entry.version.size,*entry.stamp,color,limit});
        if (entry.resident.use_count()!=1) return false;
        bytes-=entry.resident->texture->allocation;
        return true;
    }
    bool insert(Data &d,u32 limit,Entry entry);
    static void link(Data &d,const std::shared_ptr<Texture> &t,u32 limit) {
        if (limit) {d.reducedTexture=t;return;}
        d.fileTexture=t;
        d.width=t->width;d.height=t->height;d.mips=t->mips;
        if (!d.layers) d.layers=1;
        d.image=true;d.fileInspected=true;
        if (d.format.empty()) d.format="dxgi"+std::to_string(dxgi_format(t->format));
    }
public:
    uint64_t bytes{},peak{},shared{},evicted{},freed{};
    uint64_t revalidated{},invalidated{};
    u32 material_limit(Data &d,u32 limit) const {
        refresh(d);
        if (d.reducedLimit!=limit) {
            d.reducedTexture.reset();
            d.reducedLimit=limit;
            d.reducedLevels=skipped_levels(d.file,limit);
        }
        return d.reducedLevels?limit:0;
    }
    std::shared_ptr<Texture> get(Data &d,u32 limit=0) {
        refresh(d);
        auto &linked=limit?d.reducedTexture:d.fileTexture;
        auto t=linked.lock();
        if (!t) {
            auto it=files.find({d.file,format(d),limit});
            if (it==files.end()) return {};
            t=it->second.resident->texture;
            if (it->second.generation!=generation) {
                const auto &before=it->second.version;
                if (!before || file_version(d.file)!=before) {
                    std::erase(cold,it);
                    unlink(*it);
                    files.erase(it);
                    ++invalidated;
                    return {};
                }
                it->second.generation=generation;
                ++revalidated;
            }
            link(d,t,limit);
            ++shared;
        }
        t->lastSampleMs=now;
        return t;
    }
    // The read lock spans fingerprinting and decoding. Only the stamp
    // survives the upload, never a file handle or a second pixel buffer.
    struct Probe {
        BinaryFile stream;
        FileVersion version;
        std::optional<Stamp> stamp;
        void open(const std::filesystem::path &path);
    };
    std::shared_ptr<Texture> alias(Data &d,Probe &probe,u32 limit=0);
    void add(Data &d,const std::shared_ptr<Texture> &t,FileVersion version={},u32 limit=0,
             std::optional<Stamp> stamp={}) {
        if (!insert(d,limit,{std::make_shared<Resident>(t),generation,version,stamp})) return;
        bytes+=t->allocation;
        peak=std::max(peak,bytes);
    }
    void clear() {
        ++generation;
        cold.clear();
        sources.clear();
        contents.clear();
        files.clear();
        bytes=remaining=0;
    }
    // Validate lazily on the next actual use. Expire files unused for a
    // full script generation, while recordings keep their own references.
    void reload() {
        cold.clear();
        remaining=0;
        std::erase_if(files,[&](const auto &item) {
            if (item.second.generation==generation && item.second.version) return false;
            unlink(item);
            return true;
        });
        ++generation;
    }
    // Re-evaluate once per budget sample. Leave frequently used outfits
    // alone even when other applications have consumed the available heap.
    void budget(uint64_t usage,uint64_t limit,uint64_t heap) {
        constexpr uint64_t MiB=1024*1024;
        cold.clear();
        const auto headroom=std::min<uint64_t>(limit/10,1024*MiB);
        const auto target=limit?limit-headroom:heap/6;
        const auto used=limit?usage:bytes;
        remaining=used>target?std::min(used-target,bytes):0;
        if (!remaining || !target) return;
        for (auto it=files.begin();it!=files.end();++it) {
            auto &t=it->second.resident->texture;
            if (t.use_count()==1 && now-t->lastSampleMs>=2000) cold.push_back(it);
        }
        std::sort(cold.begin(),cold.end(),[](auto a,auto b) {
            return a->second.resident->texture->lastSampleMs>b->second.resident->texture->lastSampleMs;
        });
    }
    void frame(uint64_t time) {
        now=time;
        // Spread driver destruction over multiple frames. A candidate can
        // have become visible again since the budget sample.
        for (unsigned n=0;remaining && !cold.empty() && n<4;) {
            auto it=cold.back();
            cold.pop_back();
            auto &t=it->second.resident->texture;
            if (t.use_count()!=1 || now-t->lastSampleMs<2000) continue;
            if (unlink(*it)) {
                ++evicted;
                freed+=t->allocation;
                remaining-=std::min(remaining,t->allocation);
                ++n;
            }
            files.erase(it);
        }
    }
};
} // namespace ef
