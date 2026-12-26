#include "machine.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace ef::script {
View &Machine::pool_item(Id id,int n) {
    // A keyed read miss can still resolve to the declared resource template.
    auto &items=program.pools[id].resources;
    if (!items.contains(n) && program.declarations.contains(id) && program.declarations[id].array) {
        init_view(id);
        items[n]=std::move(program.symbols[id].resource);
    }
    return items[n];
}

static u32 cell_distance(u32 a,u32 b) {
    auto distance=[&](u32 shift,u32 mask){
        const auto d=u32(std::abs(int((a>>shift)&mask)-int((b>>shift)&mask)));
        return std::min(d,mask+1-d);
    };
    return std::max({distance(20,4095),distance(12,255),distance(0,4095)});
}

Pool &Machine::pool_state(Id id) {
    auto &pool=program.pools[id];
    if (pool.capacity<0) {
        // A capacity expression may query another pool's capacity.
        if (pool.capacity==-2) throw Fault{"recursive pool size"};
        pool.capacity=-2;
        try {pool.capacity=pool.sizeExpr?std::max(1,integer(eval(pool.sizeExpr))):0;}
        catch (...) {pool.capacity=-1;throw;}
        if (pool.radiusExpr) pool.radius=std::max(1,integer(eval(pool.radiusExpr)));
        if (pool.expireExpr) pool.expiry=u32(integer(eval(pool.expireExpr)));
        if (pool.refreshExpr) pool.refresh=eval(pool.refreshExpr)!=0;
        if (pool.resetExpr) pool.reset=eval(pool.resetExpr)!=0;
        if (pool.allocateExpr) pool.allocate=eval(pool.allocateExpr)!=0;
        if (pool.initialExpr) pool.initial=eval(pool.initialExpr);
    }
    if (pool.expiry!=UINT32_MAX && pool.checked!=frameNo) {
        pool.checked=frameNo;
        for (size_t i=0;i<pool.objects.size();++i) {
            auto &entry=pool.objects[i];
            if (!entry.used || frameNo-entry.frame<=pool.expiry) continue;
            entry.used=false;
            if (pool.reset) {
                pool.values.erase(int(i));pool.resources.erase(int(i));
            }
        }
    }
    return pool;
}

int Machine::pool_index(Id id,float value,bool assign) {
    auto &pool=pool_state(id);
    if (pool.mode==Pool::Ring) {
        auto n=integer(value);
        if (!pool.capacity) return n;
        n%=pool.capacity;
        if (n<0) n+=pool.capacity;
        if (pool.expiry!=UINT32_MAX && (assign || pool.refresh)) {
            if (size_t(n)>=pool.objects.size()) pool.objects.resize(size_t(n)+1);
            pool.objects[n]={0,frameNo,true};
        }
        return n;
    }
    // FIFO and spatial identifiers carry bits, not numeric array indices.
    // A script can save several positions and look them up in any order.
    const u32 key=std::bit_cast<u32>(value);
    const auto capacity=size_t(std::max(1,pool.capacity));
    size_t best=SIZE_MAX,empty=SIZE_MAX;
    u32 closest=UINT32_MAX;
    for (size_t i=0;i<pool.objects.size();++i) {
        auto &entry=pool.objects[i];
        if (!entry.used) {if (empty==SIZE_MAX) empty=i;continue;}
        if (entry.key==key) {best=i;closest=0;break;}
        if (pool.mode!=Pool::Spatial) continue;
        const auto d=cell_distance(key,entry.key);
        if (d<closest) {closest=d;best=i;}
    }
    if (best==SIZE_MAX || closest>std::ceil(pool.radius*frameScale)) {
        if (!assign && !pool.allocate) return -1;
        if (empty!=SIZE_MAX) best=empty;
        else if (pool.objects.size()<capacity) {
            best=pool.objects.size();
            pool.objects.emplace_back();
        } else {
            best=pool.next;
            if (pool.mode==Pool::Fifo && pool.expiry!=UINT32_MAX)
                for (size_t i=0;i<capacity;++i) if (pool.objects[i].frame<pool.objects[best].frame) best=i;
            pool.next=(best+1)%capacity;
            pool.values.erase(int(best));pool.resources.erase(int(best));
        }
    }
    auto &entry=pool.objects[best];
    if (!entry.used || assign || pool.refresh) entry.frame=frameNo;
    entry.key=key;entry.used=true;
    return int(best);
}
} // namespace ef::script
