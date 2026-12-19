#pragma once
#include "script/scripts.h"
#include <algorithm>
#include <cstring>

namespace ef::audit {
using Selector=std::array<u32,3>;

// Deterministic input windows. Each logical instance has a different root
// and its own two pose ranges. Reversing their order moves all three together.
struct SceneInput {
    View constants,matrices;
    static View storage(size_t size) {
        View v{std::make_shared<Data>()};
        v.data->stride=16;
        v.data->bytes=std::make_shared<Bytes>(size);
        return v;
    }
    SceneInput(u32 group,bool reverse):constants(storage(65536)),matrices(storage(262144)) {
        auto cb=constants.write();
        auto bones=matrices.write();
        for (u32 i=0;i<2;++i) {
            const auto who=reverse?1-i:i;
            const float root[]={1,0,0,0,0,1,0,0,0,0,1,0,float(group*16+who*4+1),1,2,1};
            const u32 lanes[]={1536+who*6144,4096+who*6144};
            const auto start=i*InstanceWindow::size;
            std::memcpy(cb.data()+start,root,sizeof(root));
            std::memcpy(cb.data()+start+80,lanes,sizeof(lanes));
            for (auto lane:lanes) for (u32 row=0;row<2400;++row) {
                const float xyz[4]={float(row%3==0),float(row%3==1),float(row%3==2),float(who)/4};
                std::memcpy(bones.data()+16*(lane+row),xyz,sizeof(xyz));
            }
        }
    }

    Input make(Scripts &vm,u32 outputs,u32 instances,uint64_t pass) const {
        Input in{};
        in.width=3840;in.height=2160;
        in.instances=instances;
        in.posePass=pass;
        in.vsSize[2]=4091;
        in.outputs=outputs;
        in.depth=true;
        in.targetWidth=outputs?3840:-1;
        in.targetHeight=outputs?2160:-1;
        if (outputs==3 || outputs==31) {
            const bool shadow=outputs==31;
            in.materials={4,shadow?-1:6,1};
            if (shadow) in.discardSlot=7;
            else in.rainSlot=7;
            in.pixelViews=8;
            in.pixelFilter=vm.material_filter(shadow);
        }
        in.resolve=[this](std::string_view name)->View {
            if (name=="vs-cb2" || name=="ps-cb2") {
                View v=constants;
                v.original=DrawSlots::source_slot(name=="vs-cb2"?DrawSlots::VertexConstants:DrawSlots::PixelConstants,2);
                return v;
            }
            if (name=="vs-t0") {
                View v=matrices;
                v.original=DrawSlots::source_slot(DrawSlots::VertexViews,0);
                return v;
            }
            return {};
        };
        return in;
    }
};

struct SceneGroup {
    std::vector<Selector> draws;
    // --vertices[=16|24|40]: a separate, stable game VB0 window for each selector,
    // as each native mesh has its own buffer in the game. 40 bytes is the
    // layout of CPU-posed parts such as brows.
    std::vector<View> vertices;
    SceneInput regular,reversed;
    void add_vertices(u32 stride) {
        for (const auto &[hash,count,first]:draws) {
            View v{std::make_shared<Data>(),0,0,0};
            v.data->stride=stride;
            v.data->bytes=std::make_shared<Bytes>(size_t(4096)*stride);
            auto bytes=v.write();
            for (size_t i=0;i<bytes.size()/4;++i) {
                const float x=float((i*2654435761u+hash)%1000)/1000;
                std::memcpy(bytes.data()+4*i,&x,4);
            }
            v.data->bufferSerial=hash;v.data->bindingLength=bytes.size();
            v.data->identify_game_view(hash,0,bytes.size());
            v.length=bytes.size();
            vertices.push_back(std::move(v));
        }
    }
    SceneGroup(const std::filesystem::path &path,u32 index):regular(index,false),reversed(index,true) {
        auto program=ef::load(path);
        for (const auto &[hash,list]:program.pending)
            for (const auto &item:list) draws.push_back({hash,item.count,item.first.value_or(0)});
        std::sort(draws.begin(),draws.end());
        draws.erase(std::unique(draws.begin(),draws.end()),draws.end());
    }
};
} // namespace ef::audit
