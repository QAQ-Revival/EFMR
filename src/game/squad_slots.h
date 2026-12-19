#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace ef::squad {
// The squad bar has four slots.
inline constexpr size_t slotCount=4;

// Strengths of the wet, rain and snow effects that this module sets on the
// squad members. A negative strength leaves that effect to the game.
enum Kind : unsigned {Wet,Rain,Snow,KindCount};
struct Wetness {
    std::array<float,KindCount> value{-1,-1,-1};
    bool any() const {return value[Wet]>=0 || value[Rain]>=0 || value[Snow]>=0;}
    // set(kind,strength) for each effect this module sets.
    template<class F> void push(F set) const {
        for (unsigned k=0;k<KindCount;++k) if (value[k]>=0) set(Kind(k),value[k]);
    }
    // Hands the same effects back as zero, so no strength of this module
    // stays on a member it leaves.
    template<class F> void hand_back(F set) const {
        for (unsigned k=0;k<KindCount;++k) if (value[k]>=0) set(Kind(k),0.f);
    }
    bool operator==(const Wetness &) const=default;
};

// One effect material added to the renderers of a squad member. Engine-free:
// Ops attaches and detaches. Main thread only in the runtime.
struct Slot {
    // The member's material controller this slot is attached to, and the
    // one that refused an attach, so a refusal is not retried every scan.
    const void *controller{},*refused{};
    // Returned by the controller; what Ops holds to release it.
    int32_t handle=-1;
    uint32_t material{},helper{};
};

// Ops: bool attach(size_t index,const void *controller,Slot &slot) fills
// handle, material and helper; void detach(Slot &slot) releases them.
template<class Ops> struct Roster {
    std::array<Slot,slotCount> slots{};
    // wanted: the controller of each slot's member, null for none. A slot
    // whose member changed is detached before the new one is attached.
    void sync(const std::array<const void *,slotCount> &wanted,Ops &ops) {
        for (size_t i=0;i<slotCount;++i) {
            auto &slot=slots[i];
            if (slot.controller && slot.controller!=wanted[i]) {
                ops.detach(slot);
                slot={};
            }
            if (slot.refused!=wanted[i]) slot.refused=nullptr;
            if (!wanted[i] || slot.controller || slot.refused) continue;
            Slot next;
            if (ops.attach(i,wanted[i],next)) {
                next.controller=wanted[i];
                slot=next;
            } else slot.refused=wanted[i];
        }
    }
    void clear(Ops &ops) {
        for (auto &slot:slots) {
            if (slot.controller) ops.detach(slot);
            slot={};
        }
    }
    bool empty() const {
        for (const auto &slot:slots) if (slot.controller) return false;
        return true;
    }
};
}
