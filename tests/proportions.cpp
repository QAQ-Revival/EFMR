#include "script/scripts.h"
#include <cstring>
#include <fstream>
#include <iostream>
using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed at "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}} while(0)
namespace {
using Point=std::array<float,4>;
View buffer(u32 size,u32 stride=16) {
    View v{std::make_shared<Data>()};
    v.data->stride=stride;
    v.data->bytes=std::make_shared<Bytes>(size*stride);
    return v;
}
void put(const View &v,size_t i,Point p) {
    std::memcpy(v.write().data()+i*v.data->stride,p.data(),16);
}
Point get(const View &v,size_t i) {
    Point p{};
    if (v.data && v.read().size()>=i*v.data->stride+16)
        std::memcpy(p.data(),v.read().data()+i*v.data->stride,16);
    return p;
}
}

// Several passes of one frame copy a mapped vertex window and deform it. The
// result has to match a private copy, whatever the script does in between.
static int shared_streams() {
    auto mods=fs::path("proportions-stream/Mods"),dir=mods/"Avatar";
    fs::create_directories(dir);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,proportions\nentry=avatar.ini\n";
    std::ofstream(dir/"avatar.efvk")<<R"(
[Constants]
global $edit=0
[ResourceInput]
[ResourceHead]
[ResourceOutput]
[TextureOverrideStream]
hash=80000001
handling=skip
ResourceInput=copy vb0->Region(0,INDEX_COUNT*40)
head=ResourceHead,ResourceInput,vs-t2,vs-cb2,vs-t0,1,2,0.5
if FIRST_INDEX==7
    ResourceHead->Region(0,16)=copy vs-cb2->Region(0,16)
endif
ResourceOutput=copy ResourceHead
vb0=ref ResourceOutput
vb1=ref ResourceInput
draw=from_caller
)";
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && !vm.stats().invalid);
    constexpr u32 count=600;
    auto config=buffer(32),bones=buffer(4),grid=buffer(12),mesh=buffer(count,40);
    put(bones,1,{0,-2,0,4});put(bones,2,{2,0,0,2});put(bones,3,{0,0,2,0});
    put(grid,0,{0,0,0,2});put(grid,1,{1,1,1,2});put(grid,2,{1,1,1,0});
    for (unsigned i=0;i<8;++i) put(grid,4+i,{float(i&1),float((i>>1)&1),float(i>>2),0});
    auto fill=[&](float x) {for (u32 i=0;i<count;++i) put(mesh,i,{x,1.25f,.75f,float(i)});};
    fill(1.5f);
    u32 stream=0;
    bool shareable=true;
    Input in{0x80000001};
    in.resolve=[&](std::string_view n) {
        if (n!="vb0") return n=="vs-cb2"?config:n=="vs-t0"?bones:n=="vs-t2"?grid:View{};
        // The game resolves to a new wrapper on every read.
        View v{std::make_shared<Data>(),0,mesh.size()};
        v.data->stride=40;v.data->bufferSerial=9+stream;v.data->bindingLength=mesh.size();
        v.data->gameMemory=shareable;
        v.data->mapped=[&]{return mesh.read();};
        return v;
    };
    auto draw=[&](u32 vertices,u32 first=0) {
        in.count=vertices;in.first=first;
        return vm.execute(in);
    };
    const auto position=[](const Output &out,u32 i){return get(out.draws.front().slots.vb[0],i);};
    const auto content=[](const Output &out,u32 slot){return out.draws.front().slots.vb[slot].data->content;};
    const auto a=draw(count),b=draw(count);
    CHECK(!a.failed && a.draws.size()==1 && !b.failed && b.draws.size()==1);
    CHECK((position(a,0)==Point{1.25f,1.375f,1.125f,0}) && (position(a,count-1)==Point{1.25f,1.375f,1.125f,count-1}));
    CHECK(content(a,0) && content(a,0)==content(b,0) && content(a,1)==content(b,1) && content(a,0)!=content(a,1));
    CHECK(a.draws.front().slots.vb[0].data->bytes==b.draws.front().slots.vb[0].data->bytes);
    CHECK(vm.stats().vertexReads==1 && vm.stats().vertexShared==2 && vm.stats().vertexBytes==count*40);
    // A shorter submesh of the same window reads nothing from the game.
    const auto part=draw(300);
    CHECK(vm.stats().vertexReads==2 && vm.stats().vertexBytes==count*40);
    CHECK((position(part,299)==Point{1.25f,1.375f,1.125f,299}) && content(part,0)!=content(a,0));
    // Writing to one result must not reach the others.
    put(config,0,{9,8,7,6});
    const auto edited=draw(count,7),after=draw(count);
    CHECK(!edited.failed && (position(edited,0)==Point{9,8,7,6}) && !content(edited,0));
    CHECK((position(after,0)==Point{1.25f,1.375f,1.125f,0}) && content(after,0)==content(a,0));
    // Another pose, buffer or frame, or a window that changed under us.
    put(bones,1,{0,-2,0,5});
    const auto posed=draw(count);
    CHECK(content(posed,0)!=content(a,0) && content(posed,1)==content(a,1));
    put(bones,1,{0,-2,0,4});
    stream=1;
    CHECK(content(draw(count),1)!=content(a,1));
    stream=0;
    fill(1.25f);
    const auto moved=draw(count);
    CHECK(content(moved,1)!=content(a,1) && position(moved,0)!=position(a,0));
    fill(1.5f);
    vm.present();
    const auto next=draw(count);
    CHECK(content(next,1)!=content(a,1) && content(next,0)!=content(a,0) && position(next,5)==position(a,5));
    // Bytes that belong to one recording are never shared.
    shareable=false;
    const auto reads=vm.stats().vertexReads;
    const auto own=draw(count);
    CHECK(!content(own,0) && !content(own,1) && position(own,5)==position(a,5) && vm.stats().vertexReads==reads);
    return 0;
}

