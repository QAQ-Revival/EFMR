#include "script/scripts.h"
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

using namespace ef;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed line "<<__LINE__<<" "<<#x<<" "<<vm.diagnostics(3)<<"\n";return 1;}}while(0)

namespace {
View buffer(size_t size) {
    auto data=std::make_shared<Data>();
    data->stride=16;
    data->bytes=std::make_shared<Bytes>(size);
    return {std::move(data)};
}
void put(View &v,size_t offset,auto value) {
    std::memcpy(v.write().data()+offset,&value,sizeof(value));
}
template<class T> T get(const View &v,size_t offset) {
    T value{};
    if (offset+sizeof(value)<=v.read().size()) std::memcpy(&value,v.read().data()+offset,sizeof(value));
    return value;
}
}

int main() {
    const auto dir=std::filesystem::path("weighted-rig-case/Mods");
    std::filesystem::create_directories(dir);
    auto manifest=[&](bool enabled) {
        std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,skeleton,pose-status"
            <<(enabled?",weighted-bones":"")<<"\nentry=actor.ini\n";
    };
    auto table=[&](const char *name,std::vector<float> values) {
        std::ofstream(dir/name,std::ios::binary).write(reinterpret_cast<const char *>(values.data()),values.size()*4);
    };
    table("near.buf",{2,.25f,.75f, 0,1,0});
    table("far.buf",{1,0,1, 2,1,0});
    std::ofstream(dir/"actor.efvk")<<R"ini(namespace=Rig
[ResourceNear]
type=Buffer
format=R32_FLOAT
filename=near.buf
[ResourceFar]
type=Buffer
format=R32_FLOAT
filename=far.buf
[NativeSkeletonActor]
bones=3
instances=2
mesh_scale=2
weighted=0,0,2,2,ResourceNear
weighted=1,1,2,2,ResourceFar
weighted=2,1,bind
[TextureOverridePose]
hash=aa000001
match_index_count=6
handling=skip
$part=first_index
$lod=($part>0)
$scale=0.5
if index_count==6 && first_vertex==1
    $scale=1
endif
skeleton=NativeSkeletonActor,$part,$lod,first_instance,1,vs-cb2,vs-t0,$scale
$mask=skeleton.pose_mask
vs-t0=ref skeleton.palette
vs-cb2=ref skeleton.config
drawindexed=6,0,0
)ini";
    Scripts vm;
    const auto canLoad=[&] {
        vm.load(dir);
        return vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks && !vm.stats().invalid;
    };
    manifest(false);
    CHECK(!canLoad());
    manifest(true);
    table("near.buf",{0,1,0});
    CHECK(!canLoad());
    table("near.buf",{2,.25f,.75f, 0,1,0});
    CHECK(canLoad() && vm.stats().features.weightedBones);
    View cfg=buffer(512),bones=buffer(1557*16);
    for (u32 i=0;i<6;++i) for (u32 j=0;j<12;++j)
        put(bones,1539*16+i*48+j*4,float(10+100*i+j));
    Input in{0xaa000001,6,0,2};
    in.resolve=[&](std::string_view name)->View {
        if (name=="vs-cb2") return cfg;
        if (name=="vs-t0" && (in.first!=2 || in.sharedPoseConfigs)) return bones;
        return {};
    };
    auto draw=[&](u32 part,u32 slot,u32 current,u32 history) {
        in.first=part;in.start=slot;
        put(cfg,256+80,current);put(cfg,256+84,history);
        return vm.execute(in);
    };
    auto palette=[](const Output &o) {return o.draws.at(0).slots.get(DrawSlots::VertexViews,0);};
    auto config=[](const Output &o) {return o.draws.at(0).slots.get(DrawSlots::VertexConstants,2);};
    const auto near=draw(0,1,1536,0);
    CHECK(near.skip && !near.failed && near.draws.size()==1 && vm.value("$\\rig\\mask")==1);
    CHECK(get<u32>(config(near),80)==1551 && get<u32>(config(near),84)==0);
    constexpr u32 base=1554*16;
    CHECK(get<float>(palette(near),base)==10 && get<float>(palette(near),base+96)==85);
    CHECK(get<float>(palette(near),base+108)==44); // translation uses body scale only
    const auto far=draw(1,1,1536,1545);
    CHECK(far.skip && !far.failed && get<u32>(config(far),84)==1560);
    CHECK(get<float>(palette(far),base+48)==110 && get<float>(palette(near),base+48)==0);
    CHECK(get<float>(palette(far),base+96)==85 && get<float>(palette(far),base+144+96)==310);
    const auto history=draw(0,1,0,1545);
    CHECK(!history.failed && get<float>(palette(history),base+144+96)==385 && vm.value("$\\rig\\mask")==3);
    const auto bound=draw(2,1,1536,1545);
    CHECK(!bound.failed && palette(bound).data==palette(history).data && get<u32>(config(bound),80)==1551);
    CHECK(get<float>(palette(bound),1536*16)==0);
    // A bind-only component supplies its own unscaled direction rows,
    // even though all skinning data comes from previous suppliers.
    in.sharedPoseConfigs=1u<<2;
    put(cfg,256+76,16u);
    put(bones,1536*16,17.f);put(bones,1545*16,27.f);
    const auto face=draw(2,1,1536,1545);
    CHECK(face.skip && face.draws.size()==1);
    for (u32 side=0;side<2;++side) {
        const auto at=size_t(get<u32>(config(face),80+side*4))*16;
        CHECK(at+48+144<=palette(face).size());
        CHECK(get<float>(palette(face),at)==(side?27.f:17.f));
        CHECK(!memcmp(palette(face).read().data()+at+48,palette(bound).read().data()+base+144*side,144));
    }
    in.sharedPoseConfigs=0;
    put(cfg,256+76,0u);
    const auto other=draw(1,0,1536,1545);
    CHECK(get<float>(palette(other),1536*16+96)==10 && get<float>(palette(other),base+96)==85);
    CHECK(get<float>(palette(bound),1536*16+96)==0);
    vm.present();
    in.base=1;
    CHECK(draw(0,1,1536,1549).failed); // invalid second source must leave both lanes alone
    in.base=0;
    CHECK(palette(draw(2,1,1536,1545)).data==palette(other).data);
    CHECK(get<float>(palette(draw(1,1,1536,1545)),base+96)==10);
    CHECK(get<float>(palette(draw(0,1,1536,1545)),base+96)==85);
    in.base=1;
    CHECK(draw(0,1,1536,1545).failed); // no mixing of scales after the first successful write
    in.base=0;
    const auto absent=draw(3,1,1536,1545);
    CHECK(absent.failed && absent.draws.empty() && !absent.skip);
    CHECK(absent.reason.find("part=3 lod=1 record=1")!=std::string::npos);
    CHECK(absent.reason.find("declaredLods=none")!=std::string::npos);
    table("near.buf",{2,.25f,.75f, 2,1,0});
    CHECK(canLoad() && draw(0,1,1536,1545).failed);
    std::cout<<"Weighted palette: two slots, lane order, moving targets and snapshot checks passed\n";
}
