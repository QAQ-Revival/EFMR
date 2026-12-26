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
}
