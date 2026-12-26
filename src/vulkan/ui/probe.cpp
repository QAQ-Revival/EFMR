#include "probe.h"
#include "vulkan/runtime_state.h"
#include <algorithm>
#include <cstring>
#include <sstream>

namespace ef::vk {
namespace {
using namespace std::chrono_literals;
constexpr u32 lines=32,checks=128;

// Number only the objects that make it into a report. No handles or
// persistent resource fingerprints leave this session.
template<class Key> struct Labels {
    std::unordered_map<Key,u32> labels;
    u32 operator()(Key key) {
        return key?labels.try_emplace(key,u32(labels.size()+1)).first->second:0;
    }
};

struct Image {
    uint64_t serial{};
    u32 width{},height{},format{};
};

Image image(VkImageView view) {
    auto it=rt->desc.imageViews.find(view);
    if (it==rt->desc.imageViews.end()) return {};
    const auto &v=it->second;
    auto info=rt->desc.images.find(v.image);
    if (info==rt->desc.images.end() || v.level>=32) return {v.serial,0,0,v.format};
    const auto &i=info->second;
    return {i.serial,std::max(1u,i.width>>v.level),std::max(1u,i.height>>v.level),v.format?v.format:i.format};
}

// Two six-index samples, never a hash or a full scan. A matching pair
// describes only geometry and does not identify any particular UI element.
template<class T> char quad_ends(std::span<const unsigned char> bytes) {
    std::array<T,6> first,last;
    std::memcpy(first.data(),bytes.data(),sizeof(first));
    std::memcpy(last.data(),bytes.data()+bytes.size()-sizeof(last),sizeof(last));
    auto quad=[](const auto &a,uint64_t base) {
        return a[0]==base && a[1]==base+1 && a[2]==base+2 && a[3]==base+2 && a[4]==base+3 && a[5]==base;
    };
    auto distance=4*(bytes.size()/sizeof(first)-1);
    return quad(first,first[0]) && quad(last,first[0]+distance)?'q':'x';
}

char shape(const CommandState &s,u32 first,u32 count,u32 width) {
    if (!width || !count || count%6) return '-';
    auto it=rt->buffers.find(s.ib.buffer);
    if (it==rt->buffers.end() || it->second.gpuWritable) return '?';
    const auto &buffer=it->second;
    auto end=(uint64_t(first)+count)*width;
    if (s.ib.offset>buffer.size || end>buffer.size-s.ib.offset || (s.indexSize && end>s.indexSize)) return '?';
    const auto offset=s.ib.offset+uint64_t(first)*width,length=uint64_t(count)*width;
    // Do not materialize pending writes. Doing so here would advance the
    // script's local index preview before its own draw filter has run.
    const IndexUploads *preview=nullptr;
    if (s.indices) {
        if (s.indices->applied!=s.indices->writes.size()) return '?';
        const auto local=s.indices->local.find(s.ib.buffer);
        if (local!=s.indices->local.end()) {
            if (local->second.serial!=buffer.serial || !local->second.bytes) return '?';
            preview=local->second.bytes.get();
        }
    }
    auto bytes=preview?preview->read(offset,length):mapped_bytes({s.ib.buffer,offset},length);
    if (bytes.size()!=length) return '?';
    return width==2?quad_ends<uint16_t>(bytes):quad_ends<uint32_t>(bytes);
}

struct Event {
    VkCommandBuffer cmd{};
    VkPipeline pipe{};
    u32 order{},first{},count{},width{},stride{},textures{};
    bool range{},vbMapped{};
    char geometry{},depth{};
    Image target,texture;
};

// Keep both script-range candidates and independent controls. A range is
// only a priority hint. No matching rule or active Mod is required.
struct Window {
    std::array<Event,lines*3/4> ranges{};
    std::array<Event,lines> others{};
    u32 indexed{},single{},rangeCount{},otherCount{},unknown{},quad{};
};
}

struct UiProbe::Session {
    std::filesystem::path marker;
    Clock::time_point start;
    u32 ticks{},samples{};
    Labels<VkCommandBuffer> commands;
    Labels<VkPipeline> pipelines;
    Labels<uint64_t> images;
    Window window;

