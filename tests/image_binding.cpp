#include "vulkan/runtime_state.h"
#include "vulkan/draw/packet.h"
#include <iostream>

using namespace ef;
using namespace ef::vk;
#define CHECK(test) do {if (!(test)) {std::cerr<<"Failed "<<__LINE__<<": " #test "\n";return 1;}} while (0)
namespace {
template<class T> T handle(uintptr_t n){return reinterpret_cast<T>(n);}
u32 writes{},copies{},allocated{};
VkImageView image{};
VkDescriptorBufferInfo uniform{};

int packet_bindings() {
    CommandState state;
    GraphicsPipeline layout;
    layout.layout=std::make_shared<PipelineLayout>();
    BatchDraw draw;
    draw.nonIndexed=true;
    // A gap and a large offset list both split a run of descriptor sets.
    for (u32 i:{0,1,3,4,5}) {
        auto &original=state.sets[i];
        original.set=handle<VkDescriptorSet>(10+i);
        original.offsets.assign(i==4?48:i==0?2:1,100+i);
        auto &edit=draw.sets.emplace_back(i,original.set,handle<VkDescriptorSet>(20+i));
        edit.offsets.assign(original.offsets.size(),200+i);
    }
    for (u32 i:{0,1,2,3,5}) {
        state.vb[i]={handle<VkBuffer>(10+i),100+i};
        draw.vb[i]={handle<VkBuffer>(20+i),200+i};
    }
    state.sized[1]=true;state.sizes[1]=4096;
    state.strides[2]=12;state.strides[3]=20;
    draw.stride[2]=16;draw.stride[3]=24;
    static bool drawn=false,valid=true;
    static u32 sets[2]{},vertices[2]{};
    api.CmdBindDescriptorSets=[](VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,u32 first,u32 count,
                                 const VkDescriptorSet *handles,u32 n,const u32 *offsets) {
        ++sets[drawn];
        valid&=first==0?count==2 && n==3 && offsets[0]==offsets[1] && offsets[2]==offsets[1]+1:
            count==1 && first>=3 && first<=5 && n==(first==4?48:1);
        for (u32 i=0;i<count;++i) valid&=handles[i]==handle<VkDescriptorSet>((drawn?10:20)+first+i);
        valid&=n && offsets[0]==(drawn?100:200)+first && (first!=4 || offsets[n-1]==offsets[0]);
    };
    state.bindVertices2=[](VkCommandBuffer,u32 first,u32 count,const VkBuffer *buffers,const VkDeviceSize *offsets,
                           const VkDeviceSize *sizes,const VkDeviceSize *strides) {
        ++vertices[drawn];
        for (u32 i=0;i<count;++i)
            valid&=buffers[i]==handle<VkBuffer>((drawn?10:20)+first+i) && offsets[i]==(drawn?100:200)+first+i;
        if (first==2) valid&=count==2 && strides && strides[0]==(drawn?12:16) && strides[1]==(drawn?20:24) && !sizes;
        else if (first==1) valid&=drawn && count==1 && sizes && *sizes==4096 && !strides;
        else valid=false;
    };
    api.CmdBindVertexBuffers=[](VkCommandBuffer,u32 first,u32 count,const VkBuffer *buffers,const VkDeviceSize *offsets) {
        ++vertices[drawn];
        valid&=(first==0 && count==(drawn?1:2)) || (first==5 && count==1);
        for (u32 i=0;i<count;++i)
            valid&=buffers[i]==handle<VkBuffer>((drawn?10:20)+first+i) && offsets[i]==(drawn?100:200)+first+i;
    };
    api.CmdDraw=[](VkCommandBuffer,u32,u32,u32,u32) {drawn=true;};
    record_packet(handle<VkCommandBuffer>(3),state,layout,draw);
    CHECK(drawn && valid && sets[0]==4 && sets[1]==4 && vertices[0]==3 && vertices[1]==4);
    return 0;
}
}

