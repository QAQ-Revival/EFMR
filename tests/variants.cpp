#include "vulkan/runtime_state.h"
#include "vulkan/draw/variants.h"
#include "vulkan/draw/variant_warmup.h"
#include "vulkan/draw/pipeline_snapshot.h"
#include <semaphore>
#include <iostream>

using namespace ef::vk;
using ef::u32;
#define CHECK(expr) do { if (!(expr)) { std::cerr<<"Failed at "<<__LINE__<<": "<<#expr<<"\n";return 1;} } while(0)
namespace {
unsigned created{},destroyed{},modules{},released{};
bool invalid{};
std::binary_semaphore entered{0},resume{0};
bool failWarm{};
template<class T> T handle(uintptr_t i) {return reinterpret_cast<T>(i);}

VkResult VKAPI_CALL make_pipeline(VkDevice,VkPipelineCache cache,u32 count,const VkGraphicsPipelineCreateInfo *info,
                                  const VkAllocationCallbacks *,VkPipeline *out) {
    ++created;
    const auto &stage=info->pStages[0];
    const auto &input=*info->pVertexInputState;
    if ((cache && cache!=handle<VkPipelineCache>(8)) || count!=1 || info->renderPass!=handle<VkRenderPass>(13) ||
        info->layout!=handle<VkPipelineLayout>(12) || stage.module!=handle<VkShaderModule>(11) ||
        std::string_view(stage.pName)!="main" || stage.pSpecializationInfo->pMapEntries[0].constantID!=7 ||
        *static_cast<const uint8_t *>(stage.pSpecializationInfo->pData)!=42 ||
        info->pViewportState->pViewports || info->pViewportState->pScissors ||
        info->pMultisampleState->pSampleMask[1]!=17 || info->pNext ||
        input.pVertexAttributeDescriptions[0].format!=VK_FORMAT_R16G16B16A16_UINT ||
        input.pVertexBindingDescriptions[0].stride!=16) invalid=true;
    if (cache) {
        entered.release();
        if (!resume.try_acquire_for(std::chrono::seconds(5))) invalid=true;
        if (failWarm) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *out=handle<VkPipeline>(cache?15:14);
    return VK_SUCCESS;
}
}

int main() {
    auto runtime=std::make_unique<Runtime>();
    rt=runtime.get();
    auto &cache=rt->graphicsCache;
    const auto local=handle<VkPipelineCache>(8),game=handle<VkPipelineCache>(9);
    VkGraphicsPipelineCreateInfo requests[2]{{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO},
                                            {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}};
    CHECK(!cache.select(nullptr,requests));
    cache.handle=local;
    CHECK(cache.select(nullptr,requests)==local && cache.select(game,requests)==game);
    VkPipelineRenderingCreateInfo dynamicPass{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    requests[0].pNext=&dynamicPass;
    CHECK(cache.select(nullptr,requests)==local);
    requests[1].flags=VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    CHECK(!cache.select(nullptr,requests));
    requests[1].flags=0;
    VkBaseInStructure extension{VK_STRUCTURE_TYPE_MAX_ENUM};
    dynamicPass.pNext=&extension;
    CHECK(!cache.select(nullptr,requests) && cache.select(game,requests)==game);
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (u32 i=0;i<2;++i) {
        stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].module=handle<VkShaderModule>(100+i);
        requests[i].pStages=stages+i;
        requests[i].stageCount=1;
        rt->desc.graphicsShaders[stages[i].module]=std::make_shared<GraphicsShader>();
    }
    auto editedCache=[&] {return cache.edited(game,requests,rt->desc);};
    dynamicPass.pNext=nullptr;
    CHECK(editedCache()==game);
    rt->desc.graphicsShaders.at(stages[0].module)->visibilityEdit=true;
    CHECK(editedCache()==game);
    rt->desc.graphicsShaders.at(stages[1].module)->visibilityEdit=true;
    CHECK(editedCache()==local);
    requests[1].flags=VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    CHECK(editedCache()==game);
    requests[1].flags=0;
    VkPipelineCreationFeedbackCreateInfo requested{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    dynamicPass.pNext=&requested;
    CHECK(editedCache()==game);
    dynamicPass.pNext=nullptr;
    stages[0].pNext=&extension;
    CHECK(editedCache()==game);
    stages[0].pNext=nullptr;
    stages[1].stage=VK_SHADER_STAGE_VERTEX_BIT;
    CHECK(editedCache()==game);
    stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
    rt->desc.graphicsShaders.clear();
    CHECK(editedCache()==game);
    cache.handle=nullptr;
    api.CreateGraphicsPipelines=make_pipeline;
    api.CreateShaderModule=[](VkDevice,const VkShaderModuleCreateInfo *ci,const VkAllocationCallbacks *,VkShaderModule *m) {
        if (ci->codeSize!=4 || ci->pCode[0]!=17) invalid=true;
        ++modules;*m=handle<VkShaderModule>(11);return VK_SUCCESS;
    };
    api.DestroyShaderModule=[](VkDevice,VkShaderModule,const VkAllocationCallbacks *){++released;};
    api.DestroyPipeline=[](VkDevice,VkPipeline,const VkAllocationCallbacks *){++destroyed;};
    api.DestroyRenderPass=[](VkDevice,VkRenderPass,const VkAllocationCallbacks *){++released;};
    api.DestroyPipelineLayout=[](VkDevice,VkPipelineLayout,const VkAllocationCallbacks *){++released;};

    GraphicsPipeline layout;
    layout.perVertex[2]=true;layout.stride[2]=12;
    layout.layout=std::make_shared<PipelineLayout>();
    layout.layout->layout=handle<VkPipelineLayout>(12);
    {
        auto pass=std::make_shared<RenderPass>();
        pass->replica=handle<VkRenderPass>(13);
        auto vs=std::make_shared<GraphicsShader>();
        vs->original={17};vs->replayable=true;
        auto original=handle<VkShaderModule>(1);
        rt->desc.graphicsShaders.emplace(original,vs);
        char name[]="main";
        uint8_t data=42;
        VkSpecializationMapEntry key{7,0,1};
        VkSpecializationInfo constants{1,&key,1,&data};
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.module=original;stage.pName=name;stage.stage=VK_SHADER_STAGE_VERTEX_BIT;stage.pSpecializationInfo=&constants;
        VkVertexInputBindingDescription binding{2,12,VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attr{1,2,VK_FORMAT_R8G8B8A8_UINT,4};
        VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vertex.vertexBindingDescriptionCount=1;vertex.pVertexBindingDescriptions=&binding;
        vertex.vertexAttributeDescriptionCount=1;vertex.pVertexAttributeDescriptions=&attr;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount=2;dynamic.pDynamicStates=states;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount=viewport.scissorCount=1;
        viewport.pViewports=handle<const VkViewport *>(1);viewport.pScissors=handle<const VkRect2D *>(1);
        VkSampleMask mask[]{3,17};
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_64_BIT;samples.pSampleMask=mask;
        VkPipelineCreationFeedbackCreateInfo feedback{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount=1;info.pStages=&stage;info.pVertexInputState=&vertex;
        info.pRasterizationState=&raster;info.pDynamicState=&dynamic;info.pViewportState=&viewport;
        info.pMultisampleState=&samples;info.renderPass=handle<VkRenderPass>(2);info.pNext=&feedback;
        plan_variants(info,handle<VkPipelineCache>(4),layout,pass);
        CHECK(!created && !modules && layout.recipe && !layout.wide);
        CHECK(rt->metrics.deferred==1 && rt->metrics.possibleVariants==1);
        CHECK(attr.format==VK_FORMAT_R8G8B8A8_UINT && binding.stride==12);
        // Unknown extensions cannot survive the call. Dynamic rendering
        // formats are independent of any application-owned pass.
        VkBaseInStructure extra{VK_STRUCTURE_TYPE_MAX_ENUM};
        info.pNext=&extra;
        CHECK(!PipelineSnapshot().capture(info,pass->replica,false,false));
        VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount=1;rendering.pColorAttachmentFormats=&format;
        info.renderPass=nullptr;info.pNext=&rendering;
        PipelineSnapshot snapshot;
        CHECK(snapshot.capture(info,nullptr,false,false));
        format=VK_FORMAT_UNDEFINED;
        CHECK(static_cast<const VkPipelineRenderingCreateInfo *>(snapshot.info.pNext)->pColorAttachmentFormats[0]==VK_FORMAT_R8G8B8A8_UNORM);
        name[0]='X';data=0;key.constantID=0;mask[1]=0;attr={};binding={};stage={};
        rt->desc.graphicsShaders.clear();
    }
    CHECK(!released);
    CHECK(wide_pipeline(layout)==handle<VkPipeline>(14));
    CHECK(wide_pipeline(layout)==handle<VkPipeline>(14));
    CHECK(!invalid && created==1 && modules==1 && rt->metrics.builtVariants==1);
    // Only the captured state remains. A busy compiler must not hold the
    // registry and an unrelated queued job must never delay its first draw.
    {
        std::unique_lock lock(rt->guard);
        auto candidate=layout;
        candidate.wide=nullptr;candidate.wideTried=false;
        candidate.perVertex[0]=true;
        cache.handle=local;
        prewarm_variants(candidate);
        CHECK(!candidate.warmWide);
        candidate.vs.t.push_back({0,0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,0,16});
        auto queued=candidate,failed=candidate;
        prewarm_variants(candidate);
        CHECK(entered.try_acquire_for(std::chrono::seconds(5)));
        prewarm_variants(queued);
        CHECK(queued.warmWide && !take_warmed(queued.warmWide) && rt->metrics.warmMisses==1);
        resume.release();
        CHECK(wide_pipeline(candidate)==handle<VkPipeline>(15));
        CHECK(wide_pipeline(candidate)==handle<VkPipeline>(15) && created==2 && !invalid);
        CHECK(rt->metrics.warmHits+rt->metrics.warmWaits==1);
        candidate.release_variants(nullptr);
        // A worker failure must not poison wideTried or the foreground build.
        failWarm=true;
        prewarm_variants(failed);
        CHECK(entered.try_acquire_for(std::chrono::seconds(5)));
        cache.handle=nullptr;
        resume.release();
        CHECK(wide_pipeline(failed)==handle<VkPipeline>(14));
        CHECK(rt->metrics.warmFailed==1 && !invalid && created==4);
        failed.release_variants(nullptr);
        rt->variantWarmer.reset();
    }
    {
        std::unique_lock lock(rt->guard);
        failWarm=false;
        cache.handle=local;
        auto seed=layout;
        seed.wide=nullptr;seed.wideTried=false;
        seed.perVertex[0]=true;
        seed.vs.t.push_back({0,0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,0,16});
        const auto before=destroyed;
        auto &m=rt->metrics;
        // Keep all game owners alive across the scene change. Gate the
        // last compile so reclamation can be checked without any sleeps.
        std::vector<GraphicsPipeline> full(64,seed);
        for (auto &slot:full) {
            prewarm_variants(slot);
            CHECK(slot.warmWide && entered.try_acquire_for(std::chrono::seconds(5)));
            if (&slot!=&full.back()) resume.release();
        }
        auto next=seed;
        prewarm_variants(next);
        CHECK(!next.warmWide && m.warmThrottled==1 && !m.warmEvicted);
        rt->frame+=1200;
        prewarm_variants(next);
        CHECK(next.warmWide && m.warmEvicted==1 && destroyed==before);
        // The oldest draw falls back to its own recipe, and the next one
        // can still claim its exact prediction even though both are old.
        cache.handle=nullptr;
        CHECK(wide_pipeline(full[0])==handle<VkPipeline>(14) && m.warmLate==1);
        CHECK(wide_pipeline(full[1])==handle<VkPipeline>(15));
        resume.release();
        CHECK(entered.try_acquire_for(std::chrono::seconds(5)) && destroyed==before+1);
        cache.handle=local;
        auto reused=seed,cancelled=seed;
        prewarm_variants(reused);
        CHECK(reused.warmWide && m.warmEvicted==1);
        prewarm_variants(cancelled);
        CHECK(cancelled.warmWide && m.warmEvicted==2 && !take_warmed(cancelled.warmWide));
        resume.release();
        CHECK(entered.try_acquire_for(std::chrono::seconds(5)));
        CHECK(wide_pipeline(next)==handle<VkPipeline>(15));
        resume.release();
        rt->variantWarmer.reset();
        CHECK(destroyed==before+2 && !invalid);
        CHECK(wide_pipeline(reused)==handle<VkPipeline>(15));
        next.release_variants(nullptr);
        reused.release_variants(nullptr);
        for (auto &slot:full) slot.release_variants(nullptr);
        cache.handle=nullptr;
    }
    auto &time=rt->metrics.currentPipelines;
    time.record_driver(300,2,2,true,false);
    time.record_driver(100,2,1,false,true);
    time.record_driver(50,1,0,false,false);
    rt->metrics.finish_pipelines(2,640);
    rt->metrics.finish_pipelines(3,90);
    CHECK(rt->metrics.slowestPipelines.frame==2 && rt->metrics.slowestPipelines.original==450);
    const auto &slow=rt->metrics.slowestPipelines;
    CHECK(slow.calls==3 && slow.pipelines==5 && slow.longest==300 && slow.edited==3);
    CHECK(slow.editedOnly==300 && slow.mixed==100 && slow.gameCache==2 && slow.privateCache==2);
    CHECK(slow.editedPrivate==1);
    time.record_driver(40,2,2,true,true);
    CHECK(!time.gameCache && time.privateCache==2 && time.editedPrivate==2);
    time={};
    rt->metrics.finish_pipelines(4,670);
    CHECK(rt->metrics.slowestPipelines.frame==4 && !rt->metrics.slowestPipelines.original);
    layout.release_variants(nullptr);
    layout={};
    CHECK(destroyed+1==created && released==modules+2); // one failed build, one layout and one pass
    return 0;
}
