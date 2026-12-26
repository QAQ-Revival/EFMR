#include "script/scripts.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed at "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}} while(0)
namespace {
using Point=std::array<float,4>;
// One 256-byte instance record per 16 rows.
View records(u32 count) {
    View v{std::make_shared<Data>()};
    v.data->stride=16;
    v.data->bytes=std::make_shared<Bytes>(count*256);
    return v;
}
void put(const View &v,size_t record,size_t row,Point p) {
    std::memcpy(v.write().data()+record*256+row*16,p.data(),16);
}
Point get(const View &v,size_t record,size_t row) {
    Point p{};
    if (v.data && v.read().size()>=record*256+row*16+16)
        std::memcpy(p.data(),v.read().data()+record*256+row*16,16);
    return p;
}
// Identity bases for both poses, recognisable flags and colour rows.
void record(const View &v,size_t i,Point root,Point previous) {
    for (size_t r:{0u,6u}) {
        put(v,i,r,{1,0,0,0});put(v,i,r+1,{0,1,0,0});put(v,i,r+2,{0,0,1,0});
    }
    put(v,i,3,root);put(v,i,9,previous);
    u32 flags[4]{7,8,9,0xffffffcfu};
    Point bits;
    std::memcpy(bits.data(),flags,16);
    put(v,i,4,bits);
    put(v,i,5,{float(i),2,3,4});
    put(v,i,13,{.25f,.5f,.75f,1});
}
bool same(const View &a,size_t i,const View &b,size_t j) {
    return std::memcmp(a.read().data()+i*256,b.read().data()+j*256,256)==0;
}
bool same_row(const View &a,const View &b,size_t i,size_t row) {
    return std::memcmp(a.read().data()+i*256+row*16,b.read().data()+i*256+row*16,16)==0;
}
bool near(Point a,Point b) {
    for (size_t i=0;i<4;++i) if (std::abs(a[i]-b[i])>1e-5f) return false;
    return true;
}
float weight(float h,float inner,float outer) {
    float t=(h-inner)/(outer-inner);
    t=t>0?(t<1?t:1):0;
    return 1-t*t*(3-2*t);
}
}

