#include "script/scripts.h"
#include <cstring>
#include <fstream>
#include <iostream>

#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(5)<<"\n";return 1;}} while (0)

using namespace ef;
u32 value(const View &v) {
    auto data=v.read();
    u32 n{};
    if (data.size()>=4) std::memcpy(&n,data.data(),4);
    return n;
}

int main() {
    const std::filesystem::path dir="slot-ranges/Mods";
    std::filesystem::create_directories(dir);
    std::ofstream(dir/"range.ini")<<R"(namespace=range
[Constants]
global $start=4
global $seen=0
global $after=0
global $sum=0
[ResourceA]
type=Buffer
data=R32_UINT 11
[ResourceB]
type=Buffer
data=R32_UINT 22
[ResourceC]
type=Buffer
data=R32_UINT 33
[PoolRing]
pool_size=3
[PoolCopies]
pool_size=3
[TextureOverrideFetch]
hash=1234abcd
match_index_count=3
handling=skip
ps-t1=ref ResourceA
ps-t2=ref ResourceB
ps-t3=ref ResourceC
PoolRing[-1:1]=ref ps-t[1:3]
vs-t[$start:$start+2]=PoolRing[-1:1]
PoolCopies[0:2]=PoolRing[-1:1]
ps-cb[1:3]=ref PoolCopies[0:2]
drawindexed=3,0,0
PoolRing[0:2]=ref PoolRing[-1:1]
vs-t[4:6]=ref PoolRing[0:2]
ps-t[1:3]=null
PoolRing[0:2]=ref unless_null ps-t[1:3]
ps-t[4:6]=ref PoolRing[0:2]
clear=ps-cb[1:2]
drawindexed=3,0,0
PoolCopies[*]=ref ResourceB
vs-t[4:6]=ref PoolCopies[0:2]
vs-t[4:6]=ref PoolRing[1:2]
vs-t[5:4]=ref ResourceA
vs-t[4:128]=ref ResourceA
drawindexed=3,0,0
vs-t[4:6]=ref ResourceC
$PoolRing[*]=17
$sum=$PoolRing[-1]+$PoolRing[0]+$PoolRing[1]
drawindexed=3,0,0

[TextureOverrideChecker]
hash=1234abce
match_index_count=3
handling=skip
checktextureoverride=ps-t[1:3]
drawindexed=3,$seen,0

[TextureOverrideMark]
hash=abbaabba
$seen=$seen+1
post $after=$after+1

[TextureOverridePartial]
hash=1234abcf
match_index_count=3
handling=skip
if first_index==0
    $PoolRing[*]=4
    ps-t0=ref ResourceA
    PoolCopies[0:1]=copy ps-t[0:1]
else
    $sum=$PoolRing[0]+$PoolRing[1]+$PoolRing[2]
    vs-t[1:3]=ref PoolCopies[0:2]
    drawindexed=3,0,0
endif
[TextureOverrideSnapshots]
hash=1234abd0
match_index_count=3
handling=skip
if first_index==0
    vb15=ref ResourceC
    vs-cb15=ref ResourceA
    ps-t127=ref ResourceA
    ps-t63=ref ResourceB
    run=SnapshotInitialTextures
    ps-t64=ref ResourceC
    run=SnapshotInitialTextures
    ps-t127=null
    drawindexed=3,0,0
    run=RestoreInitialTextures
    drawindexed=3,0,0
    run=RestoreInitialTextures
    drawindexed=3,0,0
    ps-t127=null
    cs-u15=ref ResourceA
    cs-t127=ref ResourceB
else
    $compute_empty=cs-u15===null && cs-t127===null
    $active=ps-t127->size
    drawindexed=3,0,0
endif
[TextureOverrideEmptySnapshot]
hash=1234abd1
match_index_count=3
handling=skip
run=SnapshotInitialTextures
ps-t127=null
run=SnapshotInitialTextures
ps-t127=ref ResourceA
run=RestoreInitialTextures
$cleared=ps-t127->size
run=RestoreInitialTextures
$unresolved=ps-t127->size
drawindexed=3,0,0
)";
    Scripts vm;
    vm.load(dir);
    CHECK(!vm.stats().invalid);
    auto out=vm.execute({0x1234abcd,3});
    CHECK(out.skip && !out.failed && out.draws.size()==4);
    auto slot=[&](u32 i,DrawSlots::Stage stage,u32 offset) ->const View& {
        return out.draws[i].slots.get(stage,offset);
    };
    for (u32 i=0;i<3;++i) {
        const auto &original=slot(0,DrawSlots::VertexViews,i+4);
        const auto &copy=slot(0,DrawSlots::PixelConstants,i+1);
        CHECK(value(original)==11*(i+1) && value(copy)==value(original));
        CHECK(original.data!=copy.data);
        CHECK(value(slot(1,DrawSlots::VertexViews,i+4))==value(original));
        CHECK(value(slot(1,DrawSlots::PixelViews,i+4))==value(original));
        CHECK(value(slot(1,DrawSlots::PixelConstants,i+1))==(i==2?33:0));
        CHECK(value(slot(2,DrawSlots::VertexViews,i+4))==22);
        CHECK(value(slot(3,DrawSlots::VertexViews,i+4))==33);
    }
    CHECK(vm.value("$\\range\\sum")==51);
    Input in{0x1234abce,3};
    in.imageHashes[0]=in.imageHashes[1]=in.imageHashes[3]=in.imageHashes[4]=0xabbaabba;
    auto checked=vm.execute(in);
    CHECK(!checked.failed && checked.draws.size()==1 && checked.draws[0].draw.first==2);
    CHECK(vm.value("$\\range\\after")==2 && !vm.stats().errors);
    Input fail{0x1234abcf,3};
    fail.resolve=[](std::string_view name) {
        if (name!="ps-t1") return View{};
        View inaccessible{std::make_shared<Data>()};
        inaccessible.length=32;
        inaccessible.data->mapped=[] {return std::span<const unsigned char>{};};
        return inaccessible;
    };
    CHECK(vm.execute(fail).failed);
    fail.first=1;
    auto restored=vm.execute(fail);
    CHECK(!restored.failed && restored.draws.size()==1 && vm.value("$\\range\\sum")==51);
    for (u32 i=1;i<=3;++i) CHECK(value(restored.draws[0].slots.get(DrawSlots::VertexViews,i))==22);
    Input next{0x1234abd0,3};
    unsigned resolves=0;
    next.resolve=[&](std::string_view key)->View {
        ++resolves;
        if (key!="ps-t127") return {};
        return {std::make_shared<Data>(),0,73,319};
    };
    const auto nested=vm.execute(next);
    CHECK(nested.skip && !nested.failed && nested.draws.size()==3 && resolves==0);
    const auto &a=nested.draws[0].slots,&b=nested.draws[1].slots,&c=nested.draws[2].slots;
    CHECK(!a.get(DrawSlots::PixelViews,127) && value(a.get(DrawSlots::PixelViews,64))==33);
    CHECK(b.bindings.size()==4 && b.bindings[0].stage==DrawSlots::VertexConstants);
    CHECK(b.bindings[1].slot==63 && b.bindings[2].slot==64 && b.bindings[3].slot==127);
    CHECK(!c.get(DrawSlots::PixelViews,64) && value(c.get(DrawSlots::PixelViews,127))==11);
    next.first=1;
    const auto last=vm.execute(next);
    CHECK(!last.failed && last.draws.size()==1 && !last.draws[0].slots.vb[15] && resolves==1);
    CHECK(last.draws[0].slots.bindings.size()==1 && last.draws[0].slots.bindings[0].slot==127);
    CHECK(vm.value("$\\range\\active")==73 && vm.value("$\\range\\compute_empty")==1);
    CHECK(value(c.vb[15])==33 && value(c.get(DrawSlots::VertexConstants,15))==11);
    // Explicit null must suppress lazy resolution. Restoring the empty
    // outer snapshot makes the caller's original slot visible again.
    next.hash=0x1234abd1;
    const auto empty=vm.execute(next);
    CHECK(!empty.failed && empty.draws.size()==1 && resolves==2);
    CHECK(vm.value("$\\range\\cleared")==-2 && vm.value("$\\range\\unresolved")==73);
}
