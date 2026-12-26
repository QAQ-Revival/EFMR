#include "script/scripts.h"
#include "vulkan/frame/activity.h"
#include <fstream>
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << "Check failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)
namespace fs = std::filesystem;
int main() {
    fs::path base="script-case", dir=base/"Mods";
    fs::create_directories(dir);
    fs::create_directories(base/"Core/EFMI");
    fs::create_directories(base/"qaqm/cache");
    std::ofstream(base/"d3dx.ini") << "[Include]\ninclude = qaqm\\root.ini\ninclude_recursive = Mods\n";
    std::ofstream(base/"qaqm/root.ini") << "[IncludePersist]\ninclude=active.ini\n";
    std::ofstream(base/"qaqm/active.ini") << "[IncludeOne]\ninclude=cache\\enabled.ini\ninclude=root.ini\n";
    std::ofstream(base/"qaqm/cache/enabled.ini") << "namespace=QAQM\\Persist\\Bridge_Test\n[Constants]\n"
        "global persist $Scale=1.0003\nglobal persist $active=1\n";
    std::ofstream(base/"qaqm/cache/disabled.ini") << "namespace=QAQM\\Persist\\Bridge_Test\n[Constants]\nglobal $active=0\n";
    std::ofstream(base/"d3dx_user.ini") << "[Constants]\n$\\qaqm\\persist\\bridge_test\\scale = 0.75\n";
    const unsigned token=(GetCurrentProcessId()%0xfffffe)+1;
    std::ofstream(dir/"activity.ini") << "namespace=QAQM\\Activity\n[Constants]\nglobal $token=0\n"
        "post $token="<<token<<"\nglobal $m0=0\n[Present]\n$m0=$\\test\\enabled\n";
    std::ofstream(base/"Core/EFMI/main.ini") << R"(namespace=EFMIv1
[Constants]
global $ready=1
[CommandListCallback_Component_DrawCustom]
[CommandListComponent_DrawInstances]
if $ready && !($gpu_posed == 0)
 run = CommandListCallback_Component_DrawCustom
endif
)";
    std::ofstream(dir/"mod.ini") << R"(namespace=test
[Constants]
global $object=0
global $enabled=0
global $key=0
[KeyChange]
key = alt 1
type=cycle
$key=0,1
[Present]
if $object
  $enabled=1
  post $object=0
endif
[TextureOverrideA]
hash=12345678
match_index_count=3
$object=1
if $enabled && DRAW_TYPE == 4
 $\EFMIv1\gpu_posed=1
 CommandList\EFMIv1\Callback_Component_DrawCustom = ref CommandListMesh
 run=CommandList\EFMIv1\Component_DrawInstances
endif
[CommandListMesh]
handling = skip
local $index = 2
$PoolWeights[$index+1]=5
if $key
  drawindexed = 3,0,0
elif $PoolWeights[3] == 5 && vs->cb_size(1)==4096
  ib=ref ResourceIndex
  vb0=ref ResourceVertices
  drawindexed=INDEX_COUNT, 1, -1
  drawindexed=3, 4, 0
else
  drawindexed=1,0,0
endif
[ResourceIndex]
filename=data.ib
format=DXGI_FORMAT_R16_UINT
[ResourceVertices]
type=Buffer
stride=8
filename=data.vb
[TextureOverrideFail]
hash=01020304
match_index_count=3
handling=skip
run=CommandListTypo
[TextureOverrideFailBranch]
hash=ff000000
match_index_count=3
if asdf ? 1
handling=skip
endif
[TextureOverrideFunctions]
hash=ff000001
match_index_count=3
local $v=first_vertex
$clamped=saturate($v)
$direction=sign($v)
$halved=$v >> 1
$high=1 << 31
$sample=random($v)
if abs(tan(atan(0.75))-0.75)<0.00001 && abs(sin(asin(0.5))-cos(acos(0.5)))<0.00001
    if trunc(-1.75)==-1 && rsqrt(4)==0.5 && abs(log(exp(2))-2)<0.00001 && exp2(3)==8
        if saturate(nan)===0 && sign(nan)==0 && sign(-0)===0 && random(-0)===0
            handling=skip
        endif
    endif
endif
[TextureOverrideOnlyRegion]
hash=0fab0fab
match_index_count=55
match_first_index=10
match_first_vertex=-2
handling=skip
[TextureOverrideSecondRegion]
hash=1fab0fab
match_index_count=55
match_first_index=22
handling=skip
[TextureOverrideVariableSize]
hash=2fab0fab
match_first_index=99
handling=skip
[ResourceShortIndices]
type=Buffer
format=R16_UINT
data=0 1 2 3 4 5 6
[ResourceLongIndices]
type=Buffer
format=R32_UINT
data=0 1 2 3
[TextureOverrideReplay]
hash=3fab0fab
match_index_count=3
handling=skip
draw=from_caller
ib=ref ResourceShortIndices->Region(2,12)
drawindexed=auto
ib=ref ResourceLongIndices
drawindexedinstanced=auto
[ResourceSource]
type=RWTexture2D
width=128
height=64
mips=6
format=R8G8B8A8_UNORM
[ResourceTarget]
type=Texture2D
[ResourceSmall]
type=Texture2D
width=32
height=8
width_multiply=0.5
mips=1
[ResourceSingle]
type=Texture2D
width=1
height=1
[ResourceHeight]
type=Buffer
stride=16
array=16
[TextureOverrideHeight]
hash=babababa
match_index_count=3
if !@ResourceTarget
 ResourceTarget=copy_desc ResourceSource
 ResourceSmall=copy_desc ResourceSource
 ResourceSingle=copy_desc ResourceSource
 $builds=$builds+1
