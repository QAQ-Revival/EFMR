#include "efmi/core_kernels.h"
#include "script/vm/machine.h"
#include "efmi/small_kernels.h"
#include "vulkan/frame/frame_clock.h"
#include "vulkan/frame/frame_trace.h"
#include "vulkan/draw/depth_probe.h"
#include "vulkan/draw/pose_sample.h"
#include "vulkan/draw/mesh_cache.h"
#include "vulkan/draw/history_streams.h"
#include "vulkan/resources/upload_ranges.h"
#include "vulkan/resources/index_uploads.h"
#include <cstring>
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << "Check failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)

static ef::View allocate(size_t bytes) {
    ef::View v{std::make_shared<ef::Data>()};
    v.data->bytes=std::make_shared<ef::Bytes>(bytes);
    return v;
}
template<class T> T &word(ef::View &v, size_t i) {
    return reinterpret_cast<T *>(v.data->bytes->data())[i];
}
int main() {
    {
        ef::IndexUploads indices;
        const size_t start=128ull<<20;
        indices.fill(start+4,8,0x22114433);
        CHECK(indices.read(start,6).empty());
        indices.write(start,ef::Bytes{0,0,1,0});
        CHECK(indices.read(start,12).size()==12 && indices.read(start+8,2)[1]==0x44);
        auto other=indices;
        other.invalidate(start+3,5);
        CHECK(other.read(start,4).empty() && other.read(start+8,4).size()==4);
        other.write(start+3,ef::Bytes{4,5,6,7,8});
        CHECK(other.read(start,12)[4]==5 && indices.read(start,12)[4]==0x33);
        other.fill(start+8,4,0);
        CHECK(other.read(start,12)[10]==0 && indices.read(start,12)[10]==0x11);
    }
    ef::SampledDepth depth;
    using D=ef::SampledDepth;
    const unsigned dynamic=(1u<<D::Write)|(1u<<D::Compare);
    depth.update(11,D::Write,0);
    CHECK(depth.get(11,dynamic,D::Test,1)==1 && depth.get(11,dynamic,D::Write,1)==0);
    CHECK(depth.get(11,dynamic,D::Compare,3)==-1);
    depth.update(11,D::Compare,6);
    CHECK(depth.get(11,dynamic,D::Compare,3)==6 && depth.get(11,dynamic,D::Write,1)==0);
    CHECK(depth.get(12,dynamic,D::Compare,3)==-1);
    depth.update(12,D::Write,1);
    CHECK(depth.get(12,dynamic,D::Compare,3)==-1 && depth.get(12,dynamic,D::Write,0)==1);
    // Two unsignalled batches may be portions of a single game frame.
    // An asynchronous presentation must not split its depth and colour passes.
    ef::FrameClock generated;
    CHECK(!generated.before_script(1));
    generated.submission(1,200,2,true,false);
    generated.submission(1,0,2,false,true,23); // unrelated queue
    CHECK(!generated.before_script(3));
    CHECK(!generated.present(4));
    generated.submission(1,800,5,true,true);
    CHECK(generated.before_script(6)); // next frame starts before present
    CHECK(!generated.present(7));
    generated.submission(2,8,8,false,true); // overlay
    CHECK(!generated.present(9) && !generated.before_script(10));
    generated.submission(1,900,11,true,true);
    CHECK(generated.present(12));
    CHECK(!generated.present(13) && !generated.present(14));
    CHECK(!generated.before_script(15));
    generated.submission(1,500,16,true,false);
    generated.submission(1,0,17,false,true);
    CHECK(generated.before_script(18) && !generated.present(19));
    CHECK(generated.handoffs==2);
    CHECK(generated.marker(9,20));
    generated.submission(1,500,21,true,true);
    CHECK(!generated.before_script(22) && !generated.present(23));
    CHECK(generated.marker(10,24));
    ef::FrameClock resumed;
    CHECK(!resumed.before_script(10));
    resumed.submission(1,600,11,true,true,8,resumed.lastScript);
    CHECK(resumed.present(12));
    CHECK(!resumed.before_script(13)); // depth recording begins
    const auto early=resumed.lastScript;
    CHECK(!resumed.before_script(14)); // later command buffer has begun
    resumed.submission(1,350,15,true,true,8,early);
    CHECK(resumed.late==1 && !resumed.present(650)); // restoring focus after a pause
    CHECK(!resumed.before_script(651)); // colour must keep the depth frame
    resumed.submission(1,340,652,true,true,8,resumed.lastScript);
    CHECK(resumed.before_script(653));
    resumed.submission(1,690,654,true,true,8,resumed.lastScript);
    CHECK(resumed.before_script(655)); // two complete frames before presentation
    CHECK(!resumed.present(656) && !resumed.before_script(657));
    CHECK(resumed.present(2700)); // abandoned recording cannot stall script input
    ef::FrameTrace trace;
    std::vector<ef::FrameTrace::Sample> timeline;
    auto record=[&](const auto &s){timeline.push_back(s);};
    trace.focus(true);
    for (unsigned frame=1;frame<=8;++frame) {
        trace.submit(true);
        trace.present(false);
        trace.pass(5,9,20,101,false);
        trace.pass(5,9,20,101,true);
        CHECK(!trace.finish(frame,'P',record));
    }
    CHECK(timeline.empty());
    trace.focus(false);
    trace.present(true);
    trace.pass(5,9,20,101,false);
    trace.pass(5,9,20,102,false);
    trace.pass(5,9,20,101,true);
    trace.pass(6,9,20,103,true); // independent depth target
    CHECK(trace.finish(9,'D',record));
    CHECK(timeline.size()==7 && timeline.front().frame==3 && timeline.front().paired==1);
    CHECK(timeline.back().focusChange && timeline.back().during==1 && timeline.back().mismatches==1 &&
        timeline.back().example==9 && timeline.back().unpaired==1);
    for (unsigned frame=10;frame<=11;++frame) {
        for (int j=0;j<4;++j) trace.present(false);
        CHECK(trace.finish(frame,'P',record)==(frame==11));
    }
    CHECK(timeline.back().rateChange && timeline.back().multi);
    for (unsigned frame=12;frame<=14;++frame) {
        trace.present(false);
        CHECK(trace.finish(frame,'P',record)==(frame==14));
    }
    CHECK(timeline.back().rateChange && !timeline.back().multi);
    {
        // A lasting mismatch asks for draw samples once, another mesh again.
        ef::FrameTrace lasting;
        auto finish=[&](unsigned frame,unsigned mesh) {
            lasting.present(false);
            lasting.pass(5,mesh,20,101,false);
            lasting.pass(5,mesh,20,102,true);
            return lasting.finish(frame,'P',[](const auto &){});
        };
        CHECK(finish(1,9) && !finish(2,9) && !finish(300,9) && !finish(301,9));
        CHECK(finish(302,10) && !finish(303,11) && finish(542,11) && !finish(900,10));
    }
    ef::Slots model;
    model.wideBlend=true;
    model.ib=allocate(4);model.ib.data->stride=2;
    word<uint16_t>(model.ib,1)=1;
    model.vb[0]=allocate(32);model.vb[0].data->stride=16;
    model.vb[3]=model.vb[0].copy();
    model.vb[2]=allocate(32);model.vb[2].data->stride=16;
    for (int i=0;i<4;++i) word<uint16_t>(model.vb[2],12+i)=1;
    model.vsCB[2]=allocate(256);
    word<unsigned>(model.vsCB[2],20)=1536;
    word<unsigned>(model.vsCB[2],21)=1600;
    model.vs[0]=allocate(1620*16);
    auto sample=[&] {
        ef::PoseSample result;
        result.add({model,ef::Draw{1,1,0},1,0},2,8,{});
        return result;
    };
    const auto firstPose=sample();
    CHECK(firstPose.vertices==1 && firstPose.positions==firstPose.history && firstPose.matrices==4 && firstPose.oldMatrices==4);
    model.vs[0].write()[1539*16]=1;
    CHECK(sample().current==firstPose.current);
    model.vs[0].write()[1542*16]=2;
    model.vb[0].write()[16]=1;
    const auto moved=sample();
    CHECK(moved.current!=firstPose.current && moved.previous==firstPose.previous);
    CHECK(moved.positions!=firstPose.positions && moved.history==firstPose.history);
    word<unsigned>(model.vsCB[2],20)=1533;
    CHECK(sample().matrices==4 && sample().current!=moved.current);
    word<unsigned>(model.vsCB[2],20)=0;
    CHECK(sample().matrices==0 && sample().oldMatrices==4);
    auto original=model.ib.read().subspan(2);
    ef::Slots deformed;
    deformed.vb[0]=model.vb[0];
    ef::Packet native{deformed,ef::Draw{1,27,0},1,0};
    ef::PoseSample part;
    part.add(native,2,UINT32_MAX,{original,2,27},true);
    CHECK(part.vertices==1 && part.positions==moved.positions && part.history==part.positions);
    part.add(native,2,UINT32_MAX,{original,2,28});
    CHECK(part.vertices==1);
    ef::UploadRanges ranges;
    std::array<unsigned char,1024> page;
    page.fill(255);
    ef::Bytes seed(800,42);
    CHECK(ranges.put(page.data(),0,1024,seed)==1024 && page.back()==0);
    ranges.rewind();
    seed.resize(64);
    CHECK(ranges.put(page.data(),0,1024,seed)==800 && page[799]==0 && page[63]==42);
    ranges.rewind();
    CHECK(ranges.put(page.data(),0,1024,seed)==64);
    ranges.rewind();
    // A different reservation order must not expose a preceding upload.
    CHECK(ranges.put(page.data(),0,256,seed)==256);
    CHECK(ranges.put(page.data(),256,768,seed)==768);
    ranges.rewind();
    CHECK(ranges.put(page.data(),0,1024,{})==1024 && page[256]==0 && page[0]==0);
    {
        // Slots of one size keep what they hold, used this time or not.
        ef::UploadRanges slots;
        page.fill(255);
        for (size_t i=0;i<4;++i) CHECK(slots.put(page.data(),i*256,256,seed)==256);
        slots.rewind(true);
        CHECK(slots.put(page.data(),0,256,seed)==64);
        slots.rewind(true);
        const ef::Bytes little(8,9);
        for (size_t i=0;i<4;++i) CHECK(slots.put(page.data(),i*256,256,little)==64);
        for (size_t i=0;i<1024;++i) CHECK(page[i]==(i%256<8?9:0));
    }
    {
        ef::UploadRanges history;
        ef::Bytes gpu(8192,0xcd),source(4097,7);
        size_t saved=0;
        auto upload=[&](size_t offset,bool compare=true) {
            history.rewind();
            auto written=history.put(gpu.data(),offset,5120,source,compare?8192:0,&saved);
            if (!std::equal(source.begin(),source.end(),gpu.begin()+offset) ||
                !std::all_of(gpu.begin()+offset+source.size(),gpu.begin()+offset+5120,[](auto b){return b==0;}))
                return SIZE_MAX;
            return written;
        };
        CHECK(upload(0)==5120 && saved==0);
        CHECK(upload(0)==0 && saved==4097);
        source[1023]=4;source[4096]=5;
        CHECK(upload(0)==1025 && saved==3072);
        source.resize(2048);
        CHECK(upload(0)==2049 && saved==2048);
        source.resize(4097,7);
        CHECK(upload(0)==2049);
        CHECK(upload(256)==5120 && saved==0);
        CHECK(upload(256,false)==4097 && saved==0);
        gpu[256]=42;
        CHECK(upload(256)==4097 && saved==0);
        CHECK(upload(256)==0 && saved==4097);
        // Two adjacent dirty blocks, a gap and a partial final run.
        for (size_t i:{0,1024,3072,4096}) ++source[i];
        CHECK(upload(256)==3073 && saved==1024);
        CHECK(upload(256)==0 && saved==4097);
        // A short pose still needs one allocation page. Retain that page
        // so repeating the prefix can skip the write.
        source.resize(64);
        CHECK(upload(256)==4097 && history.memory()==4096);
        CHECK(upload(256)==0 && saved==64);
    }
    {
        ef::UploadRanges history;
        ef::Bytes gpu(2u<<20,0xcc),source(65456,0x35);
        constexpr size_t block=1u<<20,limit=131072;
        size_t saved=0;
        auto put=[&](size_t offset,size_t budget=131072) {
            return history.put(gpu.data(),offset,block,source,budget,&saved);
        };
        CHECK(put(0)==block && put(block)==block && history.memory()==limit);
        history.rewind();
        CHECK(put(0)==0 && saved==source.size());
        history.rewind();
        CHECK(history.memory()==65536);
        history.rewind();
        source[111]=7;
        CHECK(put(0)==1024 && saved==source.size()-1024 && gpu[111]==7);
        CHECK(put(block,65536)==block && saved==0 && history.memory()==65536);
        history.rewind();
        for (size_t i=0;i<source.size();i+=1024) ++source[i];
        CHECK(put(0)==source.size() && saved==0 && history.memory()==0);
        for (unsigned i=0;i<32;++i) {
            history.rewind();
            for (size_t j=0;j<source.size();j+=1024) ++source[j];
            CHECK(put(0)==source.size() && !saved && !history.memory());
        }
        for (unsigned i=0;i<31;++i) {
            history.rewind();
            ++source[0];
            CHECK(put(0)==source.size() && !saved && !history.memory() && gpu[0]==source[0]);
        }
        history.rewind();
        CHECK(put(0)==source.size() && history.memory()==65536);
        history.rewind();
        CHECK(put(0)==0 && saved==source.size());
        history.rewind();
        CHECK(put(0,0)==source.size() && !history.memory());
        CHECK(std::equal(source.begin(),source.end(),gpu.begin()));
        CHECK(std::all_of(gpu.begin()+source.size(),gpu.begin()+block,[](auto b){return !b;}));
    }
    {
        ef::UploadBudget cache;
        constexpr size_t mib=1u<<20;
        CHECK(cache.allowance(1,0,mib)==4*mib);
        cache.account(0,3*mib);
        CHECK(cache.allowance(1,0,mib)==mib && cache.allowance(1,3*mib,mib)==4*mib);
        cache.account(0,mib);
        CHECK(cache.allowance(1,0,mib)==0);
        cache.account(3*mib,0);
        CHECK(cache.allowance(1,0,mib)==0 && cache.memory()==mib);
        CHECK(cache.allowance(2,0,6*mib)==63*mib);
        cache.account(0,6*mib);
        CHECK(cache.allowance(2,mib,mib)==mib);
        cache.account(7*mib,0);
        CHECK(!cache.memory());
    }
    ef::FrameClock clock;
    ef::FrameTimes times;
    uint64_t t=1000000;
    times.note(t);
    for (int i=100;i>=1;--i) times.note(t+=i*1000000ull);
    auto percentiles=times.report();
    CHECK(percentiles[0]==50 && percentiles[1]==95 && percentiles[2]==99);
    CHECK(percentiles[3]==10);
    times.note(t+10000000);
    CHECK(times.report()[0]==10 && times.report()[0]==0);
    t+=10000000;
    for (unsigned i=0;i<198;++i) times.note(t+=10000000);
    times.note(t+=15000000);
    times.note(t+=25000000);
    percentiles=times.report();
    CHECK(percentiles[2]==10 && percentiles[3]==50 && times.report()[3]==0);
    clock.submission(1,1200,10);
    CHECK(clock.present(11));
    clock.drew=true;
    clock.submission(2,6,12);
    CHECK(!clock.present(13) && !clock.present(14));
    clock.submission(1,1100,16);
    CHECK(clock.present(17));
    CHECK(clock.marker(10,18) && !clock.marker(10,19) && !clock.present(20));
    CHECK(clock.marker(11,22));
    clock.drew=true;
    CHECK(clock.present(600));
    auto uv=allocate(16);
    uv.data->stride=8;
    word<unsigned>(uv,2)=42;
    auto padded=uv.repack(12);
    CHECK(padded.size()==24 && word<unsigned>(padded,2)==0 && word<unsigned>(padded,3)==42);
    CHECK(uv.repack(12).data==padded.data && *padded.repack(8).data->bytes==*uv.data->bytes);
    CHECK(uv.repack(20).size()==40);
    struct Mesh {size_t bytes;unsigned first;};
    ef::MeshCache<Mesh> meshes;
    auto upload=[](const ef::Data &d){return std::make_shared<Mesh>(d.bytes->size(),d.bytes->front());};
    auto live=allocate(65536);
    auto first=live.record();
    CHECK(!meshes.find(first,1,upload) && !meshes.find(first,1,upload));
    auto held=meshes.find(first,2,upload);
    CHECK(held && meshes.find(first,3,upload)==held && meshes.hits==1);
    live.write()[0]=8;
    first={};
    meshes.expire(4);
    CHECK(!meshes.bytes && held->first==0 && !meshes.find(live.record(),4,upload));
    CHECK(meshes.find(live.record(),5,upload)->first==8);
    meshes.expire(125);
    CHECK(!meshes.bytes && meshes.items.empty());
    {
        // A brow-like layout: vb3 repeats vb0's position, nothing else.
        struct Attribute {unsigned location,binding,format,offset;};
        const Attribute brow[]{{0,0,106,0},{1,0,106,12},{2,0,109,24},{3,1,103,0},{7,3,106,0}};
        const Attribute colour[]{{0,0,106,0},{7,3,37,0}};
        const Attribute plain[]{{0,0,106,0},{1,1,103,0}};
        CHECK(ef::HistoryStreams::mirrored(brow,3,0));
        CHECK(!ef::HistoryStreams::mirrored(colour,3,0) && !ef::HistoryStreams::mirrored(plain,3,0));
        ef::HistoryStreams history;
        const ef::HistoryStreams::Key key{0x7289c46d,0,1878,0,1878,40,0};
        const ef::HistoryStreams::Instance a{{1,0},{2,0}},b{{1,4096},{2,4096}};
        auto script=allocate(800);
        word<float>(script,0)=1;
        auto f1=script.record();
        CHECK(!history.exchange(1,key,a,f1).data);
        // The script's next result: last frame's version, in every pass.
        reinterpret_cast<float *>(script.write().data())[0]=2;
        auto f2=script.record();
        CHECK(!ef::HistoryStreams::same(f1,f2));
        auto last=history.exchange(2,key,a,f2);
        CHECK(last.data==f1.data && word<float>(last,0)==1 && history.exchange(2,key,a,f2).data==f1.data);
        // An unchanged result is the same version: no new upload needed.
        CHECK(ef::HistoryStreams::same(history.exchange(3,key,a,script.record()),f2));
        // Another game instance of the mesh hides both frames' history.
        CHECK(history.exchange(4,key,a,f2).data && !history.exchange(4,key,b,f2).data && !history.exchange(4,key,a,f2).data);
        CHECK(!history.exchange(5,key,a,f2).data && history.exchange(6,key,a,f2).data);
        // Another window size or a skipped frame is unknown history.
        CHECK(!history.exchange(7,key,a,allocate(400)).data && !history.exchange(9,key,a,f2).data);
        CHECK(history.exchange(10,key,a,f2).data && history.previous.size()==1);
        // A new instance arrives first. It cannot borrow a's old positions.
        CHECK(!history.exchange(11,key,b,f1).data && !history.exchange(11,key,a,f2).data);
        CHECK(!history.exchange(12,key,a,f1).data);
        const ef::HistoryStreams::Instance rotated{{3,0},{1,0}};
        CHECK(history.exchange(13,key,rotated,f2).data==f1.data);
        CHECK(!history.exchange(14,key,{{4,0},{5,0}},f2).data);
    }
    auto saved=uv.record(), copy=uv.copy();
    CHECK(saved.data==uv.record().data && saved.read().data()==uv.read().data());
    uv.write()[8]=17;
    CHECK(saved.read()[8]==42 && copy.read()[8]==42 && uv.repack(12).read()[12]==17);
    ef::Compute cs;
    CHECK(ef::core_kernel("Shaders/ShapeKEYSetter.hlsl")==ef::CoreKernel::SetShape);
    CHECK(ef::core_kernel("SkapeKeySetter.hlsl")==ef::CoreKernel::SetShape);
    CHECK(ef::core_kernel("ShapeKeySetter.hlsli")==ef::CoreKernel::Unknown);
    cs.groups = {8,1,1};
    cs.uav[0] = allocate(1600*16);
    cs.uav[0].data->zeroFrom=0;
    CHECK(ef::core_dispatch("MergedSkeleton_BoneDataInitializer.hlsl",cs));
    CHECK(cs.uav[0].data->zeroFrom==512*48);
    for (unsigned i=0;i<512*12;++i)
        CHECK(word<float>(cs.uav[0],i)==((i%12)%5==0?1.f:0.f));
    CHECK(word<float>(cs.uav[0],511*12+10)==1 && word<float>(cs.uav[0],511*12+11)==0);
    cs.cb[0] = allocate(256);
    cs.inputs[0] = allocate(1600*16);
    cs.inputs[1] = allocate(2);
    cs.inputs[1].data->stride=2;
    word<uint16_t>(cs.inputs[1],0)=1;
    word<unsigned>(cs.cb[0],20)=1536;
    word<unsigned>(cs.cb[0],21)=1548;
    word<float>(cs.inputs[0],1542*4)=5;
    word<float>(cs.inputs[0],1554*4)=7;
    cs.params={1,1,1,2,5,1536,12};
    CHECK(ef::core_dispatch("MergedSkeleton_BoneDataImporter_RollingBuffer.hlsl",cs));
    CHECK(cs.uav[0].data->zeroFrom==1554*16);
    CHECK(word<float>(cs.uav[0],1539*4)==10 && word<float>(cs.uav[0],1551*4)==14);
    cs.inputs[1]=allocate(6);
    cs.inputs[1].data->stride=2;
    word<uint16_t>(cs.inputs[1],0)=1;word<uint16_t>(cs.inputs[1],1)=2;
    word<float>(cs.inputs[0],1545*4+11)=13;word<float>(cs.inputs[0],1539*4)=17;
    word<float>(cs.inputs[0],1557*4+11)=19;word<float>(cs.inputs[0],1551*4)=23;
    cs.params={0,3,1,.5f,5,1536,12};
    CHECK(ef::core_dispatch("MergedSkeleton_BoneDataImporter_RollingBuffer.hlsl",cs));
    CHECK(word<float>(cs.uav[0],1536*4)==2.5f && word<float>(cs.uav[0],1539*4+11)==6.5f && word<float>(cs.uav[0],1542*4)==8.5f);
    CHECK(word<float>(cs.uav[0],1548*4)==3.5f && word<float>(cs.uav[0],1551*4+11)==9.5f && word<float>(cs.uav[0],1554*4)==11.5f);
    CHECK(cs.uav[0].data->zeroFrom==1557*16);
    auto palette=cs.uav[0].record();
    cs.uav[0].write().back()=19;
    CHECK(cs.uav[0].data->zeroFrom==SIZE_MAX && palette.data->zeroFrom==1557*16 && palette.read().back()==0);
    {
        // A rejected import can be retried by the compute backend. It must
        // see the original palette, including the current pose and zero tail.
        auto pass=cs;
        pass.cb[0]=allocate(256);
        pass.uav[0]=allocate(1600*16);
        pass.uav[0].data->zeroFrom=0;
        pass.params={0,3,0,1,5,1536,12};
        const auto shader="MergedSkeleton_BoneDataImporter_RollingBuffer.hlsl";
        auto before=pass.uav[0].record();
        auto unchanged=[&] {
            const auto &out=*pass.uav[0].data;
            return out.recorded==before.data && out.bytes==before.data->bytes &&
                   out.revision==before.data->revision && out.zeroFrom==0;
        };
        std::string_view reason="stale";
        auto rejected=[&](std::string_view expected) {
            return !ef::core_dispatch(shader,pass,nullptr,&reason) && reason==expected && unchanged();
        };
        CHECK(ef::core_dispatch(shader,pass,nullptr,&reason) && reason.empty() && unchanged());
        pass.cb[0].length=84;
        CHECK(rejected("config-range"));
        pass.cb[0].length=0;
        word<unsigned>(pass.cb[0],21)=1599;
        CHECK(rejected("history-source-range")); // Static current pose.
        word<unsigned>(pass.cb[0],20)=1599;
        CHECK(rejected("current-source-range"));
        word<unsigned>(pass.cb[0],20)=1536;
        CHECK(rejected("history-source-range"));
        word<unsigned>(pass.cb[0],21)=1548;
        pass.uav[0].length=1544*16;
        CHECK(rejected("current-target-range"));
        pass.uav[0].length=1556*16;
        CHECK(rejected("history-target-range"));
        pass.uav[0].length=0;
        auto missing=pass;
        missing.uav[0]={};
        CHECK(!ef::core_dispatch(shader,missing,nullptr,&reason) && reason=="missing-target");
        pass.inputs[0]=allocate(0);
        CHECK(rejected("unreadable-source"));
        pass.inputs[0]={};
        CHECK(rejected("missing-source"));
        pass.inputs[0]=cs.inputs[0];
        pass.params[2]=1;
        pass.inputs[1]={};
        CHECK(rejected("missing-remap"));
        pass.inputs[1]=allocate(3);
        pass.inputs[1].data->format="r8_uint";
        *pass.inputs[1].data->bytes={1,0,255};
        pass.inputs[1].length=2;
        CHECK(rejected("remap-range"));
        pass.inputs[1].length=0;
        CHECK(rejected("current-remap-range"));
        pass.inputs[1].data->bytes->back()=17;
        CHECK(rejected("history-remap-range"));
        pass.inputs[1].data->bytes->back()=2;
        CHECK(ef::core_dispatch(shader,pass,nullptr,&reason) && reason.empty());
        CHECK(word<float>(pass.uav[0],1536*4)==5 && word<float>(pass.uav[0],1539*4)==17);
        CHECK(word<float>(pass.uav[0],1548*4)==7 && word<float>(pass.uav[0],1551*4)==23);
        CHECK(pass.uav[0].data->zeroFrom==1557*16 && before.read()[1536*16]==0);

        // A reversed 32-bit remap spans more runs than the inline capacity.
        pass.params={0,65,1,1,5,0,195};
        word<unsigned>(pass.cb[0],21)=0;
        pass.inputs[0]=allocate((1539+65*3)*16);
        pass.inputs[1]=allocate(65*4);
        pass.inputs[1].data->format="r32_uint";
        for (unsigned i=0;i<65;++i) {
            word<unsigned>(pass.inputs[1],i)=64-i;
            word<unsigned>(pass.inputs[0],(1539+i*3)*4)=i+1;
        }
        CHECK(ef::core_dispatch(shader,pass));
        for (unsigned i=0;i<65;++i) CHECK(word<unsigned>(pass.uav[0],i*12)==65-i);
    }
    {
        // A CPU miss is not a failed draw when the fallback accepts it.
        ef::script::Machine vm;
        auto &program=vm.program;
        const auto id=program.intern("test");
        auto &list=program.lists[id];
        list.core=true;
        list.shader="Core/EFMI/Shaders/MergedSkeleton_BoneDataImporter_RollingBuffer.hlsl";
        list.kernel=ef::core_kernel(list.shader);
        CHECK(list.kernel==ef::CoreKernel::ImportRolling);
        const auto one=program.expr({ef::script::Code::Num,0,0,0,1.f});
        program.args.push_back({one,one,one});
        list.code.push_back({ef::script::Op::Dispatch,0});
        program.triggers[1].push_back({id,0,3,true});
        vm.cs.params[1]=1;
        bool accept=true;
        vm.dispatch=[&](const auto &,auto &){return accept;};
        CHECK(!vm.execute({1,3}).failed && program.failures.empty() && !program.stats.errors);
        accept=false;
        const auto failed=vm.execute({1,3}),retry=vm.execute({1,3});
        CHECK(failed.failed && failed.reason=="compute MergedSkeleton_BoneDataImporter_RollingBuffer.hlsl [CPU missing-config]");
        CHECK(retry.reason==failed.reason && program.stats.errors==2 && program.failures.at(failed.reason)==2);
        vm.cs.params[1]=-1;
        const auto invalid=vm.execute({1,3});
        CHECK(invalid.failed && invalid.reason.ends_with("[CPU invalid-parameter]") && program.failures.size()==2);
    }
    cs.uav[0]=allocate(256);
    cs.params={1650,0,0,12};
    word<unsigned>(cs.cb[0],21)=255;
    CHECK(ef::core_dispatch("MergedSkeleton_InstanceConfigOverrider_RollingBuffer.hlsl",cs));
    CHECK(word<unsigned>(cs.uav[0],20)==1650 && word<unsigned>(cs.uav[0],21)==255);
    cs.uav[0]=allocate(128*16);
    cs.cb[0]=allocate(128*16);
    cs.params={0,1,0,1,0,4,12};
    word<float>(cs.cb[0],1)=8;
    word<float>(cs.cb[0],2)=16;
    word<float>(cs.cb[0],12*4)=30;
    CHECK(ef::core_dispatch("MergedSkeleton_BoneDataImporter_ConstantBuffer.hlsl",cs));
    cs.params={1,0,0,12};
    CHECK(ef::core_dispatch("MergedSkeleton_InstanceConfigOverrider_ConstantBuffer.hlsl",cs));
    CHECK(word<float>(cs.uav[0],1)==8 && word<float>(cs.uav[0],16)==30);
    cs.groups={1,1,1};
    cs.params={0,.5f};
    cs.uav[3]=allocate(128*4);
    CHECK(ef::core_dispatch("SkapeKeySetter.hlsl",cs));
    cs.inputs[0]=allocate(35*16);
    cs.inputs[1]=allocate(4);
    cs.inputs[2]=allocate(6);
    cs.inputs[2].data->format="r16_float";
    word<uint16_t>(cs.inputs[2],0)=0x4000;
    word<uint16_t>(cs.inputs[2],1)=0xbc00;
    for(int j=0;j<3;++j){
        word<float>(cs.inputs[0],j)=100;
        word<float>(cs.inputs[0],4+j)=.01f;
    }
    for(int j=13;j<140;++j) word<unsigned>(cs.inputs[0],j)=1;
    cs.uav[0]=allocate(12);
    CHECK(ef::core_dispatch("ShapeKeyLoader.hlsl",cs));
    cs.inputs[1]=allocate(12);
    word<float>(cs.inputs[1],1)=1;
    cs.uav[2]=allocate(16);
    cs.params={0,1,3,4};
    CHECK(ef::core_dispatch("ShapeKeyDequantizer.hlsl",cs));
    CHECK(word<float>(cs.uav[2],0)==1 && word<float>(cs.uav[2],1)==.5f);
    cs.inputs[0]=cs.uav[2];
    cs.params={0,1,4,3};
    CHECK(ef::core_dispatch("ShapeKeyedPositionCopier.hlsl",cs));
    CHECK(word<float>(cs.uav[0],1)==.5f);
    // Two keys affect the same vertex after an earlier draw captured it.
    cs.inputs[0]=allocate(35*16);
    cs.inputs[1]=allocate(8);
    cs.inputs[2]=allocate(6*4);
    word<float>(cs.inputs[0],0)=1;
    word<unsigned>(cs.inputs[0],13)=1;
    for (int j=14;j<140;++j) word<unsigned>(cs.inputs[0],j)=2;
    word<float>(cs.inputs[2],0)=6;
    word<float>(cs.inputs[2],3)=8;
    word<float>(cs.uav[3],1)=1;
    cs.uav[0]=allocate(12);
    auto prior=cs.uav[0].record();
    auto weights=cs.uav[3].record();
    CHECK(ef::core_dispatch("ShapeKeyLoader.hlsl",cs));
    CHECK(word<unsigned>(cs.uav[0],0)==11 && word<unsigned>(prior,0)==0);
    CHECK(cs.uav[3].record().data==weights.data);
    cs.uav[0]=allocate(4);
    CHECK(!ef::core_dispatch("ShapeKeyedPositionCopier.hlsl",cs));
    cs.inputs[0]=allocate(1024*1024);
    cs.cb[0]=allocate(256);
    cs.uav[0]=allocate(256);
    word<unsigned>(cs.cb[0],20)=1536;
    word<float>(cs.inputs[0],1542*4)=4;
    cs.params={.75f,0,1};
    CHECK(ef::run_small(ef::SmallKernel::Face,cs));
    CHECK(word<float>(cs.uav[0],0)==3);
    word<float>(cs.cb[0],0)=4; word<float>(cs.cb[0],3)=9;
    word<float>(cs.cb[0],24)=8;
    CHECK(ef::run_small(ef::SmallKernel::Height,cs));
    CHECK(word<float>(cs.uav[0],0)==3 && word<float>(cs.uav[0],3)==9 && word<float>(cs.uav[0],24)==6);
    cs.cb[1]=allocate(82*16);
    cs.inputs[1]=allocate(32*6*16);
    cs.uav[6]=allocate(4*16);
    cs.uav[5]=allocate(40);
    cs.params={0,50,0,0,82};
    auto &owner=cs.inputs[1], &selection=cs.uav[6];
    auto morph=[&] {
        ef::Compute pass;
        pass.groups=cs.groups;
        pass.inputs[1]=selection;
        pass.uav[5]=cs.uav[5];
        return ef::run_small(ef::SmallKernel::SelectedMorph,pass);
    };
    const int last=31*6*4;
    word<float>(owner,last)=1;
    word<float>(owner,last+3)=50;
    word<float>(owner,last+4)=2;
    word<float>(owner,last+7)=1;
    word<float>(owner,last+19)=7;
    word<float>(cs.cb[0],3*4)=1;
    word<float>(cs.cb[1],44*4)=2;
    CHECK(ef::run_small(ef::SmallKernel::OwnerSelect,cs));
    CHECK(word<float>(selection,0)==1 && word<float>(selection,1)==1 && word<float>(selection,15)==7);
    CHECK(!morph());
    cs.params[1]=51;
    word<float>(cs.cb[0],9*4)=1;
    CHECK(ef::run_small(ef::SmallKernel::OwnerSelect,cs) && word<float>(selection,0)==0);
    CHECK(morph() && cs.uav[5].data->revision==0);
    word<float>(cs.cb[1],81*4)=2;
    CHECK(ef::run_small(ef::SmallKernel::OwnerSelect,cs) && word<float>(selection,0)==1);
    cs.cb[1]=allocate(45*16);
    word<float>(cs.cb[1],44*4)=2;
    cs.params[4]=45;
    word<float>(owner,last+7)=0;
    CHECK(ef::run_small(ef::SmallKernel::OwnerSelect,cs) && word<float>(selection,0)==1);
    CHECK(morph());
    cs.params[1]=52;
    CHECK(ef::run_small(ef::SmallKernel::OwnerSelect,cs) && word<float>(selection,15)==0);
    CHECK(ef::recognize_kernel("void main(){}")==ef::SmallKernel::None);
}
