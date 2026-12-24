#pragma once
#include "vulkan/api.h"
#include "efmi/resources.h"
#include "shader/shader.h"
#include "shader/glow_input.h"
#include "shader/rain.h"
#include "shader/predicates.h"
#include "shader/postfx.h"
#include "shader/postfx_scene.h"
#include "vulkan/ttl/pass.h"
#include <algorithm>
#include <deque>
#include <map>
#include <stdexcept>

namespace ef::vk {
struct SetShape {
    VkDevice device{};
    VkDescriptorSetLayout replica{};
    // A single update can spill from an array into subsequent bindings.
    // Number descriptors consecutively, independently of shader slots.
    struct Binding {
        u32 binding;
        VkDescriptorType descriptorType;
        u32 descriptorCount,first{},dynamicFirst{};
    };
    std::vector<Binding> bindings;
    u32 dynamicCount{};
    bool replayBindings{};
    const Binding *find(u32 index) const {
        if (index<bindings.size() && bindings[index].binding==index) return &bindings[index];
        auto it=std::lower_bound(bindings.begin(),bindings.end(),index,
            [](const Binding &b,u32 slot){return b.binding<slot;});
        return it!=bindings.end() && it->binding==index?&*it:nullptr;
    }
    ~SetShape() { if (replica) api.DestroyDescriptorSetLayout(device,replica,nullptr); }
};
struct Descriptor {
    VkDescriptorBufferInfo buffer{};
    VkDescriptorImageInfo image{};
    VkBufferView texel{};
    uint64_t samplerStamp{};
    uint64_t bufferStamp{};
    uint64_t imageStamp{};
};
// The descriptors of one set by consecutive number. A game update writes them
// in ascending order and one draw looks up dozens, so keep a sorted block.
class DescriptorTable {
    std::vector<std::pair<u32,Descriptor>> entries;
    template<class T> static auto lower(T &list,u32 key) {
        if (key<list.size() && list[key].first==key) return list.begin()+key;
        return std::lower_bound(list.begin(),list.end(),key,[](const auto &e,u32 k){return e.first<k;});
    }
    template<class T> static auto locate(T &list,u32 key) {
        auto it=lower(list,key);
        return it!=list.end() && it->first==key?it:list.end();
    }
public:
    auto begin() {return entries.begin();}
    auto end() {return entries.end();}
    auto begin() const {return entries.begin();}
    auto end() const {return entries.end();}
    auto find(u32 key) {return locate(entries,key);}
    auto find(u32 key) const {return locate(entries,key);}
    bool empty() const {return entries.empty();}
    void reserve(size_t count) {entries.reserve(count);}
    // Unlike a map, adding a descriptor can move the others.
    Descriptor &operator[](u32 key) {
        if (entries.empty() || entries.back().first<key) return entries.emplace_back(key,Descriptor{}).second;
        auto it=lower(entries,key);
        if (it==entries.end() || it->first!=key) it=entries.emplace(it,key,Descriptor{});
        return it->second;
    }
    Descriptor &at(u32 key) {
        auto it=find(key);
        if (it==entries.end()) throw std::out_of_range("descriptor");
        return it->second;
    }
    void erase(u32 key) {if (auto it=find(key);it!=entries.end()) entries.erase(it);}
};
// What a script draw needs to know about a bound image.
struct ImageFacts {
    u32 hash{},format{};
    bool known{},present{},sized{}; // sized: larger than a placeholder
};
struct GameSet {
    VkDescriptorPool pool{};
    std::shared_ptr<SetShape> shape;
    uint64_t version{};
    DescriptorTable values;
    // The same sets return in every pass and frame. Valid for one version of
    // this set and one state of the image registries.
    std::vector<ImageFacts> images;
    uint64_t imagesVersion{},imagesRevision{};
    bool replayComplete=true;
};
struct UseSet {
    VkDescriptorSet set{};
    std::vector<u32> offsets;
};
struct PassTargets {
    struct Slot { u32 attachment=VK_ATTACHMENT_UNUSED,format{}; VkFormat native{}; };
    std::array<Slot,9> slots{};
    u32 colors{};
    bool depth{},known{};
};
struct Framebuffer {
    VkExtent2D extent{};
    std::vector<VkImageView> views;
};
// Pipelines can outlive the game's shader modules and render pass. Only
// private replicas are used for variants created after the original call.
struct RenderPass {
    ttl::StoredTargets stored;
    VkDevice device{};
    VkRenderPass replica{};
    std::vector<PassTargets> subpasses;
    ~RenderPass() {if (replica) api.DestroyRenderPass(device,replica,nullptr);}
};
struct GraphicsShader {
    VkDevice device{};
    VkShaderModule replica{};
    std::vector<u32> original;
    std::optional<RainSample> rain;
    std::optional<std::vector<TextureSample>> samples;
    std::optional<u32> fadeOperand;
    std::optional<bool> samplesUV;
    std::map<std::tuple<u32,FragmentMode,bool,bool>,VkShaderModule> variants;
    bool replayable{},effects{},visibilityEdit{};
    std::optional<GlowInput> glowInput;
    // A game post-processing effect that a twin pipeline can leave out.
    std::shared_ptr<const ef::PostfxEdit> postfx;
    // HDR only: the same program writing its scene colour before grading,
    // from the original and from the postfx edit.
    std::shared_ptr<const ef::PostfxScene> scene,sceneUnblurred;
    const char *sceneRejected{}; // a static string; null if HDR was off at creation
    ~GraphicsShader() {
        if (replica) api.DestroyShaderModule(device,replica,nullptr);
        for (auto &[_,module]:variants) if (module) api.DestroyShaderModule(device,module,nullptr);
    }
};
struct PipelineRecipe;
struct DescriptorState {
    uint64_t nextVersion{};
    // Bumped whenever an image, a view or an image hash changes.
    uint64_t imageRevision{};
    u32 spanningWrites{},spanningCopies{},spanningTemplates{};
    std::unordered_map<VkShaderModule,std::shared_ptr<GraphicsShader>> graphicsShaders;
    // Kept only while a capture saves programs.
    std::unordered_map<VkShaderModule,std::shared_ptr<const std::vector<u32>>> computeShaders;
    struct UVReference {std::weak_ptr<PipelineRecipe> recipe;std::weak_ptr<GraphicsShader> pixel;};
    std::unordered_multimap<u32,UVReference> uvSources;
    struct MaskProof {
        std::weak_ptr<Data> indices,vertices,mask;
        VkFormat format{};
        u32 stride{};
        bool expired() const {return indices.expired() || vertices.expired() || mask.expired();}
    };
    using MaskKey=std::tuple<u32,u32,u32,int,uintptr_t,size_t,uintptr_t,size_t,uintptr_t,uint16_t>;
    std::map<MaskKey,MaskProof> maskInputs;
    struct ImageInfo {
        u32 width,height,mips,format,hash{};
        uint64_t serial{};
        struct Level {
            VkBuffer buffer{};
            uint64_t serial{};
            VkDeviceSize offset{};
            u32 crc{};
            std::weak_ptr<const ef::Bytes> retained;
        };
        bool sampledUpload{};
        bool singleSample{};
        bool sampleable{};
        u32 layers{};
        uint64_t revision{};
        std::vector<Level> uploads;
    };
    std::unordered_map<VkImage,ImageInfo> images;
    struct Retained {
        VkImage image;
        u32 mip;
        std::shared_ptr<const ef::Bytes> bytes;
    };
    std::deque<Retained> retained;
    size_t retainedBytes{},obsoleteBytes{};
    uint64_t reclaimedBytes{},pendingSources{},missingStaging{};
    uint64_t retainedHits{},retainedUploads{},staleUploads{};
    struct ViewInfo {
        VkImage image;
        u32 format,level;
        uint64_t serial;
        u32 layer,layers,levels;
        VkComponentMapping components;
    };
    std::unordered_map<VkImageView,ViewInfo> imageViews;
    struct TexelView {
        VkDescriptorBufferInfo window;
        VkFormat format;
        uint64_t bufferSerial,serial;
    };
    std::unordered_map<VkBufferView,TexelView> texelViews;
    std::unordered_map<VkRenderPass,std::shared_ptr<RenderPass>> passes;
    std::unordered_map<VkFramebuffer,std::shared_ptr<Framebuffer>> frames;
    std::unordered_map<VkShaderModule,ef::Interface> shaders;
    struct SetMeta {
        VkDescriptorPool pool{};
        u32 dynamicCount{};
    };
    std::unordered_map<VkDescriptorSetLayout,std::shared_ptr<SetShape>> shapes;
    std::unordered_map<VkDescriptorSetLayout,u32> layoutDynamicCounts;
    std::unordered_map<VkDescriptorSet,GameSet> sets;
    std::unordered_map<VkDescriptorSet,SetMeta> setMeta;
    std::unordered_map<VkDescriptorUpdateTemplate,std::vector<VkDescriptorUpdateTemplateEntry>> templates;
};
struct PipelineLayout {
    VkDevice d{};
    VkPipelineLayout layout{};
    VkPipelineLayout extended{};
    u32 extras{};
    std::array<std::shared_ptr<SetShape>,8> replayShapes{};
    uint64_t restoreId{};
    u32 restoreSets{};
    ~PipelineLayout() {
        if (extended) api.DestroyPipelineLayout(d,extended,nullptr);
        if (layout) api.DestroyPipelineLayout(d,layout,nullptr);
    }
};

inline bool dynamic(VkDescriptorType t) {
    return t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}
inline bool buffer_type(VkDescriptorType t) {
    return dynamic(t) || t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

struct CommandState;
const Descriptor *descriptor(const CommandState &s,const ef::Register &slot,u32 &offset);
// Resolves each bound set once for a caller that reads many of its slots.
struct BoundSets {
    std::array<GameSet *,8> sets{};
    u32 known{};
    GameSet *set(const CommandState &s,u32 index);
    const Descriptor *find(const CommandState &s,const ef::Register &slot,u32 &offset);
    // Null unless the slot holds an image that the runtime follows.
    const ImageFacts *image(const CommandState &s,const ef::Register &slot);
};
struct ComputeTrace;
const Descriptor *compute_descriptor(const ComputeTrace &trace,const ef::Register &slot,u32 &offset);
} // namespace ef::vk