endif
if ResourceTarget->Width==128 && ResourceTarget->Height==64 && ResourceTarget->Mips==6 && ResourceSmall->Width==16 && ResourceSmall->Height==8 && ResourceSmall->Mips==1 && ResourceSingle->Width==1 && ResourceSingle->Height==1
 vs-cb2=copy ResourceHeight
endif
post vs-cb2=null
)";
    ef::Scripts vm;
    vm.load(dir);
    CHECK(vm.value("$\\QAQM\\Persist\\Bridge_Test\\Scale")==.75f);
    CHECK(vm.value("$\\QAQM\\Persist\\Bridge_Test\\active")==1);
    ef::Input in{0x12345678,3};
    in.vsSize[1]=4096;
    CHECK(vm.interested(in.hash,3,0));
    CHECK(vm.wants_draw(3,17,-1) && vm.wants_draw(55,10,-2) && vm.wants_draw(55,22,55));
    CHECK(!vm.wants_draw(55,11,-2) && !vm.wants_draw(55,10,0));
    CHECK(vm.wants_draw(56,99,4) && !vm.wants_draw(56,22,4));
    CHECK(vm.interested(0x0fab0fab,55,10,-2) && !vm.interested(0x0fab0fab,55,10,0));
    auto a=vm.execute(in);
    CHECK(a.matched && !a.skip && !a.failed && a.draws.empty());
    vm.present();
    CHECK(vm.value("$\\test\\object")==0 && vm.value("$\\test\\enabled")==1);
    ef::Activity channel;
    channel.configure(vm);
    channel.publish(vm,1.f);
    auto mapping=OpenFileMappingW(FILE_MAP_READ,FALSE,(L"Local\\QAQR.Activity.v1."+std::to_wstring(token)).c_str());
    CHECK(mapping);
    auto values=static_cast<const DWORD *>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,28));
    CHECK(values && values[0]==0x31524151 && values[3]==token && values[5]==1);
    CHECK(std::bit_cast<float>(values[4])==1.f);
    channel.publish(vm,2.f);
    CHECK(std::bit_cast<float>(values[4])==2.f && !(values[2]&1));
    UnmapViewOfFile(values);CloseHandle(mapping);
    auto b=vm.execute(in);
    if (b.failed) std::cerr << b.reason << '\n';
    CHECK(!b.failed && b.skip && b.draws.size()==2);
    CHECK(b.draws[0].draw.base==-1 && b.draws[1].draw.first==4);
    CHECK(b.draws[0].slots.ib.data->stride==2 && b.draws[0].slots.vb[0].data->stride==8);
    ef::Frame key;
    key.pressed=[](auto n){return n=="alt 1";};
    vm.present(key);
    vm.present(key);
    CHECK(vm.execute(in).draws.size()==1 && vm.stats().keyActivations==1);
    in.hash=0x01020304;
    auto f=vm.execute(in);
    CHECK(f.failed && !f.skip && f.draws.empty());
    in.hash=0xff000000;
    CHECK(vm.execute(in).failed);
    ef::Input math{0xff000001,3};
    for (int baseVertex:{-3,3}) {
        math.base=baseVertex;
        const auto result=vm.execute(math);
        CHECK(!result.failed && result.skip);
        CHECK(vm.value("$\\test\\clamped")==float(baseVertex>0));
        CHECK(vm.value("$\\test\\direction")==(baseVertex>0?1:-1));
        CHECK(vm.value("$\\test\\halved")==(baseVertex>0?1:-2));
        CHECK(vm.value("$\\test\\high")==-2147483648.f);
        const auto normalized=vm.value("$\\test\\sample")/baseVertex;
        CHECK(normalized>=0 && normalized<1);
    }
    in.hash=0xbabababa;
    in.first=18;in.instances=2;in.start=4;
    for(int i=0;i<2;++i) {
        auto result=vm.execute(in);
        CHECK(!result.failed && result.skip && result.draws.size()==1);
        CHECK(result.draws[0].slots.get(ef::DrawSlots::VertexConstants,2).size()==256 && result.draws[0].draw.first==18);
        CHECK(result.draws[0].instances==2 && result.draws[0].start==4);
    }
    CHECK(vm.value("$\\test\\builds")==1);
    auto caller=in;
    caller.hash=0x3fab0fab;caller.base=-3;
    auto replay=vm.execute(caller);
    CHECK(!replay.failed && replay.skip && replay.draws.size()==3);
    const auto &orig=replay.draws[0],&one=replay.draws[1],&many=replay.draws[2];
    CHECK(orig.draw.count==3 && orig.draw.first==18 && orig.draw.base==-3 && orig.instances==2 && orig.start==4);
    CHECK(one.draw.count==6 && one.draw.first==0 && one.draw.base==0 && one.instances==1 && one.start==0);
    CHECK(many.draw.count==4 && many.draw.first==0 && many.draw.base==0 && many.instances==2 && many.start==4);
    std::ofstream(dir/"seed.bin",std::ios::binary).write("ABCDEFGH",8);
    std::ofstream(dir/"versions.ini") << R"(namespace=cache
