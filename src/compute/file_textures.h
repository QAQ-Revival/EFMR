#pragma once
#include "vulkan/resources/images.h"
#include "efmi/file_version.h"
#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

namespace ef {
// Only file-backed, immutable images have a reproducible source. The
// cache holds their residency, recordings hold actual GPU lifetime.
class FileTextures {
    // A nonzero size limit keys a reduced material copy of the same file.
    using Key=std::tuple<std::filesystem::path,int,u32>;
    struct Entry {std::shared_ptr<Texture> texture; FileVersion version;};
    using Table=std::map<Key,Entry>;
    Table files;
    std::vector<Table::iterator> cold;
    uint64_t now{},remaining{},generation=1;
    static Key key(const Data &d,u32 limit) {
        // Only these two overrides alter the uploaded format. A view's
        // linear/sRGB selection is handled separately by Texture::sampled.
        const int overrideFormat=d.format=="r8g8b8a8_unorm_srgb"?29:d.format=="r8g8b8a8_unorm"?28:0;
        return {d.file,overrideFormat,limit};
    }
    static void link(Data &d,const std::shared_ptr<Texture> &t,u32 limit) {
        if (limit) {d.reducedTexture=t;return;}
        d.fileTexture=t;
        d.width=t->width;d.height=t->height;d.mips=t->mips;
        d.image=true;d.fileInspected=true;
        if (d.format.empty()) d.format="dxgi"+std::to_string(dxgi_format(t->format));
    }
public:
    uint64_t bytes{},peak{},shared{},evicted{},freed{};
    uint64_t revalidated{},invalidated{};
    std::shared_ptr<Texture> get(Data &d,u32 limit=0) {
        auto &linked=limit?d.reducedTexture:d.fileTexture;
        auto t=linked.lock();
        if (!t || t->fileGeneration!=generation) {
            linked.reset();
            auto it=files.find(key(d,limit));
            if (it==files.end()) return {};
            t=it->second.texture;
            if (t->fileGeneration!=generation) {
                const auto &before=it->second.version;
                if (!before || file_version(d.file)!=before) {
                    std::erase(cold,it);
                    bytes-=t->allocation;
                    files.erase(it);
                    ++invalidated;
                    return {};
                }
                t->fileGeneration=generation;
                ++revalidated;
            }
            link(d,t,limit);
            ++shared;
        }
        t->lastSampleMs=now;
        return t;
    }
    void add(Data &d,const std::shared_ptr<Texture> &t,FileVersion version={},u32 limit=0) {
        files.emplace(key(d,limit),Entry{t,version});
        t->fileGeneration=generation;
        t->lastSampleMs=now;
        bytes+=t->allocation;
        peak=std::max(peak,bytes);
        link(d,t,limit);
    }
    void clear() {
        ++generation;
        cold.clear();
        files.clear();
        bytes=remaining=0;
    }
    // Validate lazily on the next actual use. Expire files unused for a
    // full script generation, while recordings keep their own references.
    void reload() {
        cold.clear();
        remaining=0;
        std::erase_if(files,[&](const auto &item) {
            const auto &t=item.second.texture;
            if (t->fileGeneration==generation && item.second.version) return false;
            bytes-=t->allocation;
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
            auto &t=it->second.texture;
            if (t.use_count()==1 && now-t->lastSampleMs>=2000) cold.push_back(it);
        }
        std::sort(cold.begin(),cold.end(),[](auto a,auto b) {
            return a->second.texture->lastSampleMs>b->second.texture->lastSampleMs;
        });
    }
    void frame(uint64_t time) {
        now=time;
        // Spread driver destruction over multiple frames. A candidate can
        // have become visible again since the budget sample.
        for (unsigned n=0;remaining && !cold.empty() && n<4;) {
            auto it=cold.back();
            cold.pop_back();
            auto &t=it->second.texture;
            if (t.use_count()!=1 || now-t->lastSampleMs<2000) continue;
            ++evicted;
            freed+=t->allocation;
            bytes-=t->allocation;
            remaining-=std::min(remaining,t->allocation);
            files.erase(it);
            ++n;
        }
    }
};
} // namespace ef
