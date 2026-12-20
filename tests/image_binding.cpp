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
            image=w[i].pImageInfo->imageView;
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
    rt->recordings[cmd].setPools[src.shape->replica].remaining=16;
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
    std::cout<<"preserved incompatible slots and compatible game views\n";
}