[ResourceSeed]
filename=seed.bin
stride=4
[ResourceValues]
[ResourceAlias]
[TextureOverrideTemporary]
hash=55555554
match_index_count=3
handling=skip
if first_instance == 0
    ResourceAlias=ref ResourceSeed
elif first_instance == 1
    ResourceAlias=null
    run=CommandListMissing
elif first_instance == 2
    ResourceAlias=unless_null null
else
    ResourceAlias=null
endif
vb0=ref ResourceAlias
drawindexed=3,first_instance,0
[TextureOverrideVersions]
hash=55555555
match_index_count=3
handling=skip
ResourceValues=copy ResourceSeed
ResourceAlias=ref ResourceValues
vb0=ref ResourceValues
vb1=ref ResourceAlias->Region(4,4)
drawindexedinstanced=3,1,0,0,0
clear=ResourceAlias
drawindexedinstanced=3,1,0,0,1
ResourceValues->Region(4,4)=copy ResourceSeed->Region(0,4)
drawindexedinstanced=3,1,0,0,2
run=CustomShaderWrite
drawindexedinstanced=3,1,0,0,3
[CustomShaderWrite]
cs=write.hlsl
cs-u0=ref ResourceValues
dispatch=1,1,1
[TextureOverrideHeadCache]
hash=56565656
match_index_count=3
if $source !== @vb0 || $at != vb0->Offset
    $source = @vb0
    $at = vb0->Offset
    $rebuilds = $rebuilds + 1
endif
$start = vb0->Offset - FIRST_VERTEX * vb0->Stride
$index = ib->Offset
ResourceValues = ref vb0
ResourceAlias = copy ResourceValues
if @ResourceValues === @vb0 && @ResourceAlias !== @vb0 && !@vb1
    $identities = 1
endif
)";
    vm.set_dispatch([](const auto &,ef::Compute &cs) {
        cs.uav[0].write()[4]='Z';
        return true;
    });
    vm.load(dir);
    // Clearing an already initialized temporary must roll back on failure.
    // A later clear must not invalidate the earlier packet's geometry.
    ef::Input temporary{0x55555554,3};
    auto seeded=vm.execute(temporary);
    CHECK(!seeded.failed && seeded.draws.size()==1 && seeded.draws[0].slots.vb[0].data);
    temporary.start=1;
    CHECK(vm.execute(temporary).failed);
    temporary.start=2;
    auto kept=vm.execute(temporary);
    CHECK(!kept.failed && kept.draws.size()==1 && kept.draws[0].draw.first==2);
    CHECK(kept.draws[0].slots.vb[0].data==seeded.draws[0].slots.vb[0].data);
    temporary.start=3;
    auto cleared=vm.execute(temporary);
    CHECK(!cleared.failed && cleared.draws.size()==1 && !cleared.draws[0].slots.vb[0].data);
    CHECK(seeded.draws[0].slots.vb[0].read().size()==8);
    in.hash=0x55555555;
    const auto shaders=vm.compute_files();
    CHECK(shaders.size()==1 && shaders[0].filename()=="write.hlsl");
    auto versions=vm.execute(in);
    CHECK(!versions.failed && versions.draws.size()==4);
    auto byte=[&](size_t i,int slot) {return versions.draws[i].slots.vb[slot].read()[0];};
    CHECK(byte(0,0)=='A' && byte(1,0)==0);
    CHECK(byte(0,1)=='E' && byte(1,1)==0 && byte(2,1)=='A' && byte(3,1)=='Z');
    CHECK(versions.draws[3].start==3 && versions.draws[2].slots.vb[0].read()[4]=='A');
    CHECK(versions.draws[0].slots.vb[0].data==versions.draws[0].slots.vb[1].data);
    vm.execute(in);
    CHECK(byte(0,1)=='E' && byte(3,1)=='Z');
    in.hash=0x56565656;
    in.first=3;in.base=2;
    uint64_t serial=1,offset=0;
    auto indices=std::make_shared<ef::Data>();
    indices->stride=2;
    in.resolve=[&](std::string_view n)->ef::View {
        if (n=="vb0") {
            auto vertices=std::make_shared<ef::Data>();
            vertices->identify_game_view(serial,offset,128);
            vertices->stride=16;
            vertices->bytes=std::make_shared<ef::Bytes>(128);
            return {vertices,0,128,0};
        }
        if (n=="ib") return {indices,0,32,16};
        return {};
    };
    CHECK(!vm.execute(in).failed && !vm.execute(in).failed);
    CHECK(vm.value("$\\cache\\rebuilds")==1 && vm.value("$\\cache\\identities")==1);
    CHECK(vm.value("$\\cache\\start")==0 && vm.value("$\\cache\\at")==32 && vm.value("$\\cache\\index")==6);
    in.base=3;
    CHECK(!vm.execute(in).failed && vm.value("$\\cache\\rebuilds")==2 && vm.value("$\\cache\\at")==48);
    offset=128;
    CHECK(!vm.execute(in).failed && vm.value("$\\cache\\rebuilds")==3);
    ++serial;
    CHECK(!vm.execute(in).failed && vm.value("$\\cache\\rebuilds")==4);
    std::ofstream(dir/"pools.ini") << R"(namespace=pools
