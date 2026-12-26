#include "script/scripts.h"
#include <bit>
#include <cstring>
#include <fstream>
#include <iostream>
using namespace ef;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(5)<<"\n";return 1;}} while (0)

int main() {
    const std::filesystem::path root="region-case/Mods";
    std::filesystem::create_directories(root);
    std::ofstream(root/"lazy.buf",std::ios::binary).write("abcdefgh",8);
    std::ofstream(root/"buffers.ini")<<R"(namespace=Regions
[ResourceRecords]
type=StructuredBuffer
stride=8
array=2
data=R32_UINT 11 22 33 44
[ResourceTyped]
type=Buffer
format=R32_UINT
data=11 22 33 44
[ResourceSlice]
[ResourceAlias]
[ResourceTypedSlice]
[ResourceDesc]
stride=4
[TextureOverrideSlice]
hash=12345678
match_index_count=3
handling=skip
ResourceAlias=ref ResourceRecords
ResourceSlice=copy ResourceAlias->Region(8,64)
vb0=ref ResourceSlice
drawindexed=3,0,0
ResourceSlice=copy ResourceAlias->Region(4,8)
ResourceSlice=copy ResourceAlias->Region(0,4)
ResourceSlice=copy ResourceAlias->Region(16,8)
ResourceSlice=copy ResourceAlias->Region(-1,8)
ResourceSlice=copy ResourceAlias->Region(8,-1)
ResourceSlice=copy ResourceAlias->Region(0,0)
vb0=ref ResourceSlice
ResourceTypedSlice=copy ResourceTyped->Region(4,4)
vb1=ref ResourceTypedSlice
ResourceDesc=copy_desc ResourceRecords->Region(8,8)
vb2=ref ResourceDesc
drawindexed=3,0,0
ResourceSlice=copy ResourceAlias->Region(0,8)
vb0=ref ResourceSlice
drawindexed=3,0,0
ResourceSlice=null
vb0=ref ResourceSlice
drawindexed=3,0,0
[TextureOverrideHash]
hash=12345679
match_index_count=3
$vertex=vb0->HashRegion(1,9)
$index=ib->HashRegion(1,100)
$mapped=vs-cb1->HashRegion(3,9)
$end=vb0->HashRegion(10,4)
$empty=vb0->HashRegion(1,0)
$bad=vb0->HashRegion(-1,1)
$missing=vb1->HashRegion(0,4)
$image=ps-t0->HashRegion(0,4)
[ResourceFile]
filename=lazy.buf
stride=4
[ResourcePlain]
type=RWTexture2D
width=16
height=8
[ResourceVolume]
type=Texture3D
width=4
height=4
[ResourceLayers]
type=Texture2D
array=3
[PoolRing]
pool_size=4
[PoolMirror]
[PoolDynamic]
pool_size=#PoolRing+1
[PoolActors]
pool_index_type=fifo
pool_size=2
[PoolRecursive]
pool_size=PoolRecursive->Size
[TextureOverrideProperties]
hash=1234567a
match_index_count=3
$fileBytes=ResourceFile->Size
vb1=ref ResourceFile
$plain=ResourcePlain->Array
$volume=ResourceVolume->Array
$declared=ResourceRecords->Array
$buffer=vb1->Array
$absent=ps-t2->Array
$unknown=ps-t1->Array
$game=ps-t[0]->Array
ResourceAlias=ref ps-t0
ResourceDesc=copy_desc ps-t0
ResourceLayers=copy_desc ps-t0
$alias=ResourceAlias->Array
$copy=ResourceDesc->Array
ps-t3=ref ResourceLayers
$override=ps-t3->Array
$unmapped=vs-t0->Size
$single=PoolMirror->Size
PoolMirror=ref PoolRing
$capacity=PoolMirror->Size
$dynamic=#PoolDynamic
$same=@PoolMirror===@PoolRing && @PoolRing!==@PoolDynamic && @PoolRing
PoolRing[-1]=ref ResourceFile
$wrapped=#PoolMirror[-1]
$length=PoolMirror[3]->Size
$sameItem=@PoolMirror[3]===@ResourceFile
$miss=PoolActors[17]->Index
$PoolActors[17]=5
$hit=#PoolActors[17]
$ordinary=ResourceAlias->Index
$pipeline=ps-t0->Index
drawindexed=3,0,0
[TextureOverrideRecursive]
hash=1234567b
match_index_count=3
$broken=PoolRecursive->Size
)";
    Scripts vm;
    vm.load(root);
    auto result=vm.execute({0x12345678,3});
    CHECK(!result.failed && result.skip && result.draws.size()==4);
    auto stream=[&](size_t packet,size_t slot=0){return result.draws.at(packet).slots.vb.at(slot);};
    auto word=[](const View &v){u32 n{};auto bytes=v.read();if (bytes.size()>=4) std::memcpy(&n,bytes.data(),4);return n;};
    CHECK(stream(0).size()==8 && word(stream(0))==33);
    CHECK(stream(1).data==stream(0).data && stream(1).data->structured);
    CHECK(stream(1,1).size()==4 && word(stream(1,1))==22);
    CHECK(stream(1,2).size()==8 && !word(stream(1,2)));
    CHECK(stream(1,2).data->stride==4 && stream(1,2).data->sourceStride==8);
    CHECK(word(stream(2))==11 && stream(2).data!=stream(0).data);
    CHECK(!stream(3).data && !vm.stats().errors);

    Input in{0x12345679,3};
    in.first=1;in.base=1;
    auto bytes=std::make_shared<Bytes>(Bytes{'a','b','c','d','e','1','2','3','4','5','6','7','8','9'});
    in.resolve=[&](std::string_view name) -> View {
        auto data=std::make_shared<Data>();
        if (name=="ps-t0") {data->image=true;return {data};}
        if (name=="vs-cb1") data->mapped=[&]{return std::span(*bytes);};
        else if (name=="vb0" || name=="ib") {data->bytes=bytes;data->stride=2;}
        else return {};
        return {data,2,12};
    };
    CHECK(!vm.execute(in).failed);
    auto get=[&](const char *field){return vm.value(std::string("$\\regions\\")+field);};
    // CRC32C("123456789") = e3069283, encoded as an XXMI float.
    CHECK(std::bit_cast<u32>(get("vertex"))==0x07d95e4c);
    CHECK(get("index")==get("vertex") && get("mapped")==get("vertex"));
    CHECK(get("end")==-1 && get("empty")==-1 && get("bad")==-1);
    CHECK(get("missing")==-2 && get("image")==-3);

    in.hash=0x1234567a;
    unsigned reads=0;
    in.resolve=[&](std::string_view name) -> View {
        auto data=std::make_shared<Data>();
        if (name=="vs-t0") {
            data->bufferBytes=128;
            data->mapped=[&]{++reads;return std::span<const unsigned char>{};};
            return {data};
        }
        if (name!="ps-t0" && name!="ps-t1") return {};
        data->image=true;
        if (name=="ps-t0") data->layers=6;
        return {data};
    };
    const auto props=vm.execute(in);
    CHECK(!props.failed && props.draws.size()==1);
    const auto &file=props.draws.front().slots.vb[1];
    CHECK(file.data && !file.data->bytes && get("fileBytes")==8);
    CHECK(get("unmapped")==128 && reads==0);
    CHECK(get("plain")==1 && get("volume")==-4 && get("declared")==2 && get("buffer")==-4);
    CHECK(get("absent")==-2 && get("unknown")==-1 && get("game")==6);
    CHECK(get("alias")==6 && get("copy")==6 && get("override")==3);
    CHECK(get("single")==1 && get("capacity")==4 && get("dynamic")==5 && get("same")==1);
    CHECK(get("wrapped")==3 && get("length")==8 && get("sameItem")==1);
    CHECK(get("miss")==-1 && get("hit")==0 && get("ordinary")==-2 && get("pipeline")==-3);
    in.hash=0x1234567b;
    CHECK(vm.execute(in).failed);
}
