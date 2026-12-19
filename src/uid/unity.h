#pragma once
#include "controller.h"
#include <windows.h>

namespace ef::uid {
// A deliberately small managed API. The only strings read from Unity
// are node names, never TMP_Text.text or any user/account property.
struct UnityApi {
    Object (*domain_get)(){};
    Object (*thread_attach)(Object){};
    void (*thread_detach)(Object){};
    Object *(*domain_get_assemblies)(Object,size_t *){};
    Object (*assembly_get_image)(Object){};
    Object (*class_from_name)(Object,const char *,const char *){};
    Object (*class_get_parent)(Object){};
    Object (*class_get_methods)(Object,Object *){};
    const char *(*method_get_name)(Object){};
    uint32_t (*method_get_param_count)(Object){};
    Object (*method_get_param)(Object,uint32_t){};
    Object (*method_get_return_type)(Object){};
    uint32_t (*method_get_flags)(Object,uint32_t *){};
    int (*type_get_type)(Object){};
    Object (*runtime_invoke)(Object,Object,Object *,Object *){};
    Object (*object_unbox)(Object){};
    Object (*string_new)(const char *){};
    int32_t (*string_length)(Object){};
    const char16_t *(*string_chars)(Object){};
    Weak (*gchandle_new_weakref)(Object,bool){};
    Object (*gchandle_get_target)(Weak){};
    void (*gchandle_free)(Weak){};
    bool bind(HMODULE module);
};

enum class CameraMask { Missing, Failed, Applied };

struct UnityScene final : Scene {
    UnityApi api;
    struct Methods {
        Object gameObject{},transform{},parent{},name{},active{},alive{};
        Object limit{},setLimit{},renderer{},cull{},setCull{};
        Object find{},component{};
        Object canvasEvent{},generateMesh{};
        Object cameraManager{},addUiMask{},removeUiMask{};
        Object activeSelf{},setActive{};
    } methods;
    bool discover(Object domain);
    Object find(Target target) override;
    // Adds or removes the runtime's own entry in the game's UI camera mask list.
    CameraMask ui_camera_mask(bool hide);
    Object find_object(const char *name);
    bool set_active(Object gameObject,bool value);
    Target identify_object(Object object) override;
    Weak watch(Object object) override;
    bool resolve(Weak handle,Object &result) override;
    bool matches(Weak handle,Object object) override {return api.gchandle_get_target(handle)==object;}
    void release(Weak handle) override;
    bool active(Object object) override;
    bool read(Object object,Display &state) override;
    bool change(Object object,Display before,Display after) override;
private:
    Object call(Object method,Object instance,Object *args=nullptr);
    bool set(Object method,Object instance,Object value);
    bool flag(Object method,Object instance,bool &value,Object *args=nullptr);
};
}