[Constants]
global $capacity=2
global $radius=3
[PoolActors]
pool_index_type=spatial
pool_size=$capacity
pool_spatial_radius=$radius
pool_expiration_timeout_frames=1
pool_expiration_refresh_on_read=1
pool_variable_default_value=-1
[PoolSeen]
pool_index_type=fifo
pool_size=2
[PoolRing]
pool_size=$capacity * 2
[PoolWeightsRW]
pool_index_type=fifo
pool_size=2
type=RWBuffer
format=R32G32B32A32_FLOAT
array=32
[TextureOverrideFilters]
hash=58585858
match_index_count=3
ps-t2=ref ResourceMap
cs-t0=ref ResourceMap
if ps-t1 === null && ps-t2 !== null && ps-t2 == 0 && ps-t1 == 0
    $textureBound=1
endif
if cs-t0 !== null && cs-u0 === null && iniparams !== null && vs-cb0 !== null
    $computeBound=1
endif
if o0 !== null && o1 === null && od !== null && -0 === null && 0 !== null
    $targets=1
endif
ps-t2=null
if ps-t2 === null && @ps-t2 == 0
    $cleared=1
endif
[ResourceMap]
type=Texture2D
width=2
height=2
format=R8G8B8A8_TYPELESS
[ResourceRead]
type=Texture2D
format=R8G8B8A8_UNORM_SRGB
[ResourceWrite]
type=RWTexture2D
format=R8G8B8A8_UNORM
[TextureOverrideViews]
hash=62626262
match_index_count=3
ResourceWrite=ref ResourceMap
ResourceRead=ref ResourceWrite
ps-t5=ref ResourceRead
cs-u2=ref ResourceWrite
if ps-t5->Format==29 && cs-u2->Format==28 && ResourceMap->Format==27 && @ps-t5 === @cs-u2
    $sameStorage=1
endif
[ShaderRegexLayer]
shader_model=ps_5_0
filter_index=18.5
vk_material_textures=main diffuse=t83 lightmap=t84 normalmap=t85 when=z11
post z11=0
[TextureOverrideLayer]
hash=63636363
match_index_count=3
ps-t83=ref ResourceMap
ps-t84=ref ResourceMap
if ps == 18.5
    z11=1
endif
drawindexed=3,0,0
z11=0
drawindexed=3,0,0
[TextureOverrideImplicit]
hash=64646464
match_index_count=3
ps-t83=ref ResourceMap
z11=1
post ps-t83=null
[TextureOverrideWithoutFilter]
hash=59595959
[TextureOverrideExplicitZero]
hash=60606060
filter_index=0
[ResourceLabel]
type=Buffer
data="Mixed; Case" ; comment
[ResourceRows]
type=StructuredBuffer
array=2
data=R32_FLOAT +1 -0.5 0.25 2
[ResourceTags]
type=Buffer
format=R16_UINT
data=7 0x1234
[TextureOverrideInline]
hash=67676767
match_index_count=3
vb0=ref ResourceLabel
vb1=ref ResourceRows
vb2=ref ResourceTags
drawindexed=3,0,0
[TextureOverrideActors]
hash=57575757
match_index_count=3
$a=vs-cb0->SpatialHash(0,1,2,0.125)
$b=vs-cb0->SpatialHash(4,5,6,0.125)
if !$seeded
  $PoolActors[$a]=41
  $PoolActors[$b]=73
  $PoolSeen[10]=1
  $PoolSeen[11]=2
  $miss=$PoolSeen[12]
  $hit=$PoolSeen[10]
  $PoolSeen[12]=3
  $evicted=$PoolSeen[10]
  $PoolRing[-1]=7
  $wrapped=$PoolRing[7]
  cs-u3=ref PoolWeightsRW[13]
  $templateBytes=cs-u3->Size
  $unassigned=PoolWeightsRW[13]->Index
  $seeded=1
