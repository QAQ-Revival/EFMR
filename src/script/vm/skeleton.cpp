#include "machine.h"
#include "efmi/core_kernels.h"
#include <cmath>
#include <cstring>
#include <sstream>

namespace ef::script {
float Machine::pose_status(SV field,std::optional<u32> component) const {
    if (!input || !poseLayout) throw Fault{"missing native pose selection"};
    auto result=pose;
    if (component) {
        auto it=rigs.find(poseLayout);
        result=poseSlot && it!=rigs.end()?it->second.selected(frameNo,*poseSlot,*component):rig::Selection{};
    }
    if (field=="skeleton.pose_mask") return float(result.mask());
    const auto lod=field=="skeleton.current_lod"?result.currentLod:result.historyLod;
    return lod==UINT32_MAX?-1.f:float(lod);
}

void Machine::import_skeleton(Id command) {
    if (!input) throw Fault{"skeleton outside a draw"};
    const auto &op=program.imports.at(command);
    poseLayout=op.layout;
    if (op.observe) {
        // Hidden geometry may still contribute transforms. Never expose a
        // previous instance when the current actor is not yet identifiable.
        if (!out) throw Fault{"skeleton observation outside a draw"};
        out->skip=true;
        poseSlot.reset();
        palette={};poseConfig={};poseSource={};pose={};
    }
    auto checked=[](float v) {
        if (std::signbit(v) || !(v<4294967296.f && std::trunc(v)==v)) throw Fault{"unresolved skeleton selector"};
        return u32(v);
    };
    auto index=[&](Id expr) {return checked(eval(expr));};
    rig::Input event;
    event.frame=frameNo;
    event.component=index(op.component);
    event.lod=index(op.lod);
    if (op.slot) {
        const auto slot=eval(op.slot);
        if (op.observe && (slot==-1 || (slot==0 && std::signbit(slot)))) return;
        event.slot=checked(slot);
        if (op.observe && *event.slot>=program.skeletons.at(op.layout).instances) return;
    }
    event.drawIndex=index(op.instance);
    event.scale=eval(op.scale);
    event.source=(op.matrices.name || op.identityOnly)?rig::Source::Rolling:rig::Source::Constant;
    const bool inlinePose=event.source==rig::Source::Constant && op.identityConfig.name;
    const auto &claim=op.confirmed?queriedInstance:routedInstance;
    event.config=op.slot?source(op.config):identity_source(op.config,claim,inlinePose);
    if (!op.slot) {
        event.slot=identify(op,event);
        if (!event.slot) {
            if (op.observe) return;
            ++program.stats.identityOriginal;
            throw KeepOriginal{};
        }
    }
    if (op.matrices.name) event.matrices=source(op.matrices);
    poseSlot=event.slot;
    if (op.identityOnly) {
        // A rigid part can use its actor's outfit without a matrix stream.
        // It must not see the pose of a previous actor in this same draw.
        palette={};poseConfig={};poseSource={};pose={};
        return;
    }
    auto it=rigs.find(op.layout);
    if (it==rigs.end()) {
        auto decl=program.skeletons.find(op.layout);
        if (decl==program.skeletons.end()) throw Fault{"missing skeleton layout"};
        const auto &definition=decl->second;
        rig::Layout layout{definition.bones,definition.instances};
        layout.meshScale=definition.meshScale.value_or(1.f);
        for (const auto &[key,t]:definition.weights) {
            const auto source=t.resource?view(t.resource):View{};
            if (t.resource && !source.data) throw Fault{"missing weight table"};
            layout.weights.push_back({key.first,key.second,t.rows,t.columns,source});
        }
        for (auto &part:definition.parts) {
            rig::Component component{part.offset,part.bones};
            for (auto map:part.maps) {
                auto remap=map?view(map):View{};
                if (map && !remap.data) throw Fault{"unavailable skeleton remap"};
                component.remaps.push_back(std::move(remap));
            }
            for (auto id:part.corrections) {
                auto correction=id?view(id):View{};
                if (id && !correction.data) throw Fault{"unavailable bind correction"};
                component.corrections.push_back(std::move(correction));
            }
            layout.components.push_back(std::move(component));
        }
        rig::Skeleton rig;
        if (!rig.reset(std::move(layout))) throw Fault{"invalid skeleton layout"};
        it=rigs.emplace(op.layout,std::move(rig)).first;
    }
    pose=it->second.update(event);
    if (pose.status==rig::Status::Fallback) {
        ++program.stats.skeletonFallbacks;
        if (op.observe) return;
        const auto &layout=program.skeletons.at(op.layout);
        if (out && (pose.shortSource || !layout.weights.empty())) {
            // Preserve the aggregate fault code while identifying the
            // unsampled draw. No transform, account or position data.
            const auto prior=it->second.selected(frameNo,*poseSlot,event.component);
            const auto rolling=event.source==rig::Source::Rolling;
            std::ostringstream detail;
            detail<<"skeleton "<<pose.reason<<" ib="<<std::hex<<input->hash<<std::dec
                  <<" first="<<input->first<<" count="<<input->count<<" part="<<event.component
                  <<" lod="<<event.lod<<" record="<<event.drawIndex<<" instances="<<input->instances
                  <<" source="<<(rolling?"rolling":"inline")<<" configBytes="<<event.config.size()
                  <<" sourceRows="<<(rolling?event.matrices:event.config).size()/16;
            if (layout.weights.empty()) {
                const auto &part=layout.parts.at(event.component);
                detail<<" bones="<<part.bones<<" mapped="<<bool(part.maps.at(event.lod))
                      <<" short="<<pose.shortSource<<" prior="<<prior.mask()
                      <<" sameScale="<<prior.scaled(prior.mask(),event.scale);
            } else {
                const auto &maps=layout.weights;
                if (auto found=maps.find({event.component,event.lod});found!=maps.end())
                    detail<<" weightedRows="<<found->second.rows<<" columns="<<found->second.columns;
                else {
                    auto first=maps.lower_bound({event.component,0});
                    detail<<" declaredLods=";
                    unsigned count=0;
                    while (first!=maps.end() && first->first.first==event.component && count<8) {
                        if (count++) detail<<',';
                        detail<<first++->first.second;
                    }
                    if (!count) detail<<"none";
                }
            }
            out->reason=detail.str();
        }
        throw Fault{"skeleton "+std::string(pose.reason)};
    }
    if (pose.shortSource) ++program.stats.poseKeeps;
    if (pose.status==rig::Status::Reused) ++program.stats.skeletonReuses;
    else ++program.stats.skeletonImports;
    poseScale=event.scale;
    if (pose.written && !waiting.empty()) publish_pose(event.component,it->second);
    if (op.observe) return;
    palette=it->second.record();
    poseConfig={};
    poseSource=event.config.record();
    rollingPose=event.source==rig::Source::Rolling;
    if (input->sharedPoseConfigs) poseMatrices=event.matrices;
    if (rollingPose) {
        const auto offset=size_t(event.drawIndex)*InstanceWindow::size;
        const auto size=poseSource.size();
        if (offset>=size) throw Fault{"native instance range"};
        poseSource.offset+=offset;
        poseSource.length=std::min(size-offset,InstanceWindow::size);
    }
}

View &Machine::skeleton_config() {
    if (poseConfig) return poseConfig;
    // A rolling instance references the shared palette. A constant-buffer
    // instance carries four rows of header and its current pose inline.
    const auto rows=pose.historyRow-pose.currentRow;
    const auto size=rollingPose?InstanceWindow::size:(size_t(rows)+4)*16;
    if (size>65536) throw Fault{"skeleton exceeds constant buffer"};
    auto data=std::make_shared<Data>();
    data->stride=16;
    data->bytes=std::make_shared<Bytes>(size);
    if (!rollingPose) {
        auto values=palette.read();
        if (values.size()<size_t(pose.historyRow)*16) throw Fault{"short native palette"};
        std::memcpy(data->bytes->data()+64,values.data()+size_t(pose.currentRow)*16,rows*16);
    }
    Compute compute;
    compute.cb[0]=poseSource;
    compute.uav[0]={std::move(data)};
    compute.groups={1,1,1};
    // Rolling source offsets point three rows before the first matrix.
    compute.params[0]=float(pose.currentRow-3);
    compute.params[3]=float(rows);
    if (!core_dispatch(rollingPose?CoreKernel::ConfigRolling:CoreKernel::ConfigConstant,compute))
        throw Fault{"invalid native instance config"};
    poseConfig=std::move(compute.uav[0]);
    if (rollingPose && input->sharedPoseConfigs)
        rollingDraws.remember(poseSource,poseMatrices,poseConfig,palette,pose);
    return poseConfig;
}
} // namespace ef::script
