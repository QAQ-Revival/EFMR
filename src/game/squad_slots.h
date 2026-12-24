#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace ef::squad {
// The squad bar has four slots.
inline constexpr size_t slotCount=4;

// Confirm each type and channel constant independently before treating
// the material's environment word as four UNorm8 values in this order.
enum Kind : unsigned {Rain,Wet,WetGlobal,Snow,KindCount};
constexpr unsigned channel(Kind k) {return 1u<<k;}
constexpr unsigned allChannels=(1u<<KindCount)-1;
constexpr bool known_channel(Kind k,int64_t type,int64_t bit,int64_t bias) {
    return bias==8 && type==bit && bit==bias+8*k;
}
constexpr uint8_t intensity(uint32_t packed,Kind k) {return uint8_t(packed>>(8*k));}
constexpr uint8_t unorm(float value) {return !(value>0)?0:value>=1?255:uint8_t(value*255.f+0.5f);}

struct Wetness {
    std::array<float,KindCount> value{-1,-1,-1,-1};
    unsigned mask() const {
        unsigned result{};
        for (unsigned k=0;k<KindCount;++k) if (value[k]>=0) result|=channel(Kind(k));
        return result;
    }
};

// Per-member observations, one bit per channel. A channel is held from its
// first verified match, and owned while its byte differs from the game's.
// A change to any other byte is immaterial.
struct WetResult {
    unsigned matched{},written{},drift{},restored{},kept{},unavailable{};
};
struct WetState {
    struct Record {
        uint8_t original{},written{};
        float requested=-1;
        bool owned() const {return original!=written;}
    };
    std::array<Record,KindCount> records{};
    unsigned failed{};
    unsigned owned() const {
        unsigned mask{};
        for (unsigned k=0;k<KindCount;++k) if (records[k].owned()) mask|=channel(Kind(k));
        return mask;
    }
    // set(kind,value) calls the named setter and reads the same controller
    // again. Never write the whole word or guess a missing original.
    template<class Set> WetResult apply(const Wetness &want,unsigned available,
                                       std::optional<uint32_t> &word,Set set) {
        WetResult result;
        for (unsigned i=0;i<KindCount;++i) {
            const auto k=Kind(i);
            const auto bit=channel(k);
            auto &record=records[i];
            const bool release=want.value[i]<0;
            if (release && !record.owned()) {record={};continue;}
            if (!word || !(available&bit) || (failed&bit)) {
                result.unavailable|=bit;
                if (release) record={};
                continue;
            }
            const auto current=intensity(*word,k);
            if (record.owned() && current!=record.written) {
                result.drift|=bit;
                record={};
                if (release) {result.kept|=bit;continue;}
            }
            const float value=release?float(record.original)/255.f:want.value[i];
            const auto rounded=unorm(value);
            if (!release && (current==rounded || (record.requested==value && current==record.written))) {
                if (!record.owned()) record.original=current;
                record.written=current;
                record.requested=value;
                result.matched|=bit;
                continue;
            }
            const auto before=*word;
            word=set(k,value);
            // A setter may truncate or round. A restore must reproduce
            // the saved byte exactly. Quarantine a mismatching channel.
            const uint8_t after=word?intensity(*word,k):0;
            const bool unrelated=word && ((*word^before)&~(0xffu<<(8*i)));
            if (!word || unrelated ||
                (after!=rounded && (release || after!=uint8_t(value*255.f)))) {
                failed|=bit;
                result.unavailable|=bit;
                if (release) record={};
                if (unrelated) word.reset();
                continue;
            }
            if (release) {
                record={};
                result.restored|=bit;
            } else {
                result.matched|=bit;
                result.written|=bit;
                if (!record.owned()) record.original=current;
                record.written=after;
                record.requested=value;
            }
        }
        return result;
    }
    // The game is about to write one channel of this member. While the channel
    // is held, the game's value becomes the one to hand back later, and the
    // returned override is written instead.
    std::optional<float> hold(Kind k,float game) {
        auto &record=records[k];
        if (record.requested<0 || (failed&channel(k))) return {};
        record.original=unorm(game);
        return record.requested;
    }
};

// Match by live helper and material controller before releasing departed
// members. Reordering the squad moves observations with the member.
struct WetMember {
    uint32_t helper{},perDraw{};
    WetState state;
    // Channels the game already wrote, with the override, since the last scan.
    unsigned forwarded{};
};
struct WetTeam {
    std::array<WetMember,slotCount> slots{};
    bool empty() const {
        for (const auto &slot:slots) if (slot.helper) return false;
        return true;
    }
    template<class Matches,class Release> void sync(Matches matches,Release release) {
        std::array<WetMember,slotCount> next{};
        for (size_t i=0;i<slotCount;++i)
            for (auto &old:slots) if (old.helper && matches(old,i)) {
                next[i]=std::exchange(old,WetMember{});
                break;
            }
        for (auto &old:slots) if (old.helper) release(old);
        slots=next;
    }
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