endif
$first=$PoolActors[$a]
$second=$PoolActors[$b]
$firstSlot=PoolActors[$a]->Index
$secondSlot=PoolActors[$b]->Index
[ResourceSnapshot]
[ResourceLive]
[ResourceInput]
filename=seed.bin
stride=4
[TextureOverrideDefaults]
hash=58595958
match_index_count=3
ResourceSnapshot=ResourceInput
ResourceLive=ref ResourceInput
vb0=ResourceSnapshot
vb1=ResourceLive
clear=ResourceInput
drawindexed=3,0,0
[TextureOverrideVertices]
hash=58606058
match_index_count=3
vb1=vb0
post vb1=null
[ResourceBody]
filename=body.dds
[ResourceDetail]
filename=detail.dds
[ResourceLinear]
type=Texture2D
format=R8G8B8A8_UNORM
[TextureOverrideImageMetadata]
hash=58585859
match_index_count=3
if ps-t63->Format==-2 && vs-cb15->Size==-2 && vs-cb15->Stride==16 && ResourceBody->Size==-3 && ResourceLabel->Mips==-4 && ResourceLabel->Format==DXGI_FORMAT_R8_UINT && ResourceLinear->Format==28
    $propertyCodes=1
endif
ResourceLinear=ref ResourceBody
if ResourceBody->Format==29 && ResourceDetail->Format==99 && ResourceLinear->Format==28 && ResourceDetail->Width==4 && ResourceDetail->Mips==2
    $sRGB=1
endif
[TextureOverridePick]
hash=68686868
match_index_count=3
local $i=6
if ps-t[$i] == 7703 && ps-t[$i]->Format == 83 && ps-t[$i]->Width == 128 && ps-t[$i]->Mips == 5
    $discovered=1
endif
if @ps-t[$i] === @ps-t6 && @ps-t6
    $same=1
endif
ps-t[$i+1]=ref ps-t[$i]
checktextureoverride=ps-t[$i]
vb[$i-4]=ref vb[0]
$PoolRing[$i]=11
$weights=$PoolRing[2]
ps-t[-1]=ref ResourceMap
ps-t[128]=ref ResourceMap
if ps-t[-1] === null && ps-t[128] === null
    $outside=1
