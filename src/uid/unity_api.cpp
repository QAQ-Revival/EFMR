#include "unity.h"
#include <cstring>

namespace ef::uid {
bool UnityApi::bind(HMODULE module) {
    if (!module) return false;
#define RESOLVE(name) name=reinterpret_cast<decltype(name)>(GetProcAddress(module,"il2cpp_" #name)); if (!name) return false
    RESOLVE(domain_get);
    RESOLVE(thread_attach);
    RESOLVE(thread_detach);
    RESOLVE(domain_get_assemblies);
    RESOLVE(assembly_get_image);
    RESOLVE(class_from_name);
    RESOLVE(class_get_parent);
    RESOLVE(class_get_methods);
    RESOLVE(method_get_name);
    RESOLVE(method_get_param_count);
    RESOLVE(method_get_param);
    RESOLVE(method_get_return_type);
    RESOLVE(method_get_flags);
    RESOLVE(type_get_type);
    RESOLVE(runtime_invoke);
    RESOLVE(object_unbox);
    RESOLVE(string_new);
    RESOLVE(string_length);
    RESOLVE(string_chars);
    RESOLVE(gchandle_new_weakref);
    RESOLVE(gchandle_get_target);
    RESOLVE(gchandle_free);
#undef RESOLVE
    return true;
}

namespace {
// IL2CPP metadata types used by the supported signatures.
enum Type { None=0, Void=1, Boolean=2, Int32=8, Float=12, String=14, Class=18 };
Object method(const UnityApi &api,Object klass,const char *name,Type result,Type arg=None,bool isStatic=false,Type arg2=None) {
    const auto count=(arg==None?0u:1u)+(arg2==None?0u:1u);
    for (;klass;klass=api.class_get_parent(klass)) {
        Object iter{};
        while (auto m=api.class_get_methods(klass,&iter)) {
            if (std::strcmp(api.method_get_name(m),name) || api.method_get_param_count(m)!=count) continue;
            uint32_t implFlags{};
            if (bool(api.method_get_flags(m,&implFlags)&0x10)!=isStatic) continue;
            if (api.type_get_type(api.method_get_return_type(m))!=result) continue;
            if (arg!=None && api.type_get_type(api.method_get_param(m,0))!=arg) continue;
            if (arg2!=None && api.type_get_type(api.method_get_param(m,1))!=arg2) continue;
            return m;
        }
    }
    return nullptr;
}
}

bool UnityScene::discover(Object domain) {
    size_t count{};
    auto assemblies=api.domain_get_assemblies(domain,&count);
    if (!assemblies || !count) return false;
    auto type=[&](const char *ns,const char *name)->Object {
        for (size_t i=0;i<count;++i) {
            auto image=api.assembly_get_image(assemblies[i]);
            if (image) if (auto klass=api.class_from_name(image,ns,name)) return klass;
        }
        return nullptr;
    };
    auto object=type("UnityEngine","Object"),go=type("UnityEngine","GameObject");
    auto component=type("UnityEngine","Component"),transform=type("UnityEngine","Transform");
    auto renderer=type("UnityEngine","CanvasRenderer"),canvas=type("UnityEngine","Canvas");
    auto text=type("TMPro","TextMeshProUGUI");
    if (!object || !go || !component || !transform || !renderer || !canvas || !text) return false;
    auto &m=methods;
    m.gameObject=method(api,component,"get_gameObject",Class);
    m.transform=method(api,component,"get_transform",Class);
    m.parent=method(api,transform,"get_parent",Class);
    m.name=method(api,object,"get_name",String);
    m.active=method(api,go,"get_activeInHierarchy",Boolean);
    m.alive=method(api,object,"op_Implicit",Boolean,Class,true);
    m.limit=method(api,text,"get_maxVisibleCharacters",Int32);
    m.setLimit=method(api,text,"set_maxVisibleCharacters",Void,Int32);
    m.renderer=method(api,text,"get_canvasRenderer",Class);
    m.cull=method(api,renderer,"get_cull",Boolean);
    m.setCull=method(api,renderer,"set_cull",Void,Boolean);
    m.find=method(api,go,"Find",Class,String,true);
    m.component=method(api,go,"GetComponent",Class,String);
    m.canvasEvent=method(api,canvas,"SendWillRenderCanvases",Void,None,true);
    m.generateMesh=method(api,text,"GenerateTextMesh",Void);
    // The HUD and panel controls are optional and must not disable label controls.
    auto utils=type("Beyond.Gameplay.View","CameraUtils"),manager=type("Beyond.Gameplay.View","CameraManager");
    m.cameraManager=method(api,utils,"get_cameraManager",Class,None,true);
    m.addUiMask=method(api,manager,"AddUICamCullingMaskConfig",Boolean,String,false,Int32);
    m.removeUiMask=method(api,manager,"RemoveUICamCullingMaskConfig",Boolean,String);
    m.activeSelf=method(api,go,"get_activeSelf",Boolean);
    m.setActive=method(api,go,"SetActive",Void,Boolean);
    // Finding existing labels by name is optional. New meshes are identified
    // from their own component, including labels created by page changes.
    return m.gameObject && m.transform && m.parent && m.name && m.active && m.alive &&
           m.limit && m.setLimit && m.renderer && m.cull && m.setCull && m.canvasEvent && m.generateMesh;
}
}
