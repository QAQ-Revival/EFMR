#include "frame_streams.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace ef::script {
namespace {
// Uploads of one recording can outlive a VM. Never number two contents alike.
uint64_t next_content() {
    static std::atomic_uint64_t last{};
    return ++last;
}
}

void FrameStreams::begin(u32 now) {
    if (frame==now) return;
    copies.clear();
    heads.clear();
    frame=now;
}

View FrameStreams::copy(const View &source,u32 now,Statistics &stats) {
    if (!source.data || !source.data->gameMemory) return {};
    const auto &data=*source.data;
    const auto length=source.size();
    if (length<minimum) return {};
    const auto bytes=source.read();
    if (bytes.size()!=length) return {};
    begin(now);
    // The game writes a window before it records the first draw that reads
    // it, and the GPU sees only one version. The sample is a safeguard.
    const auto at=data.bindingOffset+source.offset;
    const auto sample=region_sample(bytes.data(),length);
    auto it=std::find_if(copies.begin(),copies.end(),[&](const Copy &c) {
        return c.serial==data.bufferSerial && c.offset==at && c.length==length;
    });
    if (it!=copies.end() && it->sample==sample) ++stats.vertexShared;
    else {
        Copy fresh{data.bufferSerial,at,length,sample,std::make_shared<Bytes>(length),next_content()};
        auto *dst=fresh.bytes->data();
        // Submeshes often share a first vertex and differ in their count.
        size_t known=0;
        for (const auto &c:copies) {
            if (c.serial!=fresh.serial || c.offset!=at) continue;
            const auto common=std::min(c.length,length);
            if (common<=known || region_sample(bytes.data(),common)!=region_sample(c.bytes->data(),common)) continue;
            std::memcpy(dst,c.bytes->data(),common);
            known=common;
        }
        copy_mapped(dst+known,bytes.data()+known,length-known);
        ++stats.vertexReads;
        stats.vertexBytes+=length-known;
        if (it==copies.end()) it=copies.insert(copies.end(),std::move(fresh));
        else *it=std::move(fresh);
    }
    auto result=source.copy(it->bytes);
    result.data->content=it->content;
    return result;
}

const Data *FrameStreams::find(const Head &key,u32 now,Statistics &stats) {
    begin(now);
    for (const auto &[known,data]:heads) if (known==key) {
        ++stats.vertexShared;
        return data.get();
    }
    return nullptr;
}

void FrameStreams::remember(Head key,const View &result) {
    result.data->content=next_content();
    heads.emplace_back(std::move(key),result.record().data);
}
}