    void report(u32 frame,std::ostream &log) {
        const auto &w=window;
        auto total=w.rangeCount+w.otherCount;
        auto preferred=std::min(w.rangeCount,u32(w.ranges.size()));
        auto ordinary=std::min(w.otherCount,lines-preferred);
        std::array<const Event *,lines> selected;
        size_t used=0;
        for (auto i=w.rangeCount-preferred;i<w.rangeCount;++i) selected[used++]=&w.ranges[i%w.ranges.size()];
        for (auto i=w.otherCount-ordinary;i<w.otherCount;++i) selected[used++]=&w.others[i%w.others.size()];
        std::sort(selected.begin(),selected.begin()+used,[](auto a,auto b){return a->order<b->order;});
        std::ostringstream block;
        auto attempted=std::min(w.rangeCount,checks)+std::min(w.otherCount,checks);
        block<<"UI probe frame="<<frame<<" sample="<<samples+1<<" indexed="<<w.indexed<<" single="<<w.single
             <<" candidates="<<total<<" ranges="<<w.rangeCount<<" overBudget="<<total-attempted
             <<" quadEnds="<<w.quad<<" unknown="<<w.unknown<<" shown="<<used<<'\n';
        auto describe=[&](const Image &im) {
            block<<images(im.serial)<<'/'<<im.width<<'x'<<im.height<<'/'<<im.format;
        };
        for (size_t i=0;i<used;++i) {
            const auto &e=*selected[i];
            block<<"UI #"<<e.order<<" cmd="<<commands(e.cmd)<<" pipe="<<pipelines(e.pipe)
                 <<" ib="<<e.width*8<<e.geometry<<" first="<<e.first<<" count="<<e.count
                 <<" range="<<e.range<<" stride="<<e.stride<<" vbMapped="<<e.vbMapped<<" depth="<<e.depth<<" target=";
            describe(e.target);
            block<<" textures="<<e.textures<<" image=";
            describe(e.texture);
            block<<'\n';
        }
        log<<block.str();
        window={};
    }
};

UiProbe::UiProbe()=default;
UiProbe::~UiProbe()=default;

void UiProbe::configure(const std::filesystem::path &base,std::ostream &log,bool allowed) noexcept {
    session.reset();
    capture=false;
    if (!allowed) return;
    try {
        auto marker=base/"efmr-ui-probe.flag";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(marker,ec)) return;
        session=std::make_unique<Session>();
        session->marker=std::move(marker);
        log<<"UI probe armed, three pairs in recording order\n";
    } catch (...) {session.reset();}
}

void UiProbe::observe(VkCommandBuffer cmd,const CommandState &s,u32 count,u32 instances,
                      u32 first,int base,u32 start) noexcept {
    if (!capture) return;
    auto &w=session->window;
    ++w.indexed;
    auto found=rt->pipelines.find(s.pipeline);
    if (found==rt->pipelines.end()) return;
    const auto &p=found->second;
    const auto &targets=s.dynamicTargets.known?s.dynamicTargets:p.targets;
    if ((targets.known?targets.colors:p.ps.outputs)!=1) return;
    ++w.single;
    if (instances!=1 || start || !count || count%6) return;
    const bool range=rt->scripts.wants_draw(count,first,base);
    auto n=range?w.rangeCount++:w.otherCount++;
    auto &e=range?w.ranges[n%w.ranges.size()]:w.others[n%w.others.size()];
    e={};
    e.cmd=cmd;e.pipe=s.pipeline;e.order=w.indexed;e.first=first;e.count=count;e.range=range;
    e.width=s.type==VK_INDEX_TYPE_UINT16?2:s.type==VK_INDEX_TYPE_UINT32?4:0;
    e.geometry=n<checks?shape(s,first,count,e.width):'.';
    if (e.geometry=='q') ++w.quad;
    if (e.geometry=='?') ++w.unknown;
    e.stride=s.dynamicStride[0]?u32(s.strides[0]):p.stride[0];
    // Check availability at the binding only. Never dereference vertex data.
    e.vbMapped=s.vb[0].buffer && !mapped_bytes(s.vb[0],1).empty();
    e.depth=targets.known?(targets.depth?'1':'0'):'?';
    e.target=image(attachment_view(s,targets,0));
    if (!e.target.width) {
        const auto size=s.dynamicTargets.known?s.dynamicExtent:s.framebuffer?s.framebuffer->extent:VkExtent2D{};
        e.target.width=size.width;e.target.height=size.height;
    }
    e.textures=u32(p.ps.sampled.size());
    if (!p.ps.sampled.empty() && p.ps.sampled.front()<p.ps.t.size()) {
        const auto &reg=p.ps.t[p.ps.sampled.front()];
        if (reg.sampled2D) {
            u32 offset=0;
            if (auto binding=descriptor(s,reg,offset)) e.texture=image(binding->image.imageView);
        }
    }
}

void UiProbe::end_frame(u32 frame,std::ostream &log,Clock::time_point now) noexcept {
    if (!session) return;
    try {
        auto &s=*session;
        if (!s.ticks++) s.start=now;
        auto elapsed=now-s.start;
        if (!capture && elapsed<2s*(s.samples/2) && s.ticks<1200) return;
        std::error_code ec;
        const bool present=std::filesystem::is_regular_file(s.marker,ec);
        if (capture && present) {
            s.report(frame,log);
            ++s.samples;
        }
        if (present && s.samples<6 && s.ticks<1200 && elapsed<6s) {
            capture=elapsed>=2s*(s.samples/2);
            return;
        }
        log<<"UI probe ended samples="<<s.samples<<" reason="
           <<(!present?"disabled":s.samples==6?"complete":"limit")<<std::endl;
    } catch (...) {}
    capture=false;
    session.reset();
}
}
