#pragma once
#include "efmi/rules.h"
#include "temporary_capture.h"
#include <vulkan/vulkan.h>
#include <atomic>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace ef::vk {
struct CommandState;
struct GraphicsPipeline;
struct DrawSelector {
    std::optional<u32> ib,vs,ps,count,first,start,instances,width,height,outputs;
    std::optional<int> base;
    std::optional<bool> indexed;
    bool enabled{};
    bool readArguments{},temporary{},luminance{},shaders{},dispatches{},streamline{};
    // Uniform ranges of these sizes are printed once per captured frame.
    std::vector<u32> uniforms;
    unsigned frames=1;
    bool valid=true;
    bool specific() const {return (ib && count && first) || (vs && ps && count);}
    bool filtered() const {
        return ib || vs || ps || count || first || start || instances || width || height || outputs || base || indexed;
    }
    static DrawSelector parse(std::string_view text);
    bool matches(const CommandState &state,const GraphicsPipeline &pipeline) const;
};

struct DrawEvent {
    u32 count,instances,first,start;
    int base{};
    bool indexed{};
    std::optional<u32> hash;
    u32 indirect{}; // One-based position, zero for direct commands.
    const char *preserved{};
};

// Group counts, or the argument range of an indirect dispatch.
struct DispatchEvent {
    u32 x{},y{},z{},baseX{},baseY{},baseZ{};
    VkBuffer args{};
    VkDeviceSize offset{};
};

struct HuntResult {
    const char *action;
    const char *failure{};
    size_t packet{};
    u32 custom{},retained{},variant{},game{},layers{};
};

// Opt-in, bounded recording. Only the cheap flag for non-indexed draws
// is read outside the runtime lock.
class Hunting {
    DrawSelector filter;
    TemporaryCapture request;
    bool previous{},suppress{};
    unsigned remaining{},seen{},recorded{},dropped{};
    // Remarks follow the draw rows, so a pending decision still lands on
    // the row of its own draw.
    std::string rows,remarks;
    struct Block {VkBuffer buffer{};VkDeviceSize offset{};u32 size{};uint64_t serial{};};
    std::vector<Block> blocks;
    void note_uniforms(const CommandState &s,const GraphicsPipeline &p);
    void write_uniforms(std::ostream &log,u32 frame);
    uint64_t sequence{},pending{};
    u32 inspected{},unresolved{};
    uint64_t uninspected{};
    std::atomic_bool plain{},snapshot{},measure{},computeTrace{},dispatching{};
    u32 sampled{},measured{},dispatched{},lostDispatches{},transfers{};
    static constexpr size_t limit=4u*1024*1024;
    bool append(const CommandState &,const GraphicsPipeline &,const DrawEvent &,bool skip);
    bool append_dispatch(const CommandState &,const DispatchEvent &);
    bool append_transfer(const CommandState &,const char *kind,VkImage src,VkImage dst);
public:
    void configure(const std::filesystem::path &base,std::ostream &log,bool allowed=true);
    bool valid() const {return filter.valid;}
    void advance(u32 frame,std::ostream &log,bool focused,bool capture,bool hide);
    bool enabled() const {return filter.enabled;}
    bool active() const {return remaining || suppress;}
    bool candidate(u32 count,u32 first,u32 start) const {
        return active() && (!filter.count || *filter.count==count) && (!filter.first || *filter.first==first) &&
               (!filter.start || *filter.start==start);
    }
    bool nonindexed() const {return plain.load(std::memory_order_relaxed);}
    void unknown_indirect() {if (remaining) ++unresolved;}
    bool reads_arguments() const {return snapshot.load(std::memory_order_relaxed);}
    const DrawSelector *arguments() const {
        return remaining && filter.readArguments && sampled<256?&filter:nullptr;
    }
    u32 reserve_arguments(u32 count);
    u32 indirect_limit(u32 count);
    // Configured, whether or not a frame is being captured. Recordings
    // keep their compute bindings from the start for a later capture.
    bool measures() const {return measure.load(std::memory_order_relaxed);}
    // Compute bindings are followed for luminance summaries and dispatch rows.
    bool traces_compute() const {return computeTrace.load(std::memory_order_relaxed);}
    bool records_dispatches() const {return dispatching.load(std::memory_order_relaxed);}
    // Read under the registry lock, for modules created after configure().
    bool saves_shaders() const {return filter.enabled && filter.shaders;}
    bool watches_streamline() const {return filter.valid && filter.enabled && filter.streamline;}
    void consider_dispatch(const CommandState &s,const DispatchEvent &event);
    // Image copies, blits, resolves and clears. Caller holds the registry lock.
    void consider_transfer(const CommandState &s,const char *kind,VkImage src,VkImage dst);
    bool reserve_luminance() {return remaining && measured<192 && ++measured;}
    void remark(const std::string &row) {
        if (remaining && rows.size()+remarks.size()+row.size()<=limit) remarks+=row;
    }
    // The recording handle is needed only for the optional summaries.
    bool consider(const CommandState &s,const DrawEvent &event,uint64_t *receipt=nullptr,VkCommandBuffer cmd={});
    void resolve(uint64_t receipt,const HuntResult &result) noexcept;
};
void describe_image(std::ostream &out,VkImageView view);
void record_transfer(VkCommandBuffer cmd,const char *kind,VkImage src,VkImage dst) noexcept;
// The log is rewritten at every launch. While capture settings exist, a
// log that holds a capture first moves to the next free numbered file.
bool keep_capture_log(const std::filesystem::path &base) noexcept;
} // namespace ef::vk
