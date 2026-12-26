#pragma once
#include "state.h"
#include "script/scripts.h"
#include <memory_resource>

namespace ef::vk {
std::optional<u32> index_hash(const CommandState &s,u32 first,u32 count,bool wanted);
void bind_shader_commands(GraphicsPipeline &pipeline,Input &in);
void dispatch_indexed(VkCommandBuffer cmd,u32 count,u32 instances,u32 first,int base,u32 start,u32 indirect);
void dispatch_vertices(PFN_vkCmdDraw next,VkCommandBuffer cmd,u32 count,u32 instances,u32 first,u32 start,u32 indirect);
bool scripted_draw(VkCommandBuffer cmd,CommandState &s,u32 hash,const DrawArgs &draw,uint64_t hunt,bool indirect);
bool vertex_draw(VkCommandBuffer cmd,CommandState &s,u32 count,u32 instances,u32 first,u32 start,uint64_t hunt,bool indirect);
struct BatchDraw {
    BatchDraw()=default;
    explicit BatchDraw(std::pmr::memory_resource *arena):sets(arena) {}
    int64_t maxVertex=-1;
    Bound ib{};
    VkIndexType type{};
    std::array<Bound,16> vb{};
    std::array<VkDeviceSize,16> stride{};
    VkPipeline pipeline{};
    bool wide{},noFade{},keptMesh{},nonIndexed{};
    bool history{}; // vb3 is the script's vb0 from the previous frame
    const char *step="index";
    // On failure only, consumed under the same graphics pipeline lock.
    const Register *rejectedSlot{};
    VkDescriptorSet extra{};
    ef::Draw draw{};
    u32 instances{},start{};
    struct Set { u32 slot; VkDescriptorSet original, replacement; std::vector<u32> offsets; };
    std::pmr::vector<Set> sets;
    Bound indirect{};
    std::optional<std::array<float,4>> blendConstants;
};

ef::View binding_view(const CommandState &s,const GraphicsPipeline &layout,std::string_view name);
void material_bindings(const CommandState &state,GraphicsPipeline &layout,ef::Input &input);
// A nonzero texture limit applies to Mod material textures in pixel views.
bool prepare_sets(VkCommandBuffer cmd,const CommandState &s,const GraphicsPipeline &layout,const ef::DrawSlots &slots,
                  BatchDraw &draw,PoseUploads *poses,u32 textureLimit=0);
void route_glow(const GraphicsPipeline &layout,ef::Input &input);
void prepare_fx(VkCommandBuffer cmd,GraphicsPipeline &layout,const ef::Input &input,const ef::Packet &packet,BatchDraw &draw);
bool bind_custom_parameters(VkCommandBuffer cmd,GraphicsPipeline &layout,const ef::Packet &packet,BatchDraw &draw,u32 used);
bool prepare_packet(VkCommandBuffer cmd,const CommandState &s,GraphicsPipeline &layout,
    const ef::Input &in,const ef::Packet &packet,BatchDraw &draw,PoseUploads *poses=nullptr);
void record_packet(VkCommandBuffer cmd,const CommandState &s,const GraphicsPipeline &layout,const BatchDraw &draw);
void sample_draw(CommandState &s,const GraphicsPipeline &layout,const ef::Input &in,const ef::Output &out,
    std::span<const BatchDraw> batch={});
} // namespace ef::vk
