#include "machine.h"

namespace ef::script {
// Slot and pool ranges have inclusive endpoints. Region(offset, size)
// describes bytes within one resource and is handled by select_region.
Machine::Range Machine::resolve_range(const Address &a) {
    const auto id=target(a.name);
    const auto &name=program.symbols[id].name;
    const bool pool=name.starts_with("pool");
    int limit=range_limit(name);
    if (pool) {
        const auto &state=pool_state(id);
        if (state.mode!=Pool::Ring) throw Fault{"range needs a numeric pool"};
        limit=state.capacity;
    }
    if (limit<=0) return {};
    if (a.last==allElements) return {id,0,u32(limit),pool};
    const float lo=eval(a.index),hi=eval(a.last);
    if (!(lo<=hi && lo>=-2147483648.f && hi<2147483648.f)) return {};
    const int first=int(lo),last=int(hi);
    const auto count=int64_t(last)-first+1;
    if (count>limit || (!pool && (lo<0 || hi>=limit))) return {};
    return {id,first,u32(count),pool};
}

View &Machine::range_view(const Range &r,u32 i) {
    const auto index=r.first+int(i);
    if (r.pool) return pool_item(r.name,pool_index(r.name,float(index)));
    return view(program.element(r.name,index));
}

// An unreadable source later in a batch must not leave earlier replacements
// in the pool for the next draw. Record only the ring elements being written.
int Machine::write_element(Id id,int index,bool scalar) {
    auto &pool=program.pools.at(id);
    index%=pool.capacity;
    if (index<0) index+=pool.capacity;
    if (out) {
        auto &undo=savedElements.emplace_back(SavedElement{&pool,index,scalar});
        if (size_t(index)<pool.objects.size()) undo.expiry=pool.objects[index];
        if (scalar) {
            auto it=pool.values.find(index);
            if (it!=pool.values.end()) {undo.present=true;undo.value=it->second;}
        } else {
            auto it=pool.resources.find(index);
            if (it!=pool.resources.end()) {undo.present=true;undo.resource=it->second;}
        }
    }
    return pool_index(id,float(index),true);
}

void Machine::finish_ranges(bool failed) {
    if (failed) for (auto it=savedElements.rbegin();it!=savedElements.rend();++it) {
        auto &pool=*it->pool;
        if (size_t(it->index)<pool.objects.size()) pool.objects[it->index]=it->expiry;
        if (it->scalar) {
            if (it->present) pool.values[it->index]=it->value;
            else pool.values.erase(it->index);
        } else {
            if (it->present) pool.resources[it->index]=std::move(it->resource);
            else pool.resources.erase(it->index);
        }
    }
    savedElements.clear();
}

void Machine::bind_range(const Transfer &transfer) {
    const auto dst=resolve_range(transfer.to);
    if (!dst.count) return;
    const bool ranged=transfer.from.last!=0;
    const auto src=ranged?resolve_range(transfer.from):Range{};
    if (ranged && src.count!=dst.count) return;
    if (budget<dst.count) throw Fault{"command limit"};
    budget-=dst.count;
    // Capture donors before changing any destination. A wrapped, overlapping
    // pool assignment can overwrite unread elements in either loop direction.
    std::vector<View> sources;
    View common;
    if (ranged) {
        sources.reserve(src.count);
        for (u32 i=0;i<src.count;++i) sources.push_back(range_view(src,i));
    } else common=source(transfer.from);
    auto single=transfer;
    single.to={dst.name};
    for (u32 i=0;i<dst.count;++i) {
        const auto &value=ranged?sources[i]:common;
        if (!value && transfer.unlessNull) continue;
        const int index=dst.first+int(i);
        if (dst.pool) assign(single,value,write_element(dst.name,index,false));
        else {
            single.to.name=program.element(dst.name,index);
            assign(single,value);
        }
    }
}

void Machine::fill_pool(Id id,float value) {
    auto dst=resolve_range({id,0,0,0,allElements});
    if (!dst.pool || !dst.count) return;
    if (budget<dst.count) throw Fault{"command limit"};
    budget-=dst.count;
    auto &pool=program.pools.at(dst.name);
    for (u32 i=0;i<dst.count;++i) pool.values[write_element(dst.name,int(i),true)]=value;
}
} // namespace ef::script