endif
$keyA=log2(@ResourceBody)+128
$keyB=log2(@ResourceDetail)+128
drawindexed=3,0,0
[TextureOverrideFound]
hash=12345677
filter_index=7703
this=ref ResourceMap
[TextureOverrideInstanceReads]
hash=60686868
match_index_count=3
ResourceLive=ref vs-cb0
$startKey=ResourceLive->SpatialHash(12,13,14,1)
$againKey=vs-cb0->SpatialHash(12,13,14,1)
$nextKey=ResourceLive->SpatialHash(76,77,78,1)
[ResourceCandidate]
[ResourceCandidateAlias]
[ResourceTint]
type=RWTexture2D
width=1280
height=256
[CommandListReceive]
ResourceCandidate=ref ps-t1
ResourceCandidateAlias=ref ResourceCandidate
[CustomShaderTint]
ResourceTint=copy_desc ResourceCandidateAlias
cs-t3=ref ResourceCandidateAlias
cs-u1=ref ResourceTint
)";
    // EFMI needs the file's colour space before dispatching a tint shader.
    // Header-only files ensure the query does not require pixel decoding.
    unsigned dds[37]{};
    dds[0]=0x20534444;dds[1]=124;dds[3]=dds[4]=4;dds[7]=2;dds[19]=32;
    dds[21]=0x30315844;dds[32]=29;dds[33]=3;dds[35]=1;
    std::ofstream(dir/"body.dds",std::ios::binary).write(reinterpret_cast<char*>(dds),sizeof(dds));
    dds[32]=99;
    std::ofstream(dir/"detail.dds",std::ios::binary).write(reinterpret_cast<char*>(dds),sizeof(dds));
    vm.load(dir);
    auto config=std::make_shared<ef::Data>();
    CHECK(vm.reads_game_texture(1280,256) && !vm.reads_game_texture(256,1280));
    CHECK(!vm.reads_game_texture(128,64)); // file and Mod sources need no game upload
    config->bytes=std::make_shared<ef::Bytes>(32);
    auto place=[&](float a,float b) {
        float rows[8]{a,0,0,0,b};
        std::memcpy(config->bytes->data(),rows,sizeof(rows));
    };
    in.resolve=[&](std::string_view)->ef::View {return {config};};
    in.hash=0x57575757;
    auto value=[&](const char *n){return vm.value(std::string("$\\pools\\")+n);};
    place(-.125f,2.f);
    CHECK(!vm.execute(in).failed);
    CHECK(value("first")==41 && value("second")==73 && value("firstSlot")!=value("secondSlot"));
    CHECK(value("miss")==0 && value("hit")==1 && value("evicted")==0 && value("wrapped")==7);
    CHECK(value("templateBytes")==512 && value("unassigned")==-1);
    place(.125f,2.125f);
    CHECK(!vm.execute(in).failed && value("first")==41 && value("second")==73);
    ef::Frame frame;
    frame.time=1;vm.present(frame);
    place(.25f,2.25f);
    CHECK(!vm.execute(in).failed && value("first")==41);
    frame.time+=1.f/60;vm.present(frame);
    place(1.f,3.f);
    CHECK(!vm.execute(in).failed && value("first")==41 && value("second")==73);
    vm.present(frame);vm.present(frame);
    CHECK(!vm.execute(in).failed && value("first")==-1 && value("second")==-1);
    in.hash=0x58595958;
    auto defaults=vm.execute(in);
    CHECK(!defaults.failed && defaults.draws.size()==1);
    CHECK(defaults.draws[0].slots.vb[0].read()[0]=='A' && defaults.draws[0].slots.vb[1].read()[0]==0);
    in.hash=0x58606058;
    in.resolve=[&](std::string_view name)->ef::View {return name=="vb0"?ef::View{config,0,32,0}:ef::View{};};
    auto redirect=vm.execute(in);
    CHECK(!redirect.failed && redirect.skip && redirect.draws.size()==1 && redirect.draws[0].slots.vb[1].original==0);
    in.hash=0x58585858;
    in.outputs=1;in.depth=true;
    in.resolve=[&](std::string_view n)->ef::View {return n=="vs-cb0"?ef::View{config}:ef::View{};};
    CHECK(!vm.execute(in).failed);
    CHECK(value("textureBound")==1 && value("computeBound")==1 && value("targets")==1 && value("cleared")==1);
    CHECK(vm.filter(0x59595959,3,0)==1 && vm.filter(0x60606060,3,0)==0);
    in.hash=0x62626262;
    CHECK(!vm.execute(in).failed && value("sameStorage")==1);
    in.hash=0x58585859;
    CHECK(!vm.execute(in).failed && value("srgb")==1 && value("propertyCodes")==1);
    in.hash=0x63636363;
    in.pixelFilter=vm.material_filter(false);
    in.materials={8,10,12};in.pixelViews=16;
    CHECK(in.pixelFilter==18.5f && vm.material_filter(true)==-1);
    auto routed=vm.execute(in);
    CHECK(!routed.failed && routed.draws.size()==2);
    CHECK(routed.draws[0].slots.get(ef::DrawSlots::PixelViews,8).data);
    CHECK(routed.draws[0].slots.get(ef::DrawSlots::PixelViews,10).data);
    CHECK(!routed.draws[1].slots.get(ef::DrawSlots::PixelViews,8).data);
    in.hash=0x64646464;
    auto implicit=vm.execute(in);
    CHECK(!implicit.failed && implicit.draws.size()==1 && implicit.draws[0].slots.get(ef::DrawSlots::PixelViews,8).data);
    in.pixelViews=84;
    auto realSlot=vm.execute(in);
    CHECK(!realSlot.failed && realSlot.draws.size()==1 && !realSlot.draws[0].slots.get(ef::DrawSlots::PixelViews,8).data);
    in.hash=0x67676767;
    auto init=vm.execute(in);
    CHECK(!init.failed && init.draws.size()==1);
    auto &streams=init.draws[0].slots.vb;
    CHECK(streams[0].data->stride==1 && streams[0].size()==11);
    CHECK(!std::memcmp(streams[0].read().data(),"Mixed; Case",11));
    const float rows[]{1,-.5f,.25f,2};
    CHECK(streams[1].data->stride==8 && streams[1].size()==sizeof(rows));
    CHECK(!std::memcmp(streams[1].read().data(),rows,sizeof(rows)));
    CHECK(streams[2].size()==4 && streams[2].read()[2]==0x34 && streams[2].read()[3]==0x12);
    auto normal=std::make_shared<ef::Data>();
    normal->image=true;normal->format="dxgi83";normal->width=normal->height=128;normal->mips=5;
    in.hash=0x68686868;in.imageHashes[6]=0x12345677;
    in.resolve=[&](std::string_view name)->ef::View {
        if (name=="vb0") return {config,0,32,0};
        if (name!="ps-t6") return {};
        return {normal,0,0,ef::DrawSlots::source_slot(ef::DrawSlots::PixelViews,6),0,7703};
    };
    auto picked=vm.execute(in);
    CHECK(!picked.failed && picked.draws.size()==1 && value("discovered")==1 && value("same")==1);
    CHECK(value("outside")==1 && value("weights")==11);
    CHECK(value("keyA")>0 && value("keyB")>0 && value("keyA")!=value("keyB"));
    const auto &slots=picked.draws.front().slots;
    CHECK(slots.get(ef::DrawSlots::PixelViews,7).data==normal);
    CHECK(slots.get(ef::DrawSlots::PixelViews,6).data && slots.get(ef::DrawSlots::PixelViews,6).data->width==2);
    CHECK(slots.vb[2].data==config);
    // The same mapped allocation changes in between two game draws.
    // Only reads within one call and one instance may share the bytes.
    std::array<float,128> positions{};
    positions[12]=1;positions[76]=2;
    unsigned reads=0;
    auto mapped=std::make_shared<ef::Data>();
    mapped->mapped=[&] {
        ++reads;
        return std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(positions.data()),sizeof(positions));
    };
    in.hash=0x60686868;
    in.resolve=[&](std::string_view name)->ef::View {
        return name=="vs-cb0"?ef::View{mapped,0,sizeof(positions),32}:ef::View{};
    };
    CHECK(!vm.execute(in).failed && reads==2);
    const auto prior=value("startKey");
    CHECK(prior==value("againKey") && prior!=value("nextKey"));
    positions[12]=3;
    CHECK(!vm.execute(in).failed && reads==4 && prior!=value("startKey"));
    fs::create_directories("failure-case/Mods");
    std::ofstream("failure-case/Mods/draw.ini") << R"(namespace=State
