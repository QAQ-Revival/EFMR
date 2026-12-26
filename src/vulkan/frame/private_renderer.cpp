#include "private_renderer.h"
#include "private_layers.h"
#include "overlay_bindings.h"
#include "overlay_targets.h"
#include "vulkan/runtime_state.h"
#include <algorithm>

namespace ef::vk {
namespace {
// The script holds a logical image. The recorded draw pins the particular
// device allocation it consumes, even across F10 and subsequent writes.
struct Production {
    std::vector<OverlayItem> items;
    std::unordered_map<const Data *,std::shared_ptr<Data>> images;
    std::shared_ptr<uint64_t> live;
    uint64_t bytes{};
    ~Production() {if (live) *live-=bytes;}

    bool own(const OverlayTargets &targets) {
        for (const auto &[source,binding]:targets.bindings) {
            const auto &pool=targets.pool;
            const auto it=std::find_if(pool.begin(),pool.end(),[&](const auto &p){return p.get()==binding.layer;});
            if (it==pool.end() || !*it || !(*it)->ready) return false;
            auto data=std::make_shared<Data>(*source);
            data->recorded.reset();
            data->texture=std::shared_ptr<Texture>(*it,&(*it)->color);
            bytes+=data->texture->allocation;
            images.emplace(source,std::move(data));
        }
        return true;
    }
    void bind(View &v) const {
        if (!v.data || !v.data->image) return;
        auto it=images.find(v.data.get());
        if (it!=images.end()) v.data=it->second;
    }
    void apply(Packet &packet) const {
        for (auto &binding:packet.slots.bindings) bind(binding.view);
        bind(packet.cutout);
        bind(packet.rainSample);
        if (packet.glow && images.contains(packet.glow->texture.data.get())) {
            auto value=std::make_shared<Glow>(*packet.glow);
            bind(value->texture);packet.glow=std::move(value);
        }
        if (packet.opacity && images.contains(packet.opacity->mask.data.get())) {
            auto value=std::make_shared<Opacity>(*packet.opacity);
            bind(value->mask);packet.opacity=std::move(value);
        }
    }
};
}

// This queue belongs exclusively to the runtime. No game command buffer
// is interrupted, resubmitted or used to read back the generated images.
class PrivateRenderer final : public RedirectBatch {
    Surface surface;
    std::shared_ptr<Production> last;
    bool lost{};

    bool initialize() {
        if (surface.slots.size()) return true;
        const auto &memory=rt->memory;
        if (!rt->privateQueue || !memory.memoryTypeCount || !api.CmdPipelineBarrier) return false;
        surface.family=rt->privateFamily;
        surface.slots.resize(1);
        if (make_overlay_layout(surface) && make_overlay_slot(surface.slots.front().recordings.front(),surface.family)) return true;
        lost=true;
        return false;
    }
    bool execute(const Output &ordinary,std::span<const TargetCommand> commands) {
        std::vector<OverlayItem> items;
        if (lost || !private_layers(commands,ordinary,items)) return false;
        if (last && same_layers(items,last->items)) {
            selected=last;
            ++rt->metrics.privateHits;
            return true;
        }
        last.reset();
        if (!rt->privateBytes) rt->privateBytes=std::make_shared<uint64_t>(0);
        // One additional 96 MiB set can be made while older draws are in
        // flight. Never overwrite a sampled layer to make room.
        if (*rt->privateBytes>(96ull<<20) || !initialize()) return false;
        auto &slot=surface.slots.front().recordings.front();
        if (!record_layers(surface,slot,items,true)) return false;
        auto output=std::make_shared<Production>();
        output->items=std::move(items);
        if (!output->own(*slot.targets)) return false;
        if (api.ResetFences(rt->device,1,&slot.complete)!=VK_SUCCESS) return false;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&slot.command;
        if (api.QueueSubmit(rt->privateQueue,1,&submit,slot.complete)!=VK_SUCCESS) {lost=true;return false;}
        ++rt->metrics.privateDraws;
        slot.submitted=true;
        {
            Timing::Measure timer{rt->metrics.privateWait};
            if (api.WaitForFences(rt->device,1,&slot.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) {
                lost=true;return false;
            }
        }
        slot.submitted=false;
        output->live=rt->privateBytes;
        *output->live+=output->bytes;
        last=selected=std::move(output);
        return true;
    }
    bool accept(const Input &,const Output &ordinary,std::span<const TargetCommand> commands) noexcept override {
        try {if (execute(ordinary,commands)) return true;}
        catch (...) { /* A rejected batch is rolled back by the script VM. */ }
        ++rt->metrics.privateMisses;
        return false;
    }
public:
    std::shared_ptr<Production> selected;
    PrivateRenderer():RedirectBatch(true) {}
    ~PrivateRenderer() {close_surface(surface);}
};

void begin_private(Input &input) {
    if (!rt->offscreen) rt->offscreen=std::make_shared<PrivateRenderer>();
    rt->offscreen->selected.reset();
    input.redirect=rt->offscreen.get();
}

void apply_private(VkCommandBuffer cmd,Output &output) {
    auto generation=std::move(rt->offscreen->selected);
    if (!generation || output.failed || output.missingTexture) return;
    for (auto &packet:output.draws) generation->apply(packet);
    auto &pins=rt->recordings[cmd].pins;
    if (pins.empty() || pins.back().get()!=generation.get()) pins.push_back(std::move(generation));
}
} // namespace ef::vk
