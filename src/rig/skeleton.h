#pragma once
#include "efmi/resources.h"
#include <optional>
#include <string_view>

namespace ef::rig {
struct Component {
    u32 offset{}, count{}; // In bones, relative to one pose.
    // One entry per supported LOD. An empty View explicitly means identity.
    std::vector<View> remaps;
    // Optional row-major 4x4 basis changes in component bone order per LOD.
    std::vector<View> corrections;
};

struct Layout {
    struct WeightMap {
        u32 component{},lod{},rows{},columns{};
        View source;
    };
    u32 bones{}, slots{};
    std::vector<Component> components;
    std::vector<WeightMap> weights;
    float meshScale=1;
};

enum class Source { Unknown, Rolling, Constant };

struct Input {
    uint64_t frame{};
    u32 component{}, lod{};
    std::optional<u32> slot; // Resolved spatial identity. Unknown draws stay original.
    u32 drawIndex{};         // Zero-based record in the bound rolling config.
    Source source{};
    View config;             // Rolling config array, or the complete CB3/CB4 view.
    View matrices;           // VS t0 for Rolling. Constant reads matrices from config.
    float scale=1;
    // Shares the config record with other readers of the same draw.
    InstanceWindow *window{};
};

enum class Status { Fallback, Imported, Reused };

struct Selection {
    Status status=Status::Fallback;
    std::string_view reason;
    // Instance pose bases in float4 rows, before the component's bone offset.
    // Static rolling offsets and duplicate constant history stay untouched.
    u32 currentRow{}, historyRow{}, lod{};
    u32 currentLod=UINT32_MAX,historyLod=UINT32_MAX;
    u32 written{};
    float currentScale=1,historyScale=1;
    u32 shortSource{};
    bool scaled(u32 lanes,float scale) const {
        return (!(lanes&1) || currentScale==scale) && (!(lanes&2) || historyScale==scale);
    }
    u32 mask() const {
        return (currentLod!=UINT32_MAX?1u:0u) | (historyLod!=UINT32_MAX?2u:0u);
    }
};

// One owner per merged skeleton. Serialize updates with draw recording.
class Skeleton {
public:
    Skeleton();
    ~Skeleton();
    Skeleton(Skeleton &&) noexcept;
    Skeleton &operator=(Skeleton &&) noexcept;

    // Use disjoint contiguous components or weighted tables with one
    // supplier per destination at each LOD. A failed reset leaves the
    // previous layout intact; don't submit the rejected layout against it.
    bool reset(Layout layout);
    void clear_slot(u32 slot);
    Selection update(const Input &input);
    Selection selected(uint64_t frame,u32 slot,u32 component) const;
    // Pin the current version at draw emission, after the required imports.
    View record() const;

private:
    struct State;
    std::unique_ptr<State> state;
};
}