[Constants]
global $skip=0
global persist $height=1
[ResourceNormal]
type=Buffer
data=R32_UINT 77
[ResourceNext]
type=Buffer
data=R32_UINT 22
[ResourceActive]
[CommandListCallback]
[CommandListGood]
$used=$used+1
[CommandListWrong]
$used=-1
[CustomShaderColour]
cs=tone.hlsl
dispatch=1,1,1
[CommandListScale]
$skip=1
$height=0.8
x93=20
ResourceActive=ref ResourceNext
CommandListCallback=ref CommandListWrong
run=CustomShaderColour
$skip=0
[TextureOverrideFirst]
hash=18181818
match_index_count=3
ResourceActive=ref ResourceNormal
CommandListCallback=ref CommandListGood
$height=0.75
x93=9
[TextureOverrideBroken]
hash=19191919
match_index_count=3
handling=skip
drawindexed=3,0,0
run=CommandListScale
[TextureOverrideSecond]
hash=20202020
match_index_count=3
if $skip==0 && $height==0.75 && x93==9 && @ResourceActive === @ResourceNormal
    run=CommandListCallback
    vb0=ref ResourceActive
    drawindexed=3,0,0
endif
[ResourceGame]
[ResourceTint]
type=RWTexture2D
width=128
height=128
[CustomShaderAdjust]
cs=tint.hlsl
ResourceTint=copy_desc ResourceGame
cs-t40=ref ResourceGame
cs-u5=ref ResourceTint
dispatch=8,8,1
cs-t40=null
cs-u5=null
[TextureOverrideAdjust]
hash=21212121
match_index_count=3
handling=skip
vb0=ref ResourceNormal
if !$built
    ResourceGame=ref ps-t0
    run=CustomShaderAdjust
    $built=1
endif
ps-t0=ref ResourceTint
drawindexed=3,0,0
)";
    vm.set_dispatch([](const auto &,ef::Compute &){return false;});
    vm.load("failure-case/Mods");
    in.hash=0x18181818;
    CHECK(!vm.execute(in).failed);
    in.hash=0x19191919;
    auto broken=vm.execute(in);
    CHECK(broken.failed && !broken.skip && broken.draws.empty());
    in.hash=0x20202020;
    auto next=vm.execute(in);
    CHECK(!next.failed && next.draws.size()==1 && vm.value("$\\state\\used")==1);
    CHECK(next.draws[0].slots.vb[0].read()[0]==77 && vm.stats().errors==1);
    bool readable=false;
    unsigned attempts=0;
    normal->gamePixels=[&](ef::ImagePixels *) {return readable;};
    in.resolve=[&](std::string_view name)->ef::View {
        return name=="ps-t0"?ef::View{normal,0,0,ef::DrawSlots::source_slot(ef::DrawSlots::PixelViews,0)}:ef::View{};
    };
    vm.set_dispatch([&](const auto &,ef::Compute &cs) {
        ++attempts;
        return cs.inputs[40].data==normal && readable;
    });
    in.hash=0x21212121;
    auto missing=vm.execute(in);
    CHECK(!missing.failed && missing.missingTexture && missing.draws.size()==1);
    CHECK(missing.draws[0].slots.vb[0].read()[0]==77 && !missing.draws[0].slots.get(ef::DrawSlots::PixelViews,0).data);
    CHECK(vm.value("$\\state\\built")==0 && attempts==0);
    for (int n=0;n<140;++n) CHECK(vm.execute(in).missingTexture && !attempts);
    readable=true;
    auto rebuilt=vm.execute(in);
    CHECK(!rebuilt.failed && !rebuilt.missingTexture && rebuilt.draws.size()==1);
    CHECK(rebuilt.draws[0].slots.get(ef::DrawSlots::PixelViews,0).data);
    CHECK(vm.value("$\\state\\built")==1 && !vm.execute(in).failed && attempts==1);
    fs::create_directories("text-case/Core/EFMI");
    fs::create_directories("text-case/Mods");
    std::ofstream("text-case/Core/EFMI/text.ini") << R"(namespace=TextChecks
