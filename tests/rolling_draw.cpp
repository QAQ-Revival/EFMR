#include "script/scripts.h"
#include <cstring>
#include <fstream>
#include <iostream>

using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do { if (!(x)) {std::cerr<<"Failed line "<<__LINE__<<" "<<#x<<" "<<vm.diagnostics(4)<<'\n';return 1;} } while(0)

static View view(size_t size,size_t offset=0) {
    View v{std::make_shared<Data>(),offset,size};
    v.data->stride=16;
    v.data->bytes=std::make_shared<Bytes>(offset+size);
    return v;
}
static void put(const View &v,size_t at,auto value) {
    std::memcpy(v.write().data()+at,&value,sizeof(value));
}
static u32 word(const View &v,size_t at) {
    u32 value;
    std::memcpy(&value,v.read().data()+at,4);
    return value;
}
static const View &config(const Packet &p) {return p.slots.get(DrawSlots::VertexConstants,2);}
static const View &bones(const Packet &p) {return p.slots.get(DrawSlots::VertexViews,0);}
static bool matches(const View &a,size_t start,const View &b,size_t from,size_t bytes) {
    return start+bytes<=a.read().size() && from+bytes<=b.read().size() &&
           !std::memcmp(a.read().data()+start,b.read().data()+from,bytes);
}

int main() {
    const auto mods=fs::path("rolling-draw-case/Mods");
    fs::create_directories(mods);
    std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,skeleton\nentry=actor.ini\n";
    std::ofstream(mods/"actor.efvk")<<R"(namespace=Rig
[NativeSkeletonBody]
bones=2
instances=2
component=0,2,identity
[TextureOverrideBoth]
hash=12345670
handling=skip
ResourceInput=ref vs-cb2
ResourceRows=ref vs-t0
$record=0
run=CommandListDraw
$record=1
run=CommandListDraw
[CommandListDraw]
skeleton=NativeSkeletonBody,0,0,$record,$record,ResourceInput,ResourceRows,0.5
$head=skeleton.current+3
$history=skeleton.history
vs-cb2=ref skeleton.config
vs-t0=ref skeleton.palette
vs-t1=ref skeleton.palette
drawindexed=9,0,0
drawindexed=3,9,0
[TextureOverrideOriginal]
hash=12345671
handling=skip
skeleton=NativeSkeletonBody,0,0,0,0,vs-cb2,vs-t0
vs-cb2=ref skeleton.config
drawindexed=9,0,0
)";
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && !vm.stats().invalid);
    auto cb=view(512,256),mat=view(1664*16,32);
    const u32 bases[]{1540,1564,1592,1620};
    for (u32 i=0;i<2;++i) {
        put(cb,i*256+76,0x190u);
        put(cb,i*256+80,bases[2*i]);
        put(cb,i*256+84,bases[2*i+1]);
        put(cb,i*256+244,100+i);
    }
    for (auto base:bases)
        for (u32 k=0;k<36;++k) put(mat,base*16+k*4,float(base*10+k));
    Input in{0x12345670,12,0,2};
    in.resolve=[&](std::string_view n) {return n=="vs-t0"?mat:n=="vs-cb2"?cb:View{};};
    auto plain=vm.execute(in);
    CHECK(plain.skip && !plain.failed && plain.draws.size()==4);
    CHECK(word(config(plain.draws[0]),80)==1533 && word(config(plain.draws[2]),80)==1545);
    CHECK(vm.value("$\\rig\\head")==1551 && vm.value("$\\rig\\history")==1554);
    CHECK(!matches(bones(plain.draws[0]),1533*16,mat,bases[0]*16,48));
    CHECK(!matches(bones(plain.draws[2]),1545*16,mat,bases[2]*16,48));
    // A repeated import may reuse the winning bones, but not a prior
    // instance's face direction or the preceding component's last bone.
    in.sharedPoseConfigs=1u<<2;
    auto lit=vm.execute(in);
    CHECK(lit.skip && !lit.failed && lit.draws.size()==4);
    CHECK(vm.stats().skeletonImports==2 && vm.stats().skeletonReuses==2);
    for (u32 i=0;i<2;++i) {
        const auto &p=lit.draws[i*2],&second=lit.draws[i*2+1];
        const auto &original=p.slots.get(DrawSlots::VertexViews,1);
        CHECK(original.data==bones(plain.draws[2]).data);
        CHECK(config(p).data==config(second).data && bones(p).data==bones(second).data);
        CHECK(matches(config(p),0,cb,256*i,80) && matches(config(p),88,cb,256*i+88,168));
        CHECK(matches(bones(p),0,original,0,1536*16));
        for (u32 side=0;side<2;++side) {
            const auto at=word(config(p),80+side*4);
            CHECK(at>=1536);
            CHECK(matches(bones(p),size_t(at)*16,mat,bases[2*i+side]*16,48));
            CHECK(matches(bones(p),(at+3ull)*16,original,(1536ull+12*i+side*6)*16,96));
            CHECK(word(cb,i*256+80+side*4)==bases[2*i+side]);
        }
    }
    CHECK(bones(lit.draws[0]).data!=bones(lit.draws[2]).data);
    CHECK(vm.value("$\\rig\\head")==1551 && vm.value("$\\rig\\history")==1554);
    const auto first=word(config(lit.draws[0]),80);
    const auto frozen=word(bones(lit.draws[0]),first*16);
    put(mat,bases[0]*16,8.f);
    put(cb,256+76,0u);
    put(cb,84,1u);
    auto next=vm.execute(in);
    CHECK(next.draws.size()==4 && word(config(next.draws[0]),84)==1);
    CHECK(word(bones(next.draws[0]),first*16)==word(mat,bases[0]*16));
    CHECK(word(bones(lit.draws[0]),first*16)==frozen);
    CHECK(bones(next.draws[2]).data==bones(plain.draws[2]).data);
    in.sharedPoseConfigs=1u<<1;
    auto wrong=vm.execute(in);
    CHECK(wrong.draws.size()==4 && bones(wrong.draws[0]).data==bones(plain.draws[2]).data);
    in.sharedPoseConfigs=1u<<2;
    in.hash=0x12345671;
    auto other=vm.execute(in);
    CHECK(other.draws.size()==1 && bones(other.draws[0]).data==mat.record().data);
    in.hash=0x12345670;
    put(cb,80,UINT32_MAX);
    auto absent=vm.execute(in);
    CHECK(!absent.skip && !absent.failed && absent.draws.empty());
    std::cout<<"Shared pose headers: both slots, both lanes, unchanged script snapshots and repeated draws passed\n";
}