int main() {
    auto runtime=std::make_unique<Runtime>();
    rt=runtime.get();
    api.AllocateDescriptorSets=[](VkDevice,const VkDescriptorSetAllocateInfo *,VkDescriptorSet *out){
        *out=handle<VkDescriptorSet>(2+allocated++);return VK_SUCCESS;
    };
    api.UpdateDescriptorSets=[](VkDevice,u32 count,const VkWriteDescriptorSet *w,u32 n,const VkCopyDescriptorSet *c) {
        for (u32 i=0;i<count;++i) {
            writes|=1u<<w[i].dstBinding;
            if (w[i].pImageInfo) image=w[i].pImageInfo->imageView;
            if (w[i].pBufferInfo) uniform=*w[i].pBufferInfo;
        }
        for (u32 i=0;i<n;++i) copies|=1u<<c[i].dstBinding;
    };
    CommandState state;
    GraphicsPipeline layout;
    layout.layout=std::make_shared<PipelineLayout>();
    const auto cmd=handle<VkCommandBuffer>(3);
    const auto set=state.sets[0].set=handle<VkDescriptorSet>(1);
    auto &src=rt->desc.sets[set];
    src.shape=std::make_shared<SetShape>();
    rt->recordings[cmd].setPools[src.shape->replica].remaining=32;
    for (u32 i=0;i<3;++i) {
        constexpr auto type=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        src.shape->bindings.push_back({i,type,1,i});
        auto view=handle<VkImageView>(10+i);
        src.values[i].image.imageView=view;
        rt->desc.imageViews[view].serial=100+i;
        Register r{0,i,type};
        r.sampled2D=i!=1;
        if (!r.sampled2D) r.imageKind=Register::Volume;
        layout.ps.t.push_back(r);
    }
    auto &input=layout.ps.t;
    Slots slots;
    auto &donor=slots.ps[0];
    donor.data=std::make_shared<Data>();
    donor.data->image=true;
    donor.data->imageViewSerial=102;
    donor.original=DrawSlots::source_slot(DrawSlots::PixelViews,2);
    auto &local=slots.ps[1];
    local.data=std::make_shared<Data>();
    local.data->image=true;
    local.data->width=local.data->height=2;
    const Register *rejected=nullptr;
    auto bind=[&] {
        BatchDraw draw;
        writes=copies=0;image=nullptr;
        local.data->before_write();
        ++src.version;
        const auto result=prepare_sets(cmd,state,layout,DrawSlots(slots),draw,nullptr);
        rejected=draw.rejectedSlot;
        return result;
    };
    // The legal game REF is written, the unrelated volume is copied.
    CHECK(bind() && !rejected && writes==1 && copies==6 && image==src.values[2].image.imageView);
    local.data->privateColor=true;
    CHECK(bind() && writes==1 && copies==6);
    local.data->privateColor=false;
    for (auto kind:{Register::PlaneArray,Register::Cube,Register::Line,Register::Multisample}) {
        input[1].imageKind=kind;
        CHECK(bind() && writes==1 && copies==6);
    }
    input[1].type=src.shape->bindings[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    CHECK(bind() && writes==1 && copies==6);
    input[1].type=src.shape->bindings[1].descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    input[1].descriptors=2;
    CHECK(!bind());
    input[1].descriptors=1;
    local.data->imageViewSerial=123;
    CHECK(!bind());
    local.data->imageViewSerial=0;
    local.data->gamePixels=[](ImagePixels*){return false;};
    CHECK(!bind());
    local.data->gamePixels={};
    // A game volume donor still works and retains its exact image view.
    input[1].imageKind=Register::Volume;
    input[0]=input[1];input[0].binding=0;
    slots.ps[0]={};
    local.original=DrawSlots::source_slot(DrawSlots::PixelViews,0);
    local.data->imageViewSerial=100;
    CHECK(bind() && writes==2 && copies==5 && image==src.values[0].image.imageView);
    // With no compute device, a real 2D upload must still report failure.
    local.original=-1;local.data->imageViewSerial=0;
    input[1].imageKind=Register::Other;
    CHECK(!bind());
    input[1].sampled2D=true;
    CHECK(!bind() && rejected==&input[1] && rejected->set==0 && rejected->binding==1 &&
          rejected->type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && rejected->dimension()==Register::Plane);

    // More replacements than fit in either local arena. Supply them in
    // reverse order, leaving the donor and a dynamic game binding intact.
    ++src.version;
    src.shape->dynamicCount=1;
    state.sets[0].offsets={256};
    DrawSlots many(Slots{});
    for (u32 i=3;i<31;++i) {
        auto r=input[2];r.binding=i;
        input.push_back(r);
        src.shape->bindings.push_back({i,r.type,1,i});
        src.values[i]=src.values[2];
    }
    src.shape->bindings.push_back({31,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,31});
    View ref;
    ref.data=std::make_shared<Data>();
    ref.data->image=true;
    ref.data->imageViewSerial=102;
    ref.original=DrawSlots::source_slot(DrawSlots::PixelViews,2);
    for (u32 i=30;i>=3;--i) many.bind(DrawSlots::PixelViews,i,ref);
    BatchDraw first,second,third;
    writes=copies=0;
    CHECK(prepare_sets(cmd,state,layout,many,first,nullptr));
    CHECK(writes==0x7ffffff8 && copies==0x80000007 && image==src.values[2].image.imageView);
    CHECK(first.sets.size()==1 && first.sets[0].original==set);
    state.sets[0].offsets[0]=512;
    writes=copies=0;
    CHECK(prepare_sets(cmd,state,layout,many,second,nullptr));
    CHECK(!writes && !copies && second.sets.size()==1 && second.sets[0].replacement==first.sets[0].replacement);
    CHECK(first.sets[0].offsets[0]==256 && second.sets[0].offsets[0]==512);
    // Losing one source must invalidate reuse and copy the game binding.
    many.bindings.front().view.original=DrawSlots::source_slot(DrawSlots::PixelViews,1);
    CHECK(prepare_sets(cmd,state,layout,many,third,nullptr));
    CHECK(writes==0x3ffffff8 && copies==0xc0000007 && third.sets[0].replacement!=first.sets[0].replacement);

    // Interleaved sets can use the same binding number. Emit in set order,
    // with one offset list per edit even when the two donors are identical.
    {
        state.sets[1]={set,{768}};
        auto extra=input[3];extra.set=1;
        input.push_back(extra);
        DrawSlots mixed(Slots{});
        mixed.bind(DrawSlots::PixelViews,31,ref);
        mixed.bind(DrawSlots::PixelViews,3,ref);
        mixed.bind(DrawSlots::PixelViews,4,ref);
        alignas(std::max_align_t) std::byte storage[256];
        std::pmr::monotonic_buffer_resource arena(storage,sizeof storage,std::pmr::null_memory_resource());
        BatchDraw draw(&arena);
        CHECK(prepare_sets(cmd,state,layout,mixed,draw,nullptr));
        CHECK(draw.sets.size()==2 && draw.sets[0].slot==0 && draw.sets[1].slot==1);
        CHECK(draw.sets[0].offsets==state.sets[0].offsets && draw.sets[1].offsets==state.sets[1].offsets);
        CHECK(draw.sets[0].replacement!=draw.sets[1].replacement);
        input.pop_back();
    }

    // Every draw brings a new instance record. Only its offset may change,
    // and the 64 KiB binding behind it reads as zero in any draw order.
    constexpr size_t slot=65536;
    Bytes memory(4*slot,0xcd);
    auto &recording=rt->recordings[cmd];
    auto &page=recording.windows.emplace_back();
    page.buffer=handle<VkBuffer>(77);page.ptr=memory.data();page.capacity=memory.size();page.slot=slot;
    for (size_t i=0;i<4;++i) page.ranges.put(page.ptr,i*slot,slot,{});
    page.ranges.rewind(true);
    const Register constants{0,31,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,slot};
    layout.vs.cb={constants};
    layout.ps.cb={constants};
    layout.vs.cb.front().size=128;
    auto record=[&](unsigned char value) {
        View v{std::make_shared<Data>()};
        v.data->stride=16;v.data->bytes=std::make_shared<Bytes>(256,value);
        DrawSlots one(Slots{});
        one.bind(DrawSlots::VertexConstants,0,v);
        // One shared binding must use the vertex record but the larger
        // pixel-stage window, despite the conflicting pixel data.
        View pixel{std::make_shared<Data>()};
        pixel.data->bytes=std::make_shared<Bytes>(256,0xff);
        one.bind(DrawSlots::PixelConstants,0,pixel);
        BatchDraw draw;
        writes=0;
        if (!prepare_sets(cmd,state,layout,one,draw,nullptr) || draw.sets.size()!=1) return BatchDraw::Set{};
        return draw.sets.front();
    };
    const auto r1=record(1);
    CHECK(r1.replacement && writes==0x80000000 && uniform.buffer==page.buffer && !uniform.offset && uniform.range==slot);
    const auto r2=record(2);
    CHECK(r2.replacement==r1.replacement && !writes && r1.offsets==std::vector<u32>{0} && r2.offsets==std::vector<u32>{slot});
    CHECK(memory[slot]==2 && memory[slot+255]==2 && !memory[slot+256] && !memory[2*slot-1]);
    CHECK(rt->metrics.streamBytes==512 && recording.pages.empty());
    // An older set is still known after another one was built in between.
    BatchDraw other,again;
    CHECK(prepare_sets(cmd,state,layout,many,other,nullptr) && other.sets[0].replacement!=r1.replacement);
    CHECK(record(3).replacement==r1.replacement);
    ++src.version;
    CHECK(record(4).replacement!=r1.replacement);

    // Image facts belong to one version of the set and of the registries.
    {
        auto &images=rt->desc.images;
        const auto a=handle<VkImage>(200),b=handle<VkImage>(201);
        images[a]={512,512,1,98,0x1111,1};
        images[b]={4,4,1,99,0x2222,2};
        rt->desc.imageViews[src.values[2].image.imageView]={a,0,0,102};
        const auto other=handle<VkImageView>(50);
        rt->desc.imageViews[other]={b,29,0,103};
        ++rt->desc.imageRevision;
        input[2].sampled2D=true;
        auto facts=[&] {
            Input in{};
            material_bindings(state,layout,in);
            return in.imageHashes[2];
        };
        CHECK(facts()==0x1111 && layout.materialFormats[2]==98);
        images[a].hash=0x3333;
        ++rt->desc.imageRevision;
        CHECK(facts()==0x3333);
        // A placeholder reports its hash without replacing the format.
        src.values[2].image.imageView=other;
        ++src.version;
        CHECK(facts()==0x2222 && layout.materialFormats[2]==98);
        images.erase(b);
        ++rt->desc.imageRevision;
        CHECK(!facts());
    }
    CHECK(!packet_bindings());
    std::cout<<"preserved incompatible slots and compatible game views\n";
}
