#include "game/squad_slots.h"
#include <cmath>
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

// A named setter, with a packed readback like the material controller.
struct Material {
    uint32_t word=0x76543210;
    unsigned writes{};
    void change(Kind k,uint8_t value) {
        word=(word&~(0xffu<<(8*k)))|(uint32_t(value)<<(8*k));
    }
    WetResult apply(WetState &state,const Wetness &want,unsigned available=allChannels) {
        std::optional<uint32_t> read=word;
        return state.apply(want,available,read,[&](Kind k,float value) {
            ++writes;
            change(k,uint8_t(value*255.f+0.5f));
            return word;
        });
    }
};

int wetness() {
    if (!known_channel(Rain,8,8,8) || !known_channel(Wet,16,16,8) ||
        !known_channel(WetGlobal,24,24,8) || !known_channel(Snow,32,32,8) ||
        known_channel(WetGlobal,24,16,8) || known_channel(Wet,16,16,0)) return 20;
    constexpr uint32_t initial=0x76543210;
    if (intensity(initial,Rain)!=0x10 || intensity(initial,Wet)!=0x32 ||
        intensity(initial,WetGlobal)!=0x54 || intensity(initial,Snow)!=0x76) return 21;
    // Every combination, including forced zero and all-off. With a missing
    // global channel, the original three must still work independently.
    for (auto available:{allChannels,allChannels&~channel(WetGlobal)}) {
        for (unsigned mask=0;mask<=allChannels;++mask) {
            WetState state;
            Material m;
            Wetness target{{0,1,0.5f,0.25f}};
            for (unsigned k=0;k<KindCount;++k) if (!(mask&channel(Kind(k)))) target.value[k]=-1;
            const auto set=m.apply(state,target,available);
            if (target.mask()!=mask || set.matched!=(mask&available) || set.written!=set.matched ||
                set.unavailable!=(mask&~available) || state.owned()!=set.matched) return 22;
            const auto writes=m.writes;
            const auto again=m.apply(state,target,available);
            if (m.writes!=writes || again.drift || again.written || again.matched!=set.matched) return 23;
            const auto release=m.apply(state,{},available);
            if (release.restored!=set.matched || m.word!=initial || m.writes!=2*writes || state.owned()) return 24;
        }
    }
    WetState state;
    Material m;
    const Wetness first{{1,0,1,-1}};
    m.apply(state,first);
    // A change to one owned byte is the new baseline. An unowned byte can
    // change at the same time without triggering a rewrite.
    m.change(Wet,42);
    m.change(Snow,77);
    const auto drift=m.apply(state,first);
    if (drift.drift!=channel(Wet) || drift.written!=channel(Wet) || m.writes!=4) return 25;
    // Change the rain strength and release just wet. Its last external
    // value returns, while the global channel remains owned.
    const auto partial=m.apply(state,Wetness{{0.25f,-1,1,-1}});
    if (partial.restored!=channel(Wet) || partial.written!=channel(Rain) || intensity(m.word,Wet)!=42 ||
        intensity(m.word,WetGlobal)!=255 || intensity(m.word,Snow)!=77) return 26;
    m.change(WetGlobal,7);
    const auto release=m.apply(state,{});
    if (release.kept!=channel(WetGlobal) || release.restored!=channel(Rain) || m.word!=0x4d072a10 || m.writes!=7) return 27;

    // While a channel is held, the game's writes carry the override. The last
    // value it wanted comes back on release, without a drift in between.
    {
        WetState held;
        Material g;
        const Wetness rain{{1,-1,-1,-1}};
        if (held.hold(Rain,0.5f)) return 35;
        g.apply(held,rain);
        for (float value:{0.f,0.4f,1.f,0.2f}) {
            const auto stands=held.hold(Rain,value);
            if (!stands || *stands!=1 || held.hold(Wet,value)) return 36;
        }
        const auto again=g.apply(held,rain);
        if (again.drift || again.written || again.matched!=channel(Rain) || g.writes!=1) return 37;
        const auto back=g.apply(held,{});
        if (back.restored!=channel(Rain) || intensity(g.word,Rain)!=51 || held.hold(Rain,0)) return 38;
        // The game already has the override's value: held all the same.
        g.change(Rain,255);
        g.apply(held,rain);
        if (g.writes!=2 || held.owned() || !held.hold(Rain,0) || !held.owned()) return 39;
        g.apply(held,{});
        if (intensity(g.word,Rain)) return 40;
        if (unorm(-1)!=0 || unorm(NAN)!=0 || unorm(2)!=255 || unorm(0.5f)!=128) return 41;
    }

    // An unavailable read must never cause a blind write. A broken setter
    // is isolated and does not keep trying the same channel.
    std::optional<uint32_t> read;
    unsigned calls{};
    auto broken=[&](Kind,float)->std::optional<uint32_t> {++calls;return {};};
    Wetness global{{-1,-1,1,-1}};
    if (state.apply(global,allChannels,read,broken).unavailable!=channel(WetGlobal) || calls) return 28;
    read=m.word;
    if (state.apply(global,allChannels,read,broken).unavailable!=channel(WetGlobal) || calls!=1) return 29;
    if (m.apply(state,first).matched!=(channel(Rain)|channel(Wet)) || state.owned()!=(channel(Rain)|channel(Wet))) return 30;
    read.reset();
    if (state.apply({},allChannels,read,broken).unavailable!=(channel(Rain)|channel(Wet)) || calls!=1) return 31;
    state={};
    read=initial;
    auto wrong=[&](Kind,float){return initial^0xffu;};
    if (state.apply(global,allChannels,read,wrong).unavailable!=channel(WetGlobal) || state.owned() || read) return 32;

    // Reordering two members moves their baselines without a release. A
    // rebuilt controller of the same helper cannot inherit its old baseline.
    WetTeam team;
    team.slots[0]={1,11};
    team.slots[2]={2,22};
    Material a,b;
    b.word=0x04030201;
    a.apply(team.slots[0].state,global);
    b.apply(team.slots[2].state,global);
    unsigned released{};
    auto leave=[&](WetMember &old) {++released;(old.helper==1?a:b).apply(old.state,{});};
    team.sync([](const WetMember &old,size_t i){return (i==0 && old.helper==2) || (i==3 && old.helper==1);},leave);
    if (released || team.slots[0].state.records[WetGlobal].original!=3 ||
        team.slots[3].state.records[WetGlobal].original!=0x54 || a.writes!=1 || b.writes!=1) return 33;
    team.sync([](const WetMember &old,size_t i){return i==0 && old.helper==2 && old.perDraw==23;},leave);
    if (released!=2 || !team.empty() || a.word!=initial || b.word!=0x04030201) return 34;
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
