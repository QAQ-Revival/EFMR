#include "identity.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace ef::rig {
namespace {
using Cell=std::array<std::int32_t,3>;
using u32=std::uint32_t;
using u64=std::uint64_t;
static_assert(IdentityPool::limit<=64); // one bit per nearest candidate

bool quantize(const Observation &value,float cellSize,Cell &cell) {
    if (!value.position) return false;
    for (size_t i=0;i<cell.size();++i) {
        const float n=std::floor((*value.position)[i]/cellSize);
        if (!(n>=-2147483648.f && n<2147483648.f)) return false;
        cell[i]=static_cast<std::int32_t>(n);
    }
    return true;
}

// Same Chebyshev distance as the script pool, but keep full signed cells:
// distant positions must not alias just because the packed 12/8/12 bits wrap.
u32 distance(const Cell &a,const Cell &b) {
    u32 largest=0;
    for (size_t i=0;i<a.size();++i) {
        auto delta=std::int64_t(a[i])-b[i];
        largest=std::max(largest,u32(delta<0?-delta:delta));
    }
    return largest;
}

struct Match {
    Cell cell;
    u32 slot;
    u64 nearest;
    bool valid,conflict;
};

void locate(const IdentityConfig &config,const auto &tracks,u64 active,u64 frame,std::span<const Observation> input,
            u32 radius,std::span<Match> matches,bool lookup) {
    // Resolve against the same pre-draw snapshot. A single-pass update would
    // let an earlier observation move the centre or consume another's slot.
    for (size_t i=0;i<input.size();++i) {
        auto &m=matches[i];
        m={{},IdentityPool::limit,0,false,false};
        if (!lookup && config.wide && (!input[i].component || *input[i].component>=config.component_bits())) continue;
        if (!quantize(input[i],config.cellSize,m.cell)) continue;
        m.valid=true;
        u32 best=UINT32_MAX;
        for (auto bits=active;bits;bits&=bits-1) {
            const u32 j=std::countr_zero(bits);
            const auto &t=tracks[j];
            if (lookup && frame-t.last>config.expiryFrames) continue;
            const auto d=distance(m.cell,t.cell);
            if (d>radius) continue;
            if (d<best) {
                best=d;
                m.nearest=u64{1}<<j;
                m.slot=j;
            } else if (d==best) m.nearest|=u64{1}<<j;
        }
        m.conflict=(m.nearest&(m.nearest-1))!=0;
        for (size_t j=0;j<i;++j) {
            auto &prior=matches[j];
            if (!prior.valid) continue;
            if ((m.nearest&prior.nearest) ||
                (!m.nearest && !prior.nearest && distance(m.cell,prior.cell)<=radius))
                prior.conflict=m.conflict=true;
        }
    }
}
}

bool IdentityPool::lookup(u64 frame,std::span<const Observation> input,
                          std::span<Identity> output,float frameScale) const noexcept {
    using enum IdentityReason;
    std::fill(output.begin(),output.end(),Identity{});
    const auto scaled=std::ceil(float(config.radius)*frameScale);
    if (!configured || frame<lastFrame || input.size()!=output.size() || input.size()>config.slot_limit() ||
        !(scaled>0 && scaled<4294967296.f)) return false;
    std::array<Match,limit> matches;
    locate(config,tracks,active,frame,input,u32(scaled),matches,true);
    for (size_t i=0;i<input.size();++i) {
        const auto &m=matches[i];
        if (!m.valid || !input[i].owner) continue;
        if (m.conflict) {output[i].reason=Ambiguous;continue;}
        if (m.slot==limit) continue;
        const auto &t=tracks[m.slot];
        if (t.owner!=*input[i].owner) {output[i].reason=OwnerConflict;continue;}
        if (t.confirmed) output[i]={m.slot,Reused,t.generation};
    }
    return true;
}

