#include "rig/identity.h"
#include <iostream>
#include <limits>

namespace {
using namespace ef::rig;
using enum IdentityReason;
using Frame=std::uint64_t;
#define CHECK(x) do {if (!(x)) {std::cerr<<__func__<<" line "<<__LINE__<<": "<<#x<<"\n";return false;}} while(0)

Observation point(float x,std::uint32_t part=0,std::uint64_t owner=1) {
    return {std::array{x,0.f,0.f},part,owner};
}

Identity one(IdentityPool &pool,Frame frame,Observation observation,float scale=1) {
    Identity found;
    pool.resolve(frame,{&observation,1},{&found,1},scale);
    return found;
}

bool read_only_batch() {
    IdentityPool pool;
    CHECK(pool.reset({.slots=2,.minComponents=2,.expiryFrames=2}));
    auto peek=[&](Frame frame,Observation p,float scale=1) {
        Identity id;
        pool.lookup(frame,{&p,1},{&id,1},scale);
        return id;
    };
    CHECK(!peek(0,point(1)).slot);
    const auto original=one(pool,1,point(1));
    CHECK(!peek(2,point(1,1)).slot);
    CHECK(!one(pool,2,point(1)).slot);
    CHECK(one(pool,2,point(1,1)).slot==0);
    CHECK(peek(3,point(1.25f)).generation==original.generation);
    CHECK(!peek(3,point(1.5f)).slot); // the lookup did not move the centre
    CHECK(peek(3,point(1,0,2)).reason==OwnerConflict);
    CHECK(peek(4,point(1)).slot==0);
    CHECK(!peek(5,point(1)).slot); // or refresh the lifetime
    CHECK(one(pool,5,point(1)).reason==Expired);
    CHECK(!one(pool,5,point(2)).slot);
    CHECK(one(pool,6,point(1,1)).slot==0 && one(pool,6,point(2,1)).slot==1);
    CHECK(peek(6,point(1.5f),2).reason==Ambiguous);
    std::array<Observation,2> inputs{point(1),point(1)};
    std::array<Identity,2> outputs{};
    CHECK(pool.lookup(6,inputs,outputs) && outputs[0].reason==Ambiguous && outputs[1].reason==Ambiguous);
    return true;
}

bool threshold_and_expiry() {
    IdentityPool pool;
    CHECK(pool.reset({.minComponents=3}));
    auto a=one(pool,255,point(0));
    CHECK(!a.slot && a.reason==Pending);
    CHECK(!one(pool,255,point(0,16)).slot); // Same low four bits.
    CHECK(!one(pool,255,point(0,1)).slot);
    CHECK(!one(pool,256,point(0,1)).slot);
    auto known=one(pool,256,point(0,2));
    CHECK(known.slot==0u && known.reason==Confirmed && known.generation==a.generation);
    CHECK(one(pool,257,point(0)).reason==Reused);
    CHECK(one(pool,258,point(0)).slot==0u);
    auto expired=one(pool,260,point(0,4));
    CHECK(!expired.slot && expired.reason==Expired && expired.generation!=known.generation);
    CHECK(!one(pool,260,point(0,5)).slot);
    CHECK(!one(pool,260,point(0,6)).slot); // No confirmation on first frame.
    CHECK(one(pool,261,point(0,6)).slot==0u);
    CHECK(one(pool,260,point(0)).reason==StaleFrame);
    CHECK(one(pool,262,point(0)).reason==Reused);
    return true;
}

bool movement_and_owner() {
    IdentityPool pool;
    CHECK(pool.reset({.slots=2,.minComponents=1}));
    CHECK(!one(pool,0,point(-.001f)).slot); // floor -> cell -1.
    CHECK(one(pool,1,point(.25f)).slot==0u); // boundary is inclusive
    CHECK(one(pool,2,point(.875f),1.5f).slot==0u); // ceil(3 * 1.5)
    CHECK(one(pool,3,point(.625f),.5f).slot==0u);
    CHECK(one(pool,3,point(.625f,0,2)).reason==OwnerConflict);
    CHECK(one(pool,3,point(.625f+512)).reason==Pending); // packed x aliases, full position does not
    CHECK(one(pool,3,point(100)).reason==Full);
    CHECK(one(pool,4,point(.625f)).slot==0u);
    CHECK(one(pool,4,point(.625f+512)).slot==1u);
    return true;
}

bool batch_order_and_conflicts() {
    IdentityPool pool;
    CHECK(pool.reset({.slots=2,.minComponents=1}));
    std::array input{point(-.25f),point(.25f)};
    std::array<Identity,2> results;
    CHECK(pool.resolve(10,input,results));
    CHECK(!results[0].slot && !results[1].slot);
    std::swap(input[0],input[1]);
    CHECK(pool.resolve(11,input,results));
    CHECK(results[0].slot==1u && results[1].slot==0u);
    CHECK(one(pool,11,point(0)).reason==Ambiguous);
    input={point(.25f),point(.25f)};
    CHECK(pool.resolve(11,input,results));
    for (auto &r:results) CHECK(!r.slot && r.reason==Ambiguous);
    input={point(-.25f),point(-.125f)};
    CHECK(pool.resolve(11,input,results));
    for (auto &r:results) CHECK(!r.slot && r.reason==Ambiguous);
    CHECK(one(pool,12,point(.125f)).slot==1u); // unique nearest
    CHECK(one(pool,12,point(-.25f)).slot==0u);
    CHECK(pool.reset({.slots=2,.minComponents=1}));
    input={point(0,1,4),point(0,1,5)};
    CHECK(pool.resolve(20,input,results));
    for (auto &r:results) CHECK(r.reason==Ambiguous);
    CHECK(!one(pool,21,point(0,1,4)).slot); // conflict did not seed either track
    return true;
}

bool live_capacity() {
    IdentityPool pool;
    CHECK(pool.reset({.slots=2,.minComponents=1}));
    CHECK(!one(pool,1,point(0)).slot);
    auto resident=one(pool,2,point(0));
    CHECK(resident.slot==0u);
    std::array input{point(0),point(4),point(8)};
    std::array<Identity,3> result;
    CHECK(pool.resolve(3,input,result));
    CHECK(result[0].slot==0u && result[0].generation==resident.generation);
    CHECK(result[1].reason==Full && result[2].reason==Full);
    // A competing owner cannot refresh the incumbent's expiration clock.
    CHECK(one(pool,4,point(0,0,2)).reason==OwnerConflict);
    auto next=one(pool,5,point(0,0,2));
    CHECK(!next.slot && next.reason==Expired && next.generation!=resident.generation);
    CHECK(one(pool,6,point(0,0,2)).slot==0u);
    return true;
}

bool missing_and_timeout() {
    IdentityPool pool;
    CHECK(!pool.reset({.minComponents=17}));
    CHECK(!pool.reset({.cellSize=0}));
    CHECK(!pool.reset({.slots=0}));
    CHECK(pool.reset({.minComponents=2,.timeoutFrames=2}));
    auto invalid=point(0);
    invalid.owner.reset();
    CHECK(!one(pool,0,invalid).slot);
    CHECK(one(pool,0,point(std::numeric_limits<float>::infinity())).reason==Unknown);
    CHECK(one(pool,0,point(std::numeric_limits<float>::quiet_NaN())).reason==Unknown);
    CHECK(one(pool,0,point(std::numeric_limits<float>::max())).reason==Unknown);
    CHECK(one(pool,0,{}).reason==Unknown);
    CHECK(!one(pool,0,point(0)).slot);
    CHECK(!one(pool,1,point(0)).slot);
    CHECK(one(pool,2,point(0)).reason==TimedOut);
    CHECK(one(pool,3,point(0,1)).reason==Pending);
    CHECK(one(pool,5,point(0)).reason==Expired);
    CHECK(!one(pool,6,point(0)).slot);
    CHECK(one(pool,7,point(0,1)).reason==Confirmed); // threshold before timeout
    CHECK(pool.reset({.expiryFrames=300}));
    CHECK(!one(pool,255,point(0)).slot);
    CHECK(one(pool,509,point(0)).reason==Pending);
    CHECK(one(pool,510,point(0)).reason==TimedOut);
    CHECK(one(pool,511,point(0,1)).reason==Pending);
    Identity invalidResult{0,Reused,1};
    CHECK(!pool.resolve(7,{},std::span(&invalidResult,1)));
    CHECK(!invalidResult.slot);
    CHECK(pool.reset({.minComponents=1,.refreshOnRead=false}));
    CHECK(!one(pool,1,point(0)).slot);
    CHECK(one(pool,2,point(0)).slot==0u);
    CHECK(one(pool,3,point(0)).slot==0u);
    CHECK(one(pool,4,point(0)).reason==Expired);
    return true;
}

bool partly_visible_teammate() {
    IdentityPool pool;
    CHECK(pool.reset({.minComponents=3}));
    for (Frame f=0;f<2000;++f) CHECK(!one(pool,f,point(0,4)).slot);
    CHECK(one(pool,2000,point(0,4)).reason==TimedOut);
    CHECK(one(pool,2000,point(0,0,2)).reason==OwnerConflict);
    CHECK(one(pool,2000,point(0,0)).reason==Pending);
    CHECK(!one(pool,2000,point(0,1)).slot);
    CHECK(!one(pool,2001,point(0,1)).slot); // old face bit was discarded
    CHECK(one(pool,2001,point(0,2)).reason==Confirmed);
    CHECK(one(pool,2002,point(0,4)).reason==Reused);
    return true;
}
}
int main() {
    return read_only_batch() && threshold_and_expiry() && movement_and_owner() && batch_order_and_conflicts() && live_capacity() && missing_and_timeout() && partly_visible_teammate()?0:1;
}
