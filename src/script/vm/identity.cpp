#include "machine.h"
#include <algorithm>

namespace ef::script {
namespace {
bool same_window(const View &v,const View &original,uint64_t revision) {
    if (!v.data || v.data->image || v.data->revision!=revision || v.original!=original.original ||
        v.offset!=original.offset || v.length!=original.length || v.viewFormat!=original.viewFormat) return false;
    if (v.data==original.data) return true;
    // Vulkan resolves a new Data wrapper for each read of a live descriptor.
    // Only the full buffer generation and byte window can establish equality.
    return v.data->bufferSerial && v.data->bufferSerial==original.data->bufferSerial &&
           v.data->bindingOffset==original.data->bindingOffset &&
           v.data->bindingLength==original.data->bindingLength;
}

bool overlaps(const View &a,const View &b) {
    if (a.data==b.data || (a.data->bytes && a.data->bytes==b.data->bytes)) return true;
    if (!a.data->bufferSerial || a.data->bufferSerial!=b.data->bufferSerial) return false;
    auto &x=*a.data,&y=*b.data;
    if (!x.bindingLength || !y.bindingLength) return true;
    return x.bindingOffset<=y.bindingOffset?y.bindingOffset-x.bindingOffset<x.bindingLength:
                                         x.bindingOffset-y.bindingOffset<y.bindingLength;
}
}

// A callback may read its original VS slot directly or through a true
// reference. A copied resource or a different window is not that slot.
View Machine::identity_source(const Address &a,const std::optional<RoutedInstance> &claim,bool inlinePose) {
    if (!claim) return source(a);
    if (a.offset || a.last) return {};
    const auto &route=*claim;
    const auto &name=program.symbols[a.name].name;
    if (inlinePose) {
        // A constant palette describes one actor. Its four header rows
        // are not the instance record from which the router got ownership.
        if (input->instances!=1 || route.ordinal || !input->resolve ||
            program.symbols[route.config].name!="vs-cb2" || !name.starts_with("vs-cb")) return {};
        const auto id=indexed_slot(a.name,a.index);
        const auto &binding=program.symbols[id].name;
        if (binding!="vs-cb3" && binding!="vs-cb4") return {};
        const auto original=input->resolve(binding);
        if (!original.data || original.data->image || overlaps(route.original,original)) return {};
        const auto expected=DrawSlots::source_slot(DrawSlots::VertexConstants,binding.back()-'0');
        if (original.original>=0 && original.original!=expected) return {};
        const auto active=view(id);
        return same_window(active,original,original.data->revision)?active:View{};
    }
    if (name.starts_with("vs-cb")) {
        if (indexed_slot(a.name,a.index)!=route.config) return {};
        return view(route.config);
    }
    if (!name.starts_with("resource") || a.index || route.original.original<0) return {};
    return source(a);
}

// Root positions of a whole batch. A single full record also serves the
// config import later in this draw, so read all of it at once.
bool Machine::read_records(const View &view,std::span<rig::Observation> records) {
    if (!view.data || view.data->image || records.empty()) return false;
    constexpr size_t stride=InstanceWindow::size,at=12*sizeof(float),row=4*sizeof(float);
    std::span<const unsigned char> bytes;
    if (records.size()==1) bytes=record_bytes(view);
    if (bytes.empty()) bytes=view.read();
    const auto last=(records.size()-1)*stride+at;
    if (bytes.size()<last+3*sizeof(float)) return false;
    for (size_t i=0;i<records.size();++i) {
        // A whole row is one load. Three floats would take two round trips.
        std::array<float,4> value{};
        const auto pos=i*stride+at;
        copy_mapped(value.data(),bytes.data()+pos,std::min(row,bytes.size()-pos));
        records[i].position={value[0],value[1],value[2]};
    }
    return true;
}

// Single-instance draws need only one observation and one result. Both
// sizes still resolve the entire draw against the same pre-draw snapshot.
template<size_t Capacity>
static std::optional<u32> identify_batch(Machine &vm,Machine::IdentityState &state,Id id,
                                         const rig::Input &event,const View &positions) {
    const auto count=vm.input->instances;
    std::array<rig::Observation,Capacity> observations{};
    std::array<rig::Identity,Capacity> results{};
    if (!vm.read_records(positions,std::span(observations).first(count))) return {};
    for (u32 i=0;i<count;++i) {
        observations[i].component=event.component;
        observations[i].owner=id;
    }
    if (!state.pool.resolve(vm.frameNo,std::span(observations).first(count),
                            std::span(results).first(count),vm.frameScale)) return {};
    // Never emit only the known half of an instanced game draw. A single
    // ambiguous or pending actor leaves the batch on the original path.
    bool complete=true,ambiguous=false;
    for (u32 i=0;i<count;++i) {
        auto &item=results[i];
        if (!item.slot) {
            complete=false;
            if (item.reason==rig::IdentityReason::Ambiguous || item.reason==rig::IdentityReason::OwnerConflict)
                ambiguous=true;
        }
    }
    if (ambiguous) ++vm.program.stats.identityAmbiguous;
    if (!complete) return {};
    // A snapshot contains the whole palette. Clear all recycled slots
    // before the first draw of the batch can pin any old pose.
    for (u32 i=0;i<count;++i) {
        const auto &item=results[i];
        auto &generation=state.generations[*item.slot];
        if (generation && generation!=item.generation) {
            if (auto rig=vm.rigs.find(id);rig!=vm.rigs.end()) rig->second.clear_slot(*item.slot);
            ++vm.program.stats.identityRecycled;
        }
        generation=item.generation;
    }
    return results[event.drawIndex].slot;
}

std::optional<u32> Machine::identify(const SkeletonImport &op,const rig::Input &event) {
    const auto id=op.layout;
    const auto &layout=program.skeletons.at(id);
    const auto count=input->instances;
    if (!layout.identification || !count || count>layout.identification->slot_limit() || event.drawIndex>=count ||
        (event.source==rig::Source::Constant && count!=1)) return {};
    if (event.component<layout.parts.size()) {
        if (event.lod>=layout.parts[event.component].maps.size()) return {};
    } else if (!op.identityOnly || event.component>=layout.identityLods.size() ||
               event.lod>=layout.identityLods[event.component]) return {};
    // An inline palette can have its own 64-byte header. Read world positions
    // from the original instance view without changing the palette source.
    const auto &claim=op.confirmed?queriedInstance:routedInstance;
    if (op.confirmed) {
        if (!claim || routedInstance || claim->layout!=id || claim->ordinal!=event.drawIndex) return {};
        // An intervening command can change a neighbour's position, the
        // descriptor window or the track. Recheck without observing actors.
        const auto live=lookup_instance(id,claim->config,claim->ordinal);
        if (!live || live->slot!=claim->slot || live->generation!=claim->generation ||
            live->position!=claim->position || !same_window(live->original,claim->original,claim->revision)) return {};
    }
    const auto separate=op.identityConfig.name?identity_source(op.identityConfig,claim):View{};
    const auto &positions=op.identityConfig.name?separate:event.config;
    if (!positions.data || positions.data->image) return {};
    if (claim) {
        const auto &route=*claim;
        auto it=identities.find(id);
        const bool inlinePose=event.source==rig::Source::Constant && op.identityConfig.name;
        if (route.layout!=id || event.drawIndex!=route.ordinal || it==identities.end() ||
            it->second.generations[route.slot]!=route.generation ||
            !event.config.data || (!inlinePose && !same_window(event.config,route.original,route.revision)) ||
            !same_window(positions,route.original,route.revision)) return {};
        constexpr size_t position=12*sizeof(float);
        std::array<float,3> root{};
        auto bytes=record_bytes(positions,route.ordinal);
        auto at=position;
        if (bytes.empty()) {
            bytes=positions.read();
            at+=route.ordinal*InstanceWindow::size;
        }
        if (bytes.size()<at+sizeof(root)) return {};
        copy_mapped(root.data(),bytes.data()+at,sizeof(root));
        if (root!=route.position) return {};
        // Ownership was proved for this record. Do not resolve the batch
        // again, add evidence, move a track or refresh its lifetime.
        return route.slot;
    }
    if (positions.read().size()<(count-1)*InstanceWindow::size+15*sizeof(float)) return {};
    auto [entry,created]=identities.try_emplace(id);
    auto &state=entry->second;
    if (created && !state.pool.reset(*layout.identification)) throw Fault{"invalid identity pool"};
    // Use the original root position before any height or pose replacement.
    // The owner is the namespace-qualified layout, never the draw order.
    if (count==1) return identify_batch<1>(*this,state,id,event,positions);
    return identify_batch<rig::IdentityPool::limit>(*this,state,id,event,positions);
}
} // namespace ef::script
