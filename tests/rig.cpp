#include "rig/skeleton.h"
#include <cstring>
#include <iostream>
#include <limits>

namespace {
using namespace ef::rig;
using ef::Bytes;
using ef::View;
using ef::u32;
#define CHECK(x) do { if (!(x)) { std::cerr<<__func__<<":"<<__LINE__<<" " #x "\n";return false; } } while (0)

View buffer(size_t size) {
    View v{std::make_shared<ef::Data>()};
    v.data->bytes=std::make_shared<Bytes>(size);
    return v;
}
template<class T>
void put(const View &v,size_t offset,T value) {
    std::memcpy(v.write().data()+offset,&value,sizeof(value));
}
template<class T>
View indices(std::initializer_list<T> map) {
    auto v=buffer(map.size()*sizeof(T));
    v.data->format=sizeof(T)==1?"r8_uint":sizeof(T)==2?"r16_uint":"r32_uint";
    v.data->stride=sizeof(T);
    std::memcpy(v.write().data(),map.begin(),map.size()*sizeof(T));
    return v;
}
void matrix(const View &v,u32 row,float value) {
    for (u32 i=0;i<12;++i) put(v,16*row+i*4,value+float(i));
}
bool matches(const View &v,u32 row,float value,float scale=1) {
    const auto b=v.read();
    if (b.size()<(size_t(row)+3)*16) return false;
    for (u32 i=0;i<12;++i) {
        float x;
        std::memcpy(&x,b.data()+16*row+4*i,4);
        if (x!=(value+float(i))*scale) return false;
    }
    return true;
}

Input rolling_input() {
    Input in{};
    in.source=Source::Rolling;
    in.slot=0;
    // The bound view starts partway through its buffer. The selected instance
    // is the second record even though its resolved palette slot is zero.
    in.config=buffer(16+2*256);
    in.config.offset=16;
    in.drawIndex=1;
    put(in.config,256+80,1536u);
    put(in.config,256+84,1552u);
    in.matrices=buffer(1561*16);
    matrix(in.matrices,1539,1);
    matrix(in.matrices,1542,21);
    matrix(in.matrices,1555,41);
    matrix(in.matrices,1558,61);
    return in;
}

bool merging() {
    Skeleton rig;
    auto fine=indices<uint8_t>({1,0});
    View direct;
    direct.original=-2;
    CHECK(rig.reset({4,2,{{1,2,{fine,indices<uint16_t>({0,0}),direct}},{3,1,{indices<u32>({1})}}}}));
    put(fine,0,uint8_t(0)); // A later caller edit cannot change the installed remap.
    auto in=rolling_input();
    const auto config=*in.config.data->bytes,source=*in.matrices.data->bytes;
    in.lod=2;
    in.scale=.5f;
    const auto coarse=rig.update(in);
    CHECK(coarse.status==Status::Imported && coarse.currentRow==1536 && coarse.historyRow==1548);
    const auto first=rig.record();
    CHECK(first.size()==(1536+2*2*12)*16);
    CHECK(matches(first,1539,1,.5f) && matches(first,1542,21,.5f));
    CHECK(matches(first,1551,41,.5f) && matches(first,1554,61,.5f));
    CHECK(matches(first,1536,0,0) && matches(first,1545,0,0));
    CHECK(rig.update(in).status==Status::Reused && rig.record().data==first.data);
    in.lod=1;
    CHECK(rig.update(in).status==Status::Imported);
    CHECK(matches(rig.record(),1542,1,.5f));
    in.lod=0;
    CHECK(rig.update(in).status==Status::Imported);
    const auto best=rig.record();
    CHECK(matches(best,1539,21,.5f) && matches(best,1551,61,.5f));
    CHECK(matches(first,1539,1,.5f)); // Already emitted packets retain their bytes.
    in.lod=2;
    auto reuse=rig.update(in);
    CHECK(reuse.status==Status::Reused && reuse.lod==0 && rig.record().data==best.data);
    in.slot=1;
    in.scale=2;
    auto second=rig.update(in);
    CHECK(second.status==Status::Imported && second.currentRow==1560 && second.historyRow==1572);
    CHECK(matches(rig.record(),1563,1,2) && matches(rig.record(),1575,41,2));
    in.slot=0;
    in.component=1;
    in.lod=0;
    CHECK(rig.update(in).status==Status::Imported);
    CHECK(matches(rig.record(),1545,21,2) && matches(rig.record(),1557,61,2));
    CHECK(matches(rig.record(),1539,21,.5f) && matches(rig.record(),1563,1,2));
    in.frame=1;
    in.component=0;
    in.lod=2;
    CHECK(rig.update(in).status==Status::Imported && matches(rig.record(),1539,1,2));
    CHECK(*in.config.data->bytes==config && *in.matrices.data->bytes==source);
    return true;
}

bool sparse_snapshots() {
    Skeleton rig;
    CHECK(rig.reset({512,32,{{0,1,{{}}}}}));
    auto in=rolling_input();
    CHECK(rig.update(in).status==Status::Imported);
    auto first=rig.record();
    ++in.frame;
    matrix(in.matrices,1539,20);
    CHECK(rig.update(in).status==Status::Imported);
    auto second=rig.record();
    CHECK(first.data->bytes!=second.data->bytes);
    ++in.frame;
    matrix(in.matrices,1539,30);
    CHECK(rig.update(in).status==Status::Imported);
    const auto third=rig.record();
    CHECK(matches(first,1536,1) && matches(second,1536,20) && matches(third,1536,30));
    auto spare=std::weak_ptr<Bytes>(second.data->bytes);
    second={};
    ++in.frame;
    auto bad=in;
    bad.matrices.length=80;
    CHECK(rig.update(bad).status==Status::Fallback && rig.record().data==third.data);
    matrix(in.matrices,1539,40);
    CHECK(rig.update(in).status==Status::Imported);
    const auto fourth=rig.record();
    CHECK(spare.lock()==fourth.data->bytes && matches(fourth,1536,40));
    CHECK(matches(first,1536,1) && matches(third,1536,30));
    CHECK(matches(fourth,3072,41) && fourth.read().back()==0 && fourth.size()==first.size());
    // The most recent spare is still pinned by the third draw. Once the
    // first draw retires, use its allocation without disturbing the other two.
    const auto oldest=std::weak_ptr<Bytes>(first.data->bytes);
    first={};
    ++in.frame;
    matrix(in.matrices,1539,50);
    CHECK(rig.update(in).status==Status::Imported);
    const auto fifth=rig.record();
    CHECK(oldest.lock()==fifth.data->bytes && matches(fifth,1536,50));
    CHECK(matches(third,1536,30) && matches(fourth,1536,40));
    rig.clear_slot(0);
    CHECK(matches(fifth,1536,50) && matches(rig.record(),1536,0,0));
    return true;
}

bool failure_and_retry() {
    Skeleton rig;
    auto in=rolling_input();
    CHECK(rig.update(in).status==Status::Fallback && !rig.record());
    CHECK(rig.reset({2,1,{{0,2,{indices<uint16_t>({1,0}),{}}}}}));
    in.lod=1;
    CHECK(rig.update(in).status==Status::Imported);
    auto saved=rig.record();
    const auto unchanged=[&](Input bad) {
        auto result=rig.update(bad);
        return result.status==Status::Fallback && !result.reason.empty() && rig.record().data==saved.data;
    };
    auto bad=in;bad.slot.reset();CHECK(unchanged(bad));
    bad=in;bad.slot=1;CHECK(unchanged(bad));
    bad=in;bad.component=1;CHECK(unchanged(bad));
    bad=in;bad.lod=2;CHECK(unchanged(bad));
    bad=in;bad.source=Source::Unknown;CHECK(unchanged(bad));
    bad=in;bad.drawIndex=2;CHECK(unchanged(bad));
    bad=in;bad.config.length=256+84;CHECK(unchanged(bad));
    bad=in;bad.matrices=buffer(48);bad.matrices.data->stride=12;CHECK(unchanged(bad));
    bad=in;bad.scale=std::numeric_limits<float>::quiet_NaN();CHECK(unchanged(bad));
    in.lod=0;
    bad=in;bad.matrices.length=1558*16;
    CHECK(rig.update(bad).reason=="history-remap-range" && rig.record().data==saved.data);
    bad=in;bad.config.length=256+84;CHECK(unchanged(bad));
    bad=in;bad.drawIndex=0;CHECK(unchanged(bad)); // Both offsets are implicit.
    CHECK(rig.update(in).status==Status::Imported && matches(rig.record(),1536,21));
    std::weak_ptr<ef::Data> config=in.config.data,source=in.matrices.data;
    bad={};in={};
    CHECK(config.expired() && source.expired());
    saved=rig.record();
    CHECK(!rig.reset({UINT32_MAX,UINT32_MAX,{{0,1,{{}}}}}));
    CHECK(!rig.reset({2,1,{{1,2,{{}}}}}));
    CHECK(!rig.reset({2,1,{{0,2,{{}}},{1,1,{{}}}}}));
    CHECK(!rig.reset({2,1,{{0,2,{indices<uint8_t>({0})}}}}));
    CHECK(rig.record().data==saved.data);
    return true;
}

bool split_poses() {
    Skeleton rig;
    CHECK(rig.reset({1,2,{{0,1,{{},{},{}}}}}));
    auto in=rolling_input();
    put(in.config,256+84,0u);
    auto a=rig.update(in);
    CHECK(a.status==Status::Imported && a.mask()==1 && a.currentLod==0);
    auto pinned=rig.record();
    CHECK(rig.update(in).status==Status::Reused && rig.record().data==pinned.data);
    CHECK(!rig.selected(in.frame,1,0).mask() && !rig.selected(in.frame,0,1).mask());
    // The second pass has a different current value and adds history.
    in.lod=2;
    matrix(in.matrices,1539,101);
    put(in.config,256+84,1552u);
    auto b=rig.update(in);
    CHECK(b.status==Status::Imported && b.mask()==3 && b.lod==0 && b.historyLod==2);
    CHECK(matches(rig.record(),a.currentRow,1) && matches(rig.record(),a.historyRow,41));
    CHECK(matches(pinned,a.currentRow,1) && !matches(pinned,a.historyRow,41));
    in.lod=1;
    matrix(in.matrices,1555,71);
    auto c=rig.update(in);
    CHECK(c.currentLod==0 && c.historyLod==1 && matches(rig.record(),a.historyRow,71));
    ++in.frame;
    CHECK(!rig.selected(in.frame,0,0).mask());
    put(in.config,256+80,0u);
    CHECK(rig.update(in).mask()==2);
    put(in.config,256+80,1536u);
    CHECK(rig.update(in).mask()==3 && matches(rig.record(),a.currentRow,101));
    rig.clear_slot(0);
    CHECK(!rig.selected(in.frame,0,0).mask());
    return true;
}

bool truncated_upgrade() {
    for (const u32 side:{1u,2u}) {
        Skeleton rig;
        CHECK(rig.reset({2,2,{{0,2,{{},{}}}}}));
        auto in=rolling_input();
        in.frame=12;in.lod=1;
        const auto address=256+(side==1?80:84);
        const u32 restored=side==1?1536:1552;
        CHECK(rig.update(in).mask()==3);
        auto original=rig.record();
        matrix(in.matrices,1539,101);matrix(in.matrices,1555,141);
        put(in.config,address,1553u); // one row short for the requested pair
        in.lod=0;
        auto other=in;other.slot=1;
        CHECK(rig.update(other).status==Status::Fallback);
        other=in;other.scale=2;
        CHECK(rig.update(other).status==Status::Fallback && rig.record().data==original.data);
        auto newer=rig.update(in);
        CHECK(newer.status==Status::Imported && newer.written==(3u^side) && newer.shortSource==side);
        CHECK(newer.currentLod==(side==1?1u:0u) && newer.historyLod==(side==2?1u:0u));
        CHECK(matches(rig.record(),1536,side==1?1:101) && matches(rig.record(),1542,side==2?41:141));
        CHECK(matches(original,1536,1) && matches(original,1542,41));
        auto pinned=rig.record();
        CHECK(rig.update(in).status==Status::Reused && rig.record().data==pinned.data);
        put(in.config,address,restored);
        auto repaired=rig.update(in);
        CHECK(repaired.written==side && repaired.currentLod==0 && repaired.historyLod==0);
        CHECK(matches(rig.record(),1536,101) && matches(rig.record(),1542,141));
        in.frame++;
        put(in.config,address,1553u);
        CHECK(rig.update(in).status==Status::Fallback && !rig.selected(in.frame,0,0).mask());
        put(in.config,address,restored);
        in.lod=1;
        CHECK(rig.update(in).mask()==3);
        put(in.config,256+80,1553u);put(in.config,256+84,1553u);
        in.lod=0;
        CHECK(rig.update(in).status==Status::Fallback);
        rig.clear_slot(0);
        put(in.config,address,restored);
        CHECK(rig.update(in).status==Status::Fallback);
    }
    return true;
}

bool constant_and_history() {
    Skeleton rig;
    CHECK(rig.reset({1,1,{{0,1,{{}}}}}));
    Input in{};
    in.source=Source::Constant;
    in.slot=0;
    in.config=buffer(24*16);
    // The constant-buffer importer uses floats and a four-row header.
    put(in.config,4,10.f);put(in.config,8,2.f);
    matrix(in.config,14,11);matrix(in.config,6,31);
    auto r=rig.update(in);
    CHECK(r.status==Status::Imported && r.mask()==3);
    CHECK(matches(rig.record(),r.currentRow,11) && matches(rig.record(),r.historyRow,31));
    ++in.frame;
    put(in.config,8,10.f);
    matrix(in.config,14,51);
    auto duplicate=rig.update(in);
    CHECK(duplicate.status==Status::Imported && duplicate.mask()==1);
    CHECK(matches(rig.record(),r.currentRow,51) && matches(rig.record(),r.historyRow,31));
    // Static current pose, valid history. Only the history may be imported.
    in=rolling_input();
    in.frame=2;
    put(in.config,256+80,0u);
    CHECK(rig.update(in).status==Status::Imported);
    CHECK(matches(rig.record(),r.currentRow,51) && matches(rig.record(),r.historyRow,41));
    return true;
}
}

int main() {
    return merging() && sparse_snapshots() && failure_and_retry() && constant_and_history() &&
        split_poses() && truncated_upgrade()?0:1;
}