int main() {
    auto mods=fs::path("follow-case/Mods"),dir=mods/"Follow";
    fs::create_directories(dir);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,follow-scale\nentry=follow.ini\n";
    std::ofstream(dir/"follow.efvk")<<R"(
namespace=Follow
[Constants]
global $key=-1
global $scale=1
global $owner=-1
global $rin=1
global $rout=3
global $dy=3
global $slot=2
global $moved=-1
global $effects=0
global $plain=0
[ResourceFollowed]

[CommandListAnchor]
follow_anchor=$key,vs-cb2,$scale

[TextureOverrideAnchor]
hash=80000001
match_index_count=3
$key=0
$scale=1.2
run=CommandListAnchor
[TextureOverrideUnscaled]
hash=80000007
match_index_count=3
$key=0
$scale=1
run=CommandListAnchor
[TextureOverrideNeighbour]
hash=80000006
match_index_count=3
$key=8
$scale=1
run=CommandListAnchor

[CommandListDraw]
follow=ResourceFollowed,vs-cb[$slot],$owner,$rin,$rout,$dy,$moved
if $moved > 0
    handling=skip
    vs-cb[$slot]=ref ResourceFollowed
    drawindexedinstanced=from_caller
endif

[TextureOverrideGated]
hash=80000008
match_index_count=63
match_instance_count=<=256
match_first_instance=0
condition=follow_scale
$owner=-1
run=CommandListDraw
[TextureOverrideGatedSharedCount]
hash=80000009
match_index_count=3
condition=follow_scale
$owner=-1
run=CommandListDraw
[TextureOverrideProp]
hash=80000002
match_index_count=3
$owner=-1
run=CommandListDraw
[TextureOverrideOwnProp]
hash=80000005
match_index_count=3
$owner=0
run=CommandListDraw
[TextureOverrideOtherProp]
hash=80000004
match_index_count=3
$owner=1
run=CommandListDraw
[TextureOverrideTaken]
hash=80000003
match_index_count=3
handling=skip

[ShaderOverrideFx]
hash=1111222233334444
allow_duplicate_hash=true
only_when=follow_scale
post $effects=$effects+1
post $owner=-1
post run=CommandListDraw
[ShaderOverridePlain]
hash=5555666677778888
post $plain=$plain+1
)";
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && vm.stats().features.followScale && !vm.stats().invalid);
    CHECK(vm.stats().shaderOverrides==2 && !vm.stats().shaderConflicts);
    const uint64_t fx=0x1111222233334444ULL,plain=0x5555666677778888ULL;
    auto gated=vm.shader_overrides(fx,0),mixed=vm.shader_overrides(fx,plain);
    CHECK(gated && gated->scaledOnly && !gated->skipOnly && mixed && !mixed->scaledOnly);

    // Nothing is scaled yet: gated hooks are skipped, others still run.
    CHECK(!vm.follow_active());
    CHECK(!vm.wants_draw(63,0,0) && !vm.interested(0x80000008,63,0));
    CHECK(vm.wants_draw(3,0,0) && vm.interested(0x80000001,3,0));
    CHECK(!vm.interested(0x80000009,3,0));
    Input effect{0,3};
    effect.overrides=mixed.get();
    auto result=vm.execute(effect);
    CHECK(!result.failed && result.draws.empty() && !result.skip);
    CHECK(vm.value("$\\follow\\effects")==0 && vm.value("$\\follow\\plain")==1);

    auto anchor=records(1),neighbour=records(1),window=records(4);
    record(anchor,0,{10,0,20,1},{9.9f,0,20,1});
    record(neighbour,0,{12.5f,0,20,1},{12.5f,0,20,1});
    record(window,0,{10.5f,1,20,1},{10.4f,1,20,1});
    record(window,1,{12.2f,1,20,1},{12.2f,1,20,1});
    record(window,2,{30,0,0,1},{30,0,0,1});
    record(window,3,{10,0,20,1},{10,0,20,1});
    auto bind=[](Input &in,View v){in.resolve=[v](std::string_view n){return n=="vs-cb2"?v:View{};};};
    Input owner{0x80000001,3};
    bind(owner,anchor);
    CHECK(!vm.execute(owner).failed && vm.follow_active());

    CHECK(vm.wants_draw(63,0,0) && vm.interested(0x80000008,63,0));
    CHECK(vm.interested(0x80000009,3,0));
    CHECK(!vm.wants_draw(DrawArgs{63,0,0,1,1}) && !vm.wants_draw(DrawArgs{63,0,0,257,0}));
    Input prop{0x80000002,3};
    prop.instances=3;
    bind(prop,window);
    result=vm.execute(prop);
    CHECK(!result.failed && result.skip && result.draws.size()==1 && vm.value("$\\follow\\moved")==2);
    CHECK(result.draws.front().instances==3 && result.draws.front().start==0);
    const auto moved=result.draws.front().slots.get(DrawSlots::VertexConstants,2);
    CHECK(moved.size()==3*256);
    CHECK(near(get(moved,0,0),{1.2f,0,0,0}) && near(get(moved,0,8),{0,0,1.2f,0}));
    CHECK(near(get(moved,0,3),{10.6f,1.2f,20,1}) && near(get(moved,0,9),{10.5f,1.2f,20,1}));
    const float s=1+weight(2.2f,1,3)*.2f;
    CHECK(s>1 && s<1.2f);
    CHECK(near(get(moved,1,1),{0,s,0,0}) && near(get(moved,1,3),{10+s*2.2f,s,20,1}));
    CHECK(same(moved,2,window,2));
    for (size_t r:{4u,5u,13u}) CHECK(same_row(moved,window,0,r) && same_row(moved,window,1,r));
    CHECK((get(window,0,3)==Point{10.5f,1,20,1}));

    // The same frame: a package's own props, another package and other entries.
    Input own=prop;own.hash=0x80000005;
    CHECK(vm.execute(own).draws.size()==1);
    Input other=prop;other.hash=0x80000004;
    result=vm.execute(other);
    CHECK(!result.failed && result.draws.empty() && !result.skip && vm.value("$\\follow\\moved")==0);
    Input taken=prop;taken.hash=0x80000003;taken.overrides=gated.get();
    result=vm.execute(taken);
    CHECK(!result.failed && result.skip && result.draws.empty() && vm.value("$\\follow\\moved")==0);
    CHECK(vm.value("$\\follow\\effects")==1);
    Input shifted=prop;shifted.start=1;
    result=vm.execute(shifted);
    CHECK(!result.failed && result.draws.empty() && !result.skip);
    effect.overrides=gated.get();effect.instances=3;
    bind(effect,window);
    result=vm.execute(effect);
    CHECK(result.draws.size()==1 && result.skip && vm.value("$\\follow\\effects")==2);

    // A record without a pose stays as the game wrote it; the others still move.
    put(window,1,3,{NAN,1,20,1});
    result=vm.execute(prop);
    CHECK(!result.failed && result.draws.size()==1 && vm.value("$\\follow\\moved")==1);
    const auto partial=result.draws.front().slots.get(DrawSlots::VertexConstants,2);
    CHECK(same(partial,1,window,1) && near(get(partial,0,3),{10.6f,1.2f,20,1}));
    record(window,1,{12.2f,1,20,1},{12.2f,1,20,1});
    // Faults keep the original draw.
    Input wide=prop;wide.instances=5;
    CHECK(vm.execute(wide).failed);
    Input crowded=prop;crowded.instances=257;
    CHECK(vm.execute(crowded).failed);

    // Next frame before the owner draws: extrapolate its root one frame ahead.
    vm.present();
    CHECK(vm.follow_active());
    result=vm.execute(prop);
    CHECK(result.draws.size()==1);
    const auto ahead=result.draws.front().slots.get(DrawSlots::VertexConstants,2);
    CHECK(near(get(ahead,0,3),{10.58f,1.2f,20,1}) && near(get(ahead,0,9),{10.48f,1.2f,20,1}));

    // Two frames without a scaled anchor switch everything off.
    vm.present();
    CHECK(!vm.follow_active());
    CHECK(vm.execute(prop).draws.empty() && vm.value("$\\follow\\moved")==0);
    Input unscaled=owner;unscaled.hash=0x80000007;
    vm.execute(unscaled);
    CHECK(!vm.follow_active() && vm.execute(prop).draws.empty());

    // An unscaled neighbour keeps the objects nearest to it.
    vm.present();
    vm.execute(owner);
    Input next=owner;next.hash=0x80000006;
    bind(next,neighbour);
    vm.execute(next);
    result=vm.execute(prop);
    CHECK(result.draws.size()==1 && vm.value("$\\follow\\moved")==1);
    const auto claimed=result.draws.front().slots.get(DrawSlots::VertexConstants,2);
    CHECK(same(claimed,1,window,1) && near(get(claimed,0,3),{10.6f,1.2f,20,1}));
    CHECK(vm.stats().dispatches==0);

    // Slots 0 and 8 have the same legacy key. Repeated shadow and colour
    // passes must not evict the second actor or change the first actor.
    vm.present();
    vm.present();
    CHECK(!vm.wants_draw(63,0,0));
    for (int pass=0;pass<12;++pass) vm.execute(owner);
    Input second=owner;
    bind(second,neighbour);
    vm.execute(second);
    result=vm.execute(own);
    CHECK(result.draws.size()==1 && vm.value("$\\follow\\moved")==2);
    const auto both=result.draws.front().slots.get(DrawSlots::VertexConstants,2);
    CHECK(near(get(both,0,3),{10.6f,1.2f,20,1}) && near(get(both,1,3),{12.14f,1.2f,20,1}));
    vm.present();
    CHECK(vm.wants_draw(63,0,0) && vm.execute(own).draws.size()==1);
    vm.present();
    CHECK(!vm.wants_draw(63,0,0));

    // A reload forgets every anchor. An undeclared capability rejects the package.
    vm.load(mods);
    CHECK(!vm.follow_active() && vm.execute(prop).draws.empty());
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures\nentry=follow.ini\n";
    vm.load(mods);
    CHECK(!vm.stats().nativeEntries);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,follow-scale\nentry=follow.ini\n";
    std::ofstream(dir/"follow.efvk")<<"[ShaderOverrideBad]\nhash=1111222233334444\nonly_when=menu\nhandling=skip\n";
    vm.load(mods);
    CHECK(!vm.stats().nativeEntries);
    std::cout<<"Follow anchors, scaling, gates, extrapolation and faults passed\n";
    return 0;
}
