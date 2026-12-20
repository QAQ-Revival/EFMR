#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace ef::rig {
struct IdentityConfig {
    std::uint32_t slots=32;
    std::uint32_t minComponents=4;
    std::uint32_t expiryFrames=1;
    std::uint32_t timeoutFrames=255;
    float cellSize=0.125f;
    std::uint32_t radius=3;
    bool refreshOnRead=true;
    bool wide=false;
    constexpr std::uint32_t slot_limit() const {return wide?64:32;}
    constexpr std::uint32_t component_bits() const {return wide?64:16;}
};

struct Observation {
    std::optional<std::array<float,3>> position;
    std::optional<std::uint32_t> component; // Legacy Core counts distinct low four bits.
    // Stable claimant key in this pool, shared by all components of one rig.
    // When ownership is unknown, supply nullopt. Never use the draw ordinal.
    std::optional<std::uint64_t> owner;
};

enum class IdentityReason {
    Unknown, Pending, Confirmed, Reused, Expired, TimedOut,
    Ambiguous, OwnerConflict, Full, StaleFrame
};

struct Identity {
    std::optional<std::uint32_t> slot;
    IdentityReason reason=IdentityReason::Unknown;
    std::uint64_t generation{}; // Changes when a vacant slot gets a new occupant.
};

// One pool per shared slot domain. Supply all candidate instances of one
// draw together. Vacant slots are assigned in input order, but no ordinal
// survives that call. Reset on a frame-clock restart or a changed layout.
class IdentityPool {
public:
    static constexpr std::uint32_t limit=64;
    bool reset(IdentityConfig config) noexcept;
    // Use the frame's 120 Hz delta multiplier (1 if unavailable).
    // A null slot always means leave the instance on the fallback path.
    // A false return rejects the whole batch and clears every output.
    bool resolve(std::uint64_t frame,std::span<const Observation> input,
                 std::span<Identity> output,float frameScale=1.f) noexcept;
    // Auxiliary geometry supplies no evidence and cannot move a track or
    // keep an expired actor alive. Match the whole original instance batch.
    bool lookup(std::uint64_t frame,std::span<const Observation> input,
                std::span<Identity> output,float frameScale=1.f) const noexcept;

private:
    struct Track {
        std::array<std::int32_t,3> cell{};
        std::uint64_t owner{},first{},last{},generation{};
        std::uint64_t components{};
        bool confirmed{},timedOut{};
    };
    std::array<Track,limit> tracks{};
    IdentityConfig config;
    std::uint64_t active{},lastFrame{},serial{};
    bool configured{};
};
}
