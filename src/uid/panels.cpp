#include "panels.h"
#include "unity.h"

namespace ef::uid {
Object UnityScene::find_object(const char *name) {
    if (!methods.find) return nullptr;
    auto key=api.string_new(name);
    return key?call(methods.find,nullptr,&key):nullptr;
}

bool UnityScene::set_active(Object gameObject,bool value) {
    bool actual=!value;
    return methods.activeSelf && methods.setActive && set(methods.setActive,gameObject,&value) &&
           flag(methods.activeSelf,gameObject,actual) && actual==value;
}

bool WatermarkPanels::hide(UnityScene &scene,Object panel) {
    Weak *slot=nullptr;
    for (auto &handle:owned) {
        if (!handle) {if (!slot) slot=&handle;continue;}
        // The page reactivated a panel that is already owned.
        if (scene.matches(handle,panel)) return scene.set_active(panel,false);
    }
    // Never deactivate a panel without a handle to restore it.
    if (!slot || !(*slot=scene.watch(panel))) return false;
    return scene.set_active(panel,false);
}

void WatermarkPanels::frame(UnityScene &scene,bool hidden,std::uint64_t now) {
    for (auto &handle:owned) {
        if (!handle) continue;
        Object panel{};
        // Keep the handle on query errors so that a later frame can restore it.
        if (!scene.resolve(handle,panel) || (panel && hidden)) continue;
        if (panel && !scene.set_active(panel,true)) continue;
        scene.release(handle);
        handle=0;
    }
    if (!hidden || now<nextSearch) return;
    nextSearch=now+2000;
    for (auto name:{"WaterMarkGridPanel","WaterMarkCell","BottomNodeWatermarkUI"}) {
        // Find returns active objects only, so each deactivated match exposes the next.
        for (size_t i=0;i<owned.size();++i) {
            auto panel=scene.find_object(name);
            if (!panel || !hide(scene,panel)) break;
        }
    }
}

unsigned WatermarkPanels::hidden() const {
    unsigned count=0;
    for (auto handle:owned) count+=handle!=0;
    return count;
}
}