[ResourceWords]
type=Buffer
data="ABCD"
[ResourceStyle]
type=StructuredBuffer
array=1
data=R32_FLOAT -1 1 1 -1   1 1 1 1   0 0 0 1  0 0  1 1  0 1
[ResourceRuns]
type=StructuredBuffer
stride=16
array=4
[ResourceFont]
filename=font.dds
[Present]
run=CustomShaderFormat
run=CustomShaderLabel
run=CustomShaderLabel
if ps-t100 === null && gs-t100 === null && cs-t113 === null && cs-u0 === null
    $restored=$restored+1
endif
[CustomShaderFormat]
cs=Shaders/TextPrinter.hlsl
cs-t113=ref ResourceWords
cs-u0=ref ResourceRuns
post cs-t113=null
post cs-u0=null
dispatch=1,1,1
[CustomShaderLabel]
max_executions_per_frame=1
vs=Shaders/TextPrinter.hlsl
gs=Shaders/TextPrinter.hlsl
ps=Shaders/TextPrinter.hlsl
cs=null
gs-t112=ref ResourceRuns
gs-t113=ref ResourceWords
gs-t114=ref ResourceStyle
ps-t100=ref ResourceFont
gs-t100=ref ResourceFont
local $bound=ps-t100 !== null
if $bound
    post ps-t100=null
    post gs-t100=null
    post $released=$released+1
endif
x0=800
y0=600
w0=192
draw=4096,0
)";
    vm.set_dispatch([](const auto &,ef::Compute &cs) {
        const auto text=cs.inputs[113].read();
        if (text.size()!=5 || text.back()!=0) return false;
        struct Line {unsigned first,length;float x,y;};
        const Line lines[]={{0,0,.5f,-.25f},{0,2,0,0},{2,3,0,-.125f}};
        std::memcpy(cs.uav[0].write().data(),lines,sizeof(lines));
        return true;
    });
    vm.load("text-case/Mods");
    CHECK(vm.compute_files().size()==1 && vm.compute_files()[0].filename()=="TextPrinter.hlsl");
    vm.present();
    const auto &label=vm.overlay();
    if (vm.stats().errors) std::cerr<<vm.diagnostics();
    CHECK(vm.stats().errors==0 && label.size()==2);
    CHECK(label[0].textInstances==3 && label[1].textInstances==3 && label[0].params[16]==1 && label[1].params[16]==0);
    CHECK(label[0].params[20]=='A' && label[1].params[20]=='C' && label[1].params[13]==.875f);
    CHECK(label[0].params[14]==2*(192.f/120.f)/800);
    CHECK(vm.value("$\\textchecks\\restored")==1 && vm.value("$\\textchecks\\released")==1);
    vm.present();
    CHECK(vm.stats().errors==0 && vm.overlay().size()==2 && vm.overlay()[0].image.data);
    CHECK(vm.value("$\\textchecks\\restored")==2 && vm.value("$\\textchecks\\released")==2);
    fs::path store="persist-case", native=store/"efmr-user.ini";
    fs::create_directories(store/"Mods");
    std::ofstream(store/"Mods/selection.ini") << R"(namespace=selection
[Constants]
global persist $outfit=0
[KeySwitch]
key=2
type=cycle
$outfit=1,2
)";
    std::ofstream(store/"d3dx_user.ini")<<"[Constants]\n$\\selection\\outfit = 1\n";
    std::ofstream(native)<<"[Constants]\n$\\dormant\\outfit = 5\n";
    std::ofstream(store/"Mods/other.ini")<<"[Constants]\n";
    vm.load(store/"Mods");
    CHECK(vm.value("$\\selection\\outfit")==1);
    ef::Frame pressed;
    pressed.pressed=[](auto n){return n=="2";};
    vm.present(pressed);
    CHECK(!vm.persist(store/"missing"/"values.ini"));
    CHECK(vm.persist(native));
    std::ofstream(store/"Mods/other.ini")<<"namespace=dormant\n[Constants]\nglobal persist $outfit=0\n";
    vm.load(store/"Mods");
    CHECK(vm.value("$\\selection\\outfit")==2 && vm.value("$\\dormant\\outfit")==5);
    vm.present(pressed);vm.present();vm.present(pressed);
    auto stamp=fs::last_write_time(native)-std::chrono::seconds(10);
    fs::last_write_time(native,stamp);
    CHECK(vm.persist(native));
    CHECK(fs::last_write_time(native)==stamp);
    vm.present();vm.present(pressed);
    CHECK(vm.persist(native));
    std::ofstream(store/"d3dx_user.ini")<<"[Constants]\n$\\selection\\outfit = 7\n";
    vm.load(store/"Mods");
    CHECK(vm.value("$\\selection\\outfit")==7 && vm.value("$\\dormant\\outfit")==5);
}
