#include "game/squad_slots.h"
#include <string>
#include <vector>

namespace {
using namespace ef::squad;
// Hands out a handle per attach and records what is released.
struct Fake {
    bool accept=true;
    int32_t next{};
    uint32_t material=100;
    std::vector<int32_t> attached,detached;
    std::vector<uint32_t> freed;
    bool attach(size_t,const void *,Slot &slot) {
        if (!accept) return false;
        slot.handle=next++;
        slot.material=material++;
        attached.push_back(slot.handle);
        return true;
    }
    void detach(Slot &slot) {
        detached.push_back(slot.handle);
        freed.push_back(slot.material);
    }
};

// A member's last strength per effect as the game would hold it, -1 if this
// module never set it.
struct Member {std::array<float,KindCount> value{-1,-1,-1};};
// Wetness as the runtime runs it: a slot watches its member, every scan
// pushes the strengths, a member that leaves gets zero for the same effects.
struct Wet {
    const Wetness *settings{};
    int returns{};
    static void set(Member *m,Kind k,float v) {m->value[k]=v;}
    bool attach(size_t,const void *,Slot &) {return true;}
    void detach(Slot &slot) {
        auto *m=static_cast<Member *>(const_cast<void *>(slot.controller));
        settings->hand_back([&](Kind k,float v) {set(m,k,v);});
        ++returns;
    }
};

int wetness() {
    if (Wetness{}.any() || !Wetness{{0,-1,-1}}.any() || !Wetness{{-1,-1,1}}.any()) return 20;
    Wetness settings{{0.8f,-1,0.5f}};
    Wet ops{&settings};
    Roster<Wet> r;
    Member a,b;
    using Wanted=std::array<const void *,slotCount>;
    auto scan=[&](const Wanted &wanted) {
        r.sync(wanted,ops);
        if (!settings.any()) return;
        for (const auto &slot:r.slots)
            if (slot.controller)
                settings.push([&](Kind k,float v) {Wet::set(static_cast<Member *>(const_cast<void *>(slot.controller)),k,v);});
    };
    using V=std::array<float,KindCount>;
    // Only the effects that are set; rain stays with the game.
    scan(Wanted{&a,nullptr,nullptr,nullptr});
    if (a.value!=V{0.8f,-1,0.5f}) return 21;
    // A member that leaves is handed back as zero; the newcomer gets the strengths.
    scan(Wanted{&b,nullptr,nullptr,nullptr});
    if (a.value!=V{0,-1,0} || b.value!=V{0.8f,-1,0.5f} || ops.returns!=1) return 22;
    // New settings: hand back with the old ones first, then push the new ones.
    r.clear(ops);
    settings=Wetness{{-1,1,-1}};
    scan(Wanted{&b,nullptr,nullptr,nullptr});
    if (b.value!=V{0,1,0} || ops.returns!=2) return 23;
    // Switched off: the last effect set is handed back and nothing is pushed.
    r.clear(ops);
    settings=Wetness{};
    r.clear(ops);
    if (b.value!=V{0,0,0} || ops.returns!=3 || !r.empty()) return 24;
    // A squad that loads or a world that goes: every member is handed back.
    settings=Wetness{{1,1,1}};
    scan(Wanted{&a,&b,nullptr,nullptr});
    r.clear(ops);
    if (a.value!=V{0,0,0} || b.value!=V{0,0,0} || ops.returns!=5) return 25;
    return 0;
}
}

int main() {
    int a,b,c;
    Fake ops;
    Roster<Fake> r;
    using Wanted=std::array<const void *,slotCount>;
    // Empty slots attach nothing.
    r.sync(Wanted{},ops);
    if (!r.empty() || !ops.attached.empty()) return 1;
    // One attach per member, kept while the member stays.
    r.sync(Wanted{&a,nullptr,&b,nullptr},ops);
    r.sync(Wanted{&a,nullptr,&b,nullptr},ops);
    if (ops.attached!=std::vector<int32_t>{0,1} || r.slots[0].handle!=0 || r.slots[2].handle!=1 || r.slots[1].controller) return 2;
    // A new member in a slot: the old handle is removed before the new one is added.
    r.sync(Wanted{&c,nullptr,&b,nullptr},ops);
    if (ops.detached!=std::vector<int32_t>{0} || ops.freed!=std::vector<uint32_t>{100} || r.slots[0].handle!=2 ||
        r.slots[0].controller!=&c) return 3;
    // A member that leaves releases its slot.
    r.sync(Wanted{&c,nullptr,nullptr,nullptr},ops);
    if (ops.detached!=std::vector<int32_t>{0,1} || r.slots[2].controller || r.slots[2].handle!=-1) return 4;
    // A refusal is not retried for the same member, but is for the next one.
    ops.accept=false;
    r.sync(Wanted{&c,&a,nullptr,nullptr},ops);
    r.sync(Wanted{&c,&a,nullptr,nullptr},ops);
    if (r.slots[1].controller || r.slots[1].refused!=&a || ops.attached.size()!=3) return 5;
    ops.accept=true;
    r.sync(Wanted{&c,&b,nullptr,nullptr},ops);
    if (r.slots[1].controller!=&b || r.slots[1].refused) return 6;
    // Clearing releases every handle once and empties the roster.
    r.clear(ops);
    if (!r.empty() || ops.detached!=std::vector<int32_t>{0,1,2,3} || ops.freed.size()!=4) return 7;
    r.clear(ops);
    if (ops.detached.size()!=4) return 8;
    // After a clear, the same members attach again.
    r.sync(Wanted{&c,nullptr,nullptr,nullptr},ops);
    if (r.slots[0].handle!=4) return 9;
    return wetness();
}
