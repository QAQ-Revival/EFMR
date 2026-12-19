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
    return 0;
}
