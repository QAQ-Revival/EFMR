#include "overlay_bindings.h"
#include "overlay_targets.h"
#include "vulkan/runtime_state.h"
#include "vulkan/resources/images.h"
#include <spirv/unified1/spirv.h>
#include <algorithm>

namespace ef::vk {
namespace {
const int16_t primary=DrawSlots::source_slot(DrawSlots::PixelViews,100);
const View *image(const OverlayItem &item,int16_t source) {
    if (source==primary) return item.widget && !item.image.data?&rt->opaque:&item.image;
    for (const auto &t:item.textures) if (t.source==source) return &t.view;
    // Existing UI shaders can read the common atlas from both stages.
    if (source==DrawSlots::source_slot(DrawSlots::VertexViews,100)) return &item.image;
    return nullptr;
}
}

// Legacy t registers are stage-local. Pack only statically declared float
// textures into a small private set, leaving the script's slots unchanged.
bool link_overlay(OverlayPipeline &pipeline,const Interface &stage,std::vector<u32> &words,bool builtin) {
    const bool vertex=stage.stage==VK_SHADER_STAGE_VERTEX_BIT;
    if ((!vertex && stage.stage!=VK_SHADER_STAGE_FRAGMENT_BIT) || stage.complexIO) return false;
    if (vertex && (!stage.position || std::any_of(stage.inputFormat.begin(),stage.inputFormat.end(),
        [](auto f){return f!=VK_FORMAT_UNDEFINED;}))) return false;
    if (!vertex && stage.outputs!=1) return false;
    for (const auto &r:stage.bindings) {
        if (r.set || r.descriptors!=1) return false;
        if (r.binding==15 && r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && r.size<=4096) continue;
        if (r.binding==224 && r.type==VK_DESCRIPTOR_TYPE_SAMPLER) continue;
        if (r.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || !r.float2D() ||
            r.binding<32 || r.binding>=160) return false;
        const auto src=DrawSlots::source_slot(vertex && !builtin?DrawSlots::VertexViews:DrawSlots::PixelViews,r.binding-32);
        u32 index=0;
        while (index<pipeline.count && pipeline.sources[index]!=src) ++index;
        if (index==pipeline.capacity) return false;
        if (index==pipeline.count) pipeline.sources[pipeline.count++]=src;
        bool found=false;
        for (size_t i=5;i<words.size();) {
            const auto n=words[i]>>16,op=words[i]&65535;
            if (!n || n>words.size()-i) return false;
            if (op==SpvOpDecorate && n==4 && words[i+1]==r.id && words[i+2]==SpvDecorationBinding) {
                if (found || words[i+3]!=r.binding) return false;
                words[i+3]=pipeline.firstImage+index;
                found=true;
            }
            i+=n;
        }
        if (!found) return false;
    }
    return true;
}

bool same_overlay_images(const OverlayDraw &draw,const OverlayPipeline &pipeline,const OverlayItem &item) {
    // A recorded View can point at a new allocation even when the menu
    // has not changed. Compare the actual pinned descriptor handles.
    for (u32 i=0;i<pipeline.count;++i) {
        const auto *v=image(item,pipeline.sources[i]);
        if (!v || !v->data || v->data->gamePixels) return false;
        const auto texture=rt->kernels.image(*v);
        if (!texture || !texture->compatible() || texture->sampled(v->viewFormat)!=draw.images[i]) return false;
    }
    return true;
}

bool bind_overlay(VkCommandBuffer cmd,const Surface &surface,VkDescriptorSet set,
                  const OverlayPipeline &pipeline,const OverlayItem &item,const OverlayTargets *targets,OverlayDraw *draw) {
    VkWriteDescriptorSet writes[2+OverlayPipeline::capacity]{};
    VkDescriptorImageInfo images[OverlayPipeline::capacity]{};
    std::array<std::shared_ptr<Texture>,OverlayPipeline::capacity> pins;
    auto init=[&](u32 i,u32 binding,VkDescriptorType type)->VkWriteDescriptorSet & {
        auto &w=writes[i];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet=set;w.dstBinding=binding;w.descriptorCount=1;w.descriptorType=type;
        return w;
    };
    for (u32 i=0;i<pipeline.count;++i) {
        const auto *v=image(item,pipeline.sources[i]);
        if (!v || !v->data || v->data->gamePixels || v->data==item.target.data) return false;
        if (const auto *b=targets?targets->find(v->data.get()):nullptr) {
            if (!b->layer || !b->layer->ready) return false;
            const auto &color=b->layer->color;
            if (v->viewFormat && image_format(v->viewFormat)!=color.format) return false;
            images[i].imageView=color.view;
            images[i].imageLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        } else {
            auto &texture=pins[i];
            texture=rt->kernels.image(*v);
            if (!texture || !texture->compatible()) return false;
            images[i].imageView=texture->sampled(v->viewFormat);
            if (!images[i].imageView) return false;
            images[i].imageLayout=VK_IMAGE_LAYOUT_GENERAL;
        }
        init(2+i,pipeline.firstImage+i,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo=&images[i];
    }
    auto params=stream(cmd,{reinterpret_cast<const unsigned char*>(item.params.data()),sizeof(item.params)});
    if (!params.buffer) return false;
    VkDescriptorBufferInfo buf{params.buffer,params.offset,sizeof(item.params)};
    VkDescriptorImageInfo sampler{surface.sampler};
    init(0,15,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo=&buf;
    init(1,224,VK_DESCRIPTOR_TYPE_SAMPLER).pImageInfo=&sampler;
    auto &recording=rt->recordings[cmd];
    if (draw) {
        for (u32 i=0;i<pipeline.count;++i) draw->images[i]=images[i].imageView;
        if (const auto *page=recording.page(params.buffer)) draw->params=page->ptr+params.offset;
    }
    auto &owned=recording.pins;
    for (u32 i=0;i<pipeline.count;++i) if (pins[i]) owned.push_back(std::move(pins[i]));
    api.UpdateDescriptorSets(rt->device,2+pipeline.count,writes,0,nullptr);
    return true;
}
} // namespace ef::vk
