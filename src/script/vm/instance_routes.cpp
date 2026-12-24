#include "machine.h"
#include "script/redirect.h"
#include <algorithm>
#include <cmath>

namespace ef::script {
void Machine::lookup_records(Id layout,std::span<rig::Observation> records,std::span<rig::Identity> result) const {
    const auto pool=identities.find(layout);
    if (pool==identities.end()) return;
    for (auto &record:records) record.owner=layout;
    const auto &state=pool->second;
    if (!state.pool.lookup(frameNo,records,result,frameScale)) return;
    for (auto &item:result) if (item.slot && state.generations[*item.slot]!=item.generation)
        item={};
}

std::optional<Machine::RoutedInstance> Machine::lookup_instance(Id layout,Id config,u32 ordinal) {
    const auto count=input->instances;
    if (!config || !input->resolve || ordinal>=count || count>rig::IdentityPool::limit) return {};
    const auto original=input->resolve(program.symbols[config].name);
    std::array<rig::Observation,rig::IdentityPool::limit> positions{};
    auto observations=std::span(positions).first(count);
    if (!read_records(original,observations)) return {};
    std::array<rig::Identity,rig::IdentityPool::limit> result{};
    lookup_records(layout,observations,std::span(result).first(count));
    const auto &item=result[ordinal];
    if (!item.slot) return {};
    return RoutedInstance{layout,config,ordinal,*item.slot,item.generation,original.data->revision,
                          original,*positions[ordinal].position};
}

void Machine::query_identity(Id id) {
    const auto &q=program.identityQueries.at(id);
    if (!input || !out) throw Fault{"identity query outside a draw"};
    const auto config=indexed_slot(q.config.name,q.config.index);
    if (q.callback) {
        if (!collectingRoutes || drawing || input->vertices) throw Fault{"invalid actor route scope"};
        if (config && input->instances && input->instances<=rig::IdentityPool::limit) {
            const auto same=[&](const Route &r){return r.query==id && r.config==config;};
            if (std::none_of(routes.begin(),routes.end(),same)) routes.push_back({id,config});
        }
        return;
    }

    const auto record=eval(q.record);
    queriedInstance.reset();
    if (record>=0 && record<input->instances && std::trunc(record)==record)
        queriedInstance=lookup_instance(q.layout,config,u32(record));
    set(q.slot,queriedInstance?float(queriedInstance->slot):-1.f);
}

void Machine::resolve_routes() {
    // Existing explicit legacy draws take precedence during migration.
    if (out->skip || !out->draws.empty() || aborted) return;
    const auto count=input->instances;
    if (!count || count>rig::IdentityPool::limit || count-1>UINT32_MAX-input->start ||
        !materialStack.empty() || !snapshots.empty() ||
        (input->redirect && (!input->redirect->privateOnly || !input->redirect->commands.empty()))) return;
    // Every layout must decide ownership from the same incoming window,
    // even if another participant already changed its script bindings.
    if (!input->resolve || routes.empty()) return;
    const auto sourceId=routes.front().config;
    const auto original=input->resolve(program.symbols[sourceId].name);
    std::array<rig::Observation,rig::IdentityPool::limit> positions{};
    auto observations=std::span(positions).first(count);
    if (!read_records(original,observations)) return;
    const auto revision=original.data->revision;
    struct Claim {const IdentityQuery *actor{};u32 slot{};uint64_t generation{};bool conflict{},handled{};};
    std::array<Claim,rig::IdentityPool::limit> claims{};
    for (auto [id,config]:routes) {
        if (config!=sourceId) return;
        const auto &q=program.identityQueries[id];
        std::array<rig::Identity,rig::IdentityPool::limit> records{};
        lookup_records(q.layout,observations,std::span(records).first(count));
        for (u32 i=0;i<count;++i) {
            const auto &item=records[i];
            auto &claim=claims[i];
            if (item.reason==rig::IdentityReason::Ambiguous || item.reason==rig::IdentityReason::OwnerConflict)
                claim.conflict=true;
            if (!item.slot) continue;
            if (claim.actor && (claim.actor->layout!=q.layout || claim.actor->callback!=q.callback ||
                                claim.slot!=*item.slot || claim.generation!=item.generation)) claim.conflict=true;
            else {claim.actor=&q;claim.slot=*item.slot;claim.generation=item.generation;}
        }
    }
    if (std::none_of(claims.begin(),claims.begin()+count,[](const auto &c){return c.actor && !c.conflict;})) return;

    // The callback owns one record. Isolate its bindings from the other
    // actors and the caller's post commands. Ordinary script variables and
    // named resources still participate in the enclosing draw transaction.
    auto originalSlots=std::make_unique<Slots>(std::move(slots));
    auto originalCompute=std::make_unique<Compute>(std::move(cs));
    auto originalTargets=std::move(targets);
    auto originalMaterial=std::move(native);
    auto originalPose=std::tuple{poseSlot,poseLayout,pose,palette,poseConfig,poseSource,rollingPose,poseScale};
    bool handled=false;
    for (u32 i=0;i<count;++i) {
        auto &claim=claims[i];
        if (!claim.actor || claim.conflict) continue;
        const auto &q=*claim.actor;
        if (target(q.callback)!=q.callback) throw Fault{"aliased actor callback"};
        slots.clear();targets={};native.reset();
        poseSlot.reset();poseLayout=none;pose={};palette={};poseConfig={};poseSource={};
        cs={};cs.params=originalCompute->params;
        const auto before=out->draws.size();
        out->skip=false;
        const float oldRecord=read(q.record),oldSlot=read(q.slot);
        set(q.record,float(i));set(q.slot,float(claim.slot));
        routedInstance=RoutedInstance{q.layout,sourceId,i,claim.slot,claim.generation,revision,original,*positions[i].position};
        run(q.callback);
        if (aborted) throw KeepOriginal{};
        if (auto post=program.lists.at(q.callback).post) run(post);
        routedInstance.reset();
        set(q.record,oldRecord);set(q.slot,oldSlot);
        if (aborted || !materialStack.empty() || !snapshots.empty()) throw KeepOriginal{};
        claim.handled=out->skip || out->draws.size()!=before;
        handled|=claim.handled;
    }
    slots=std::move(*originalSlots);targets=std::move(originalTargets);
    cs=std::move(*originalCompute);native=std::move(originalMaterial);
    std::tie(poseSlot,poseLayout,pose,palette,poseConfig,poseSource,rollingPose,poseScale)=std::move(originalPose);
    out->skip=handled;
    if (!handled) return;

    // Attach a single untouched original per unclaimed record, before all
    // replacements. The incoming instance base is distinct from the ordinal.
    const auto first=out->draws.size();
    const Slots untouched{};
    const Draw draw{input->count,input->first,input->base};
    for (u32 i=0;i<count;++i) if (!claims[i].handled) {
        if (out->draws.size()>=1024) throw Fault{"draw count"};
        out->draws.emplace_back(untouched,draw,1,input->start+i);
    }
    std::rotate(out->draws.begin(),out->draws.begin()+first,out->draws.end());
}
} // namespace ef::script