int main() {
    if (const int failed=shared_streams()) return failed;
    auto mods=fs::path("proportions-case/Mods"),dir=mods/"Avatar";
    fs::create_directories(dir);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,proportions\nentry=avatar.ini\n";
    std::ofstream(dir/"avatar.efvk")<<R"(
[ResourceConfig]
[ResourceHead]
[TextureOverrideProportions]
hash=80000001
match_index_count=3
handling=skip
height=ResourceConfig,vs-cb2,1.5,2
head=ResourceHead,vb0,vs-t2,vs-cb2,vs-t0,1,2,0.5
vb0=ref ResourceHead
vs-cb2=ref ResourceConfig
draw=from_caller
)";
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && vm.stats().features.proportions && !vm.stats().invalid);
    auto config=buffer(32),bones=buffer(4),grid=buffer(12),mesh=buffer(4097,40);
    put(config,0,{1,2,3,4});put(config,6,{4,2,1,8});put(config,3,{100,200,300,400});
    put(config,16,{2,4,6,8});put(config,22,{8,4,2,9});
    put(bones,1,{0,-2,0,4});put(bones,2,{2,0,0,2});put(bones,3,{0,0,2,0});
    put(grid,0,{0,0,0,2});put(grid,1,{1,1,1,2});put(grid,2,{1,1,1,0});
    for (unsigned i=0;i<8;++i) put(grid,4+i,{float(i&1),float((i>>1)&1),float(i>>2),0});
    put(mesh,0,{1.5f,1.25f,.75f,33});put(mesh,4096,{1.5f,1.25f,.75f,42});
    Input in{0x80000001,3};
    in.resolve=[&](std::string_view n){return n=="vs-cb2"?config:n=="vs-t0"?bones:n=="vs-t2"?grid:n=="vb0"?mesh:View{};};
    auto result=vm.execute(in);
    CHECK(!result.failed && result.skip && result.draws.size()==1);
    const auto &slots=result.draws.front().slots;
    const auto &transformed=slots.get(DrawSlots::VertexConstants,2);
    CHECK((get(transformed,0)==Point{1.5f,3,4.5f,4}));
    CHECK((get(transformed,6)==Point{6,3,1.5f,8}));
    CHECK(get(transformed,3)==get(config,3));
    CHECK((get(transformed,16)==Point{3,6,9,8}));
    CHECK((get(transformed,22)==Point{12,6,3,9}));
    CHECK((get(slots.vb[0],0)==Point{1.25f,1.375f,1.125f,33}));
    CHECK((get(slots.vb[0],4096)==Point{1.25f,1.375f,1.125f,42}));
    CHECK((get(mesh,4096)==Point{1.5f,1.25f,.75f,42} && get(config,0)==Point{1,2,3,4}));
    grid.length=11*16;
    auto bad=vm.execute(in);
    CHECK(bad.failed && bad.draws.empty() && !bad.skip);
    CHECK((get(slots.vb[0],0)==Point{1.25f,1.375f,1.125f,33}));
    CHECK(vm.stats().dispatches==0);
    return 0;
}
