#include "efmi/rules.h"
#include "efmi/image_file.h"
#include "efmi/small_kernels.h"
#include "efmi/text_layout.h"
#include "shader/shader.h"
#include "script/scripts.h"
#include "material_report.h"
#include "shader_report.h"
#include <algorithm>
#include <iostream>
#ifdef EF_GPU_TEST
#include "compute/kernels.h"
#include "reload_report.h"
#include "scene_report.h"
#include "text_report.h"
#include "brow_report.h"
struct Probe {
    VkInstance instance{};
    VkDevice d{};
    ef::Kernels kernels;
    bool start() {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion=VK_API_VERSION_1_2;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo=&app;
        if (vkCreateInstance(&ci,nullptr,&instance)!=VK_SUCCESS) return false;
        uint32_t n=0;
        vkEnumeratePhysicalDevices(instance,&n,nullptr);
        std::vector<VkPhysicalDevice> devices(n);
        vkEnumeratePhysicalDevices(instance,&n,devices.data());
        for (auto gpu:devices) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(gpu,&p);
            if (p.vendorID!=0x10de) continue;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
            std::vector<VkQueueFamilyProperties> props(n);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,props.data());
            unsigned family=0;
            while (family<n && !(props[family].queueFlags&VK_QUEUE_COMPUTE_BIT)) ++family;
            if (family==n) continue;
            float priority=1;
            VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue.queueCount=1;queue.queueFamilyIndex=family;queue.pQueuePriorities=&priority;
            VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            di.queueCreateInfoCount=1;di.pQueueCreateInfos=&queue;
            VkPhysicalDeviceFeatures features{};
            vkGetPhysicalDeviceFeatures(gpu,&features);
            di.pEnabledFeatures=&features;
            if (vkCreateDevice(gpu,&di,nullptr,&d)!=VK_SUCCESS) return false;
            VkPhysicalDeviceMemoryProperties memory{};
            vkGetPhysicalDeviceMemoryProperties(gpu,&memory);
            ef::ComputeQueue selected{family,0};
            selected.timestampBits=props[family].timestampValidBits;
            selected.timestampPeriod=p.limits.timestampPeriod;
            kernels.start(d,memory,selected,vkGetDeviceProcAddr,std::cerr);
            return true;
        }
        return false;
    }
    ~Probe(){
        if(d) { kernels.stop(); vkDestroyDevice(d,nullptr); }
        if(instance) vkDestroyInstance(instance,nullptr);
    }
};
#endif

// The startup notice is a real compute call, even in an otherwise empty
// installation. Use the runtime's CPU layout for the exact stock shader.
// Unknown shaders and invalid font data must still report failures.
static bool offline_text(const std::filesystem::path &path,ef::Compute &cs) {
    const auto &font=cs.inputs[100];
    if (!font.data || font.viewFormat || font.data->file.empty() ||
        path.filename()!=L"TextPrinter.hlsl") return false;
    std::string source;
    if (!ef::include_file(path,source) || ef::recognize_kernel(source)!=ef::SmallKernel::TextLayout) return false;
    ef::ImageFile atlas;
    if (!ef::open_image(font.data->file,atlas) || !atlas.dds || atlas.width!=256 || atlas.height!=96 ||
        (atlas.dxgi!=28 && atlas.dxgi!=87)) return false;
    ef::Bytes pixels(256*96*4);
    if (std::fread(pixels.data(),1,pixels.size(),atlas.dds.get())!=pixels.size()) return false;
    return ef::layout_text(cs,ef::glyph_widths(pixels.data(),atlas.dxgi==87?2u:0u));
}