bool IdentityPool::reset(IdentityConfig next) noexcept {
    tracks={};
    active=lastFrame=0;
    config=next;
    configured=config.slots && config.slots<=config.slot_limit() &&
        config.minComponents && config.minComponents<=config.component_bits() &&
        config.cellSize>0 && std::isfinite(config.cellSize) && config.radius>0;
    return configured;
}

bool IdentityPool::resolve(u64 frame,std::span<const Observation> input,
                           std::span<Identity> output,float frameScale) noexcept {
    using enum IdentityReason;
    std::fill(output.begin(),output.end(),Identity{});
    const auto scaled=std::ceil(float(config.radius)*frameScale);
    if (!configured || input.size()!=output.size() || input.size()>config.slot_limit() ||
        !(scaled>0 && scaled<4294967296.f)) return false;
    if (frame<lastFrame) {
        for (auto &result:output) result.reason=StaleFrame;
        return false;
    }
    const auto radius=u32(scaled);
    // Only the frame clock can expire tracks. Lookups may peek ahead
    // without advancing that clock or changing the live set.
    if (frame!=lastFrame) {
        for (auto bits=active;bits;bits&=bits-1) {
            const u32 i=std::countr_zero(bits);
            if (frame-tracks[i].last>config.expiryFrames) active&=~(u64{1}<<i);
        }
        lastFrame=frame;
    }

    std::array<Match,limit> matches;
    locate(config,tracks,active,frame,input,radius,matches,false);

    u32 pending=0;
    for (size_t i=0;i<input.size();++i) {
        auto &m=matches[i];
        const auto &in=input[i];
        if (!m.valid || !in.owner || !in.component || *in.component==UINT32_MAX) continue;
        if (m.conflict) {output[i].reason=Ambiguous;continue;}
        if (m.slot!=limit && tracks[m.slot].owner!=*in.owner) {
            output[i].reason=OwnerConflict;
            continue;
        }
        output[i].reason=Pending;
        if (m.slot==limit) ++pending;
    }

    auto vacant=(UINT64_MAX>>(64-config.slots))&~active;
    if (pending && pending>u32(std::popcount(vacant))) vacant=0;
    for (size_t i=0;i<input.size();++i) {
        auto &result=output[i];
        if (result.reason!=Pending) continue;
        auto &m=matches[i];
        const auto &in=input[i];
        if (m.slot==limit) {
            // Never replace a live occupant. If not all new claims fit,
            // selecting an arbitrary prefix would make order significant.
            if (!vacant) {result.reason=Full;continue;}
            m.slot=std::countr_zero(vacant);
            vacant&=vacant-1;
            active|=u64{1}<<m.slot;
            auto &fresh=tracks[m.slot];
            if (fresh.generation) result.reason=Expired;
            fresh={};
            fresh.first=fresh.last=frame;
            fresh.generation=++serial;
            fresh.owner=*in.owner;
        }
        auto &t=tracks[m.slot];
        t.cell=m.cell;
        if (config.refreshOnRead) t.last=frame;
        result.generation=t.generation;
        if (t.confirmed) {
            result.slot=m.slot;
            result.reason=Reused;
            continue;
        }
        const auto bit=u64{1}<<(config.wide?*in.component:(*in.component&15u));
        if (t.timedOut) {
            // A shadow-only part can keep the track alive indefinitely.
            // A newly visible part starts a fresh evidence window. Never
            // promote it using old bits, or during the first frame.
            if (t.components&bit) {result.reason=TimedOut;continue;}
            t.timedOut=false;
            t.components=0;
            t.first=frame;
        }
        if (!(t.components&bit)) {
            t.components|=bit;
            t.last=frame;
        }
        const auto age=frame-t.first;
        if (!age) continue;
        if (u32(std::popcount(t.components))>=config.minComponents) {
            t.confirmed=true;
            t.last=frame;
            result.slot=m.slot;
            result.reason=Confirmed;
        } else if (age>=config.timeoutFrames) {
            t.timedOut=true;
            t.last=frame;
            result.reason=TimedOut;
        }
    }
    return true;
}
}