int wmain(int argc, wchar_t **argv) {
    const auto mode=argc>=3?std::wstring_view(argv[2]):std::wstring_view{};
    const bool scene=mode==L"--scene-probe";
    if (argc<2 || (scene?argc<4:argc>3) || !std::filesystem::is_directory(argv[1])) {
        std::cerr << "Supply the path to an EFMI Mods directory.\n";
        return 2;
    }
    if (mode==L"--shader-probe") return ef::audit::shader_report(std::filesystem::absolute(argv[1]));
    if (mode==L"--layout-probe") {
        // Report interior gaps even when the runtime can repack them.
        ef::Scripts scripts;
        scripts.load(argv[1]);
        size_t files=0,gapped=0;
        for (const auto &path:scripts.compute_files()) {
            std::string source,error;
            if (!ef::include_file(path,source)) continue;
            const auto words=ef::compile_hlsl(source,VK_SHADER_STAGE_COMPUTE_BIT,error);
            if (words.empty()) continue;
            ++files;
            for (const auto &r:ef::reflect(words).bindings) if (r.gappedStride) {
                ++gapped;
                const auto name=path.lexically_relative(std::filesystem::absolute(argv[1])).u8string();
                std::cout<<"Gapped "<<reinterpret_cast<const char *>(name.c_str())
                         <<" binding="<<r.binding<<" stride="<<r.stride<<" packed="<<r.gappedStride
                         <<" repack="<<bool(r.packedStride)<<'\n';
            }
        }
        std::cout<<"Layout probe shaders="<<files<<" gapped="<<gapped<<'\n';
        return 0;
    }
#ifdef EF_GPU_TEST
    if (mode==L"--reload-probe" || mode==L"--text-probe" || mode==L"--brow-probe" || scene) {
        Probe probe;
        if (!probe.start()) return 3;
        if (mode==L"--text-probe") return ef::audit::text_report(argv[1],probe.kernels);
        if (mode==L"--brow-probe") return ef::audit::brow_report(argv[1],probe.kernels);
        if (scene) return ef::audit::scene_report(argv[1],probe.kernels,{argv+3,size_t(argc-3)});
        return ef::audit::reload_report(argv[1],probe.kernels);
    }
#endif
    const bool shadow=mode==L"--shadow-probe";
    const bool inspect=shadow || mode==L"--material-probe";
#ifndef EF_GPU_TEST
    if (inspect || scene || mode==L"--text-probe" || mode==L"--brow-probe" || mode==L"--warm-probe" || mode==L"--gpu-probe" || mode==L"--reload-probe") {
        std::cerr<<"Build ef_audit with EF_GPU_TEST=ON for GPU replay.\n";
        return 3;
    }
#endif
    auto p = ef::load(argv[1]);
#ifdef EF_GPU_TEST
    Probe probe;
#endif
    ef::Scripts vm;
    vm.set_dispatch(offline_text);
#ifdef EF_GPU_TEST
    const bool warm=inspect || mode==L"--warm-probe";
    if (warm || mode==L"--gpu-probe") {
        if (!probe.start()) return 3;
        vm.set_dispatch([&](auto &file,auto &cs){return probe.kernels.execute(file,cs);});
    }
#endif
    vm.load(argv[1]);
#ifdef EF_GPU_TEST
    if (warm) {
        probe.kernels.prewarm(vm.compute_files());
        probe.kernels.finish_prewarm();
    }
#endif
    ef::Frame frame{};
    frame.width=1920;frame.height=1080;
    vm.present(frame);
    if (mode==L"--probe" || mode==L"--gpu-probe" || mode==L"--warm-probe" || inspect) {
        auto make=[](int bytes,ef::u32 stride) {
            ef::View v{std::make_shared<ef::Data>()};
            v.data->bytes=std::make_shared<ef::Bytes>(bytes);
            v.data->stride=stride;
            v.original=0;
            return v;
        };
        const auto cb=make(65536,16), bones=make(262144,16);
        auto words=reinterpret_cast<ef::u32 *>(cb.write().data());
        words[20]=1536; words[21]=4096;
        ef::Input input;
        input.width=1920; input.height=1080; input.vsSize[2]=4091;
        if (inspect) {
            // Synthetic pass slots. No game pipeline is present to
            // reflect here, so these counts only verify the VM's packets.
            input.outputs=shadow?31:3;
            input.materials={4,shadow?-1:6,1};
            if (shadow) input.discardSlot=7;
            else input.rainSlot=7;
            input.pixelViews=8;
            input.pixelFilter=vm.material_filter(shadow);
        }
        input.resolve=[&](std::string_view n)->ef::View {
            if(n=="vs-cb2" || n=="ps-cb2") {
                auto view=cb;
                view.original=ef::DrawSlots::source_slot(n=="vs-cb2"?ef::DrawSlots::VertexConstants:ef::DrawSlots::PixelConstants,2);
                return view;
            }
            if(n=="vs-t0") {
                auto view=bones;
                view.original=ef::DrawSlots::source_slot(ef::DrawSlots::VertexViews,0);
                return view;
            }
            return {};
        };
        // Use the same draw sequence across loader revisions. A hash table
        // changes iteration order when file discovery or insertion changes.
        std::vector<std::array<ef::u32,3>> sequence;
        for (const auto &[hash,selectors]:p.pending) for (const auto &t:selectors)
            sequence.push_back({hash,t.count,t.first.value_or(0)});
        std::sort(sequence.begin(),sequence.end());
        std::cout<<"Replay inputs="<<sequence.size()<<" inputCRC="<<std::hex
                 <<ef::crc32c(sequence.data(),sequence.size()*sizeof(sequence.front()))<<std::dec<<'\n';
        for (unsigned pass=0;pass<4;++pass) {
            size_t errors=0, changed=0, emitted=0, skips=0;
            MaterialReport materials;
            for (const auto &[hash,count,first]:sequence) {
                input.hash=hash; input.count=count; input.first=first;
                auto plan=vm.execute(input);
                errors+=plan.failed;
                skips+=plan.skip && plan.draws.empty();
                emitted+=plan.draws.size();
                if (inspect) for (const auto &packet:plan.draws) materials.add(input,packet);
                changed+=std::any_of(plan.draws.begin(),plan.draws.end(),[](auto &d){return d.slots.ib.data && !d.slots.ib.data->file.empty();});
            }
            if (inspect) frame.time=(pass+1)*0.25f;
            vm.present(frame);
            std::cout << "Simulated pass " << pass << ": " << emitted << " draws, " << changed << " custom IB plans, "
                      << skips << " skips, " << errors << " failed\n";
            if (inspect) materials.print();
        }
    }
    auto &s=vm.stats();
    if (s.nativeTranslucency) std::cout<<"TTL: recognised depth-copy replay (script-only probe uses opaque draws)\n";
    else if (s.opaqueTranslucency) std::cout<<"TTL: opaque fallback from first draw (capture inactive)\n";
    if (s.nativeEntries || s.fallbackPacks)
        std::cout<<"Native entries="<<s.nativeEntries<<" fallback packs="<<s.fallbackPacks<<"\n";
#ifdef EF_GPU_TEST
    if (probe.d) {
        const auto t=probe.kernels.take_stats();
        if (t.cpuHead || t.gpuHead)
            std::cout<<"Head field CPU="<<t.cpuHead<<" GPU="<<t.gpuHead<<"\n";
        std::cout<<"Precompiled="<<t.precompiled<<" background ms="<<t.backgroundNs/1e6<<" first use ms="<<t.firstUseNs/1e6<<"\n";
        std::cout<<"Shaders compiled="<<t.compiled<<" shared="<<t.shared<<" compile ms="<<t.compileNs/1e6
                 <<" pipeline ms="<<t.pipelineNs/1e6<<" decoded="<<t.decoded<<" decode ms="<<t.decodeNs/1e6<<"\n";
        if (t.samples) std::cout<<"Sampled "<<t.samples<<" dispatches, GPU "<<t.sampledGpuNs/t.samples/1000
            <<" us/sample, CPU fence "<<double(t.sampledWaitNs)/t.samples/1000<<" us/sample\n";
        std::cout<<"Compute totals: "<<t.dispatches<<" GPU, "<<t.images<<" images, "<<t.small<<" small kernels, "
                 <<t.cpuShape<<" position deltas ("<<t.zeroShape<<" zero), "<<t.gpuShape<<" GPU position deltas, "
                 <<t.repacked<<" repacked bindings, "<<t.replays<<"/"<<t.comparisons<<" dispatched from cache, "
                 <<t.staticUploads<<" static uploads, "<<t.staticHits<<" hits ("<<t.staticBytesSaved<<" bytes saved), "
                 <<t.sparseUploads<<" sparse uploads, "<<t.sparseHits<<" hits ("<<t.sparseBytesSaved<<" bytes saved), "
                 <<t.inputBytes<<" staged bytes, "<<t.trimmedBytes<<" unused constant bytes omitted, "
                 <<t.submitNs/1e6<<" ms submit, "<<t.waitNs/1e6<<" ms fence, "<<t.imageWaitNs/1e6
                 <<" ms image fence, "<<t.readbackNs/1e6<<" ms readback ("<<t.readbackBytes<<" bytes)\n";
    }
#endif
    std::cout << "Shader predicates="<<s.shaderPredicates<<" translated masks="<<s.maskRules
              <<" fade="<<s.fadeRules<<" single="<<s.singleRules<<" material="<<s.materialRules
              <<" unsupported groups="<<s.unsupportedRegex
              <<" custom graphics passes="<<s.graphicsPasses<<" vertex selectors="<<s.vertexSelectors<<'\n';
    std::cout << "Program: " << s.files << " files, " << s.actions << " commands, " << s.selectors
              << " IB selectors, " << s.callbacks << " callbacks, " << s.invalid << " uncompiled, "
              << s.dispatches<<" dispatches, "<< s.errors << " execution failures, "<<s.unprovided
              << " unprovided variables\n" << vm.diagnostics(32) << vm.unprovided();
    size_t hide = 0, mesh = 0;
    for (const auto &[_, rules] : p.by_hash) {
        for (auto &rule : rules) {
            if (rule.replacement) ++mesh;
            else ++hide;
        }
    }
    size_t filters = 0, callbacks = 0;
    for (const auto &[_, tests] : p.pending) for (auto &test : tests) {
        ++filters;
        if (test.callback) ++callbacks;
    }
    std::cout << "Static TextureOverride sections: " << hide << " skips, " << mesh
              << " mesh replacements, " << p.ignored << " unsupported. Distinct hashes: "
              << p.by_hash.size() << ".\nPending selectors: " << filters
              << " including " << callbacks << " EFMI callbacks.\n";
}
