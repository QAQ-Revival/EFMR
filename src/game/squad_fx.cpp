#include "squad_fx.h"
#include "il2cpp.h"
#include "squad_shortcut.h"
#include "squad_slots.h"
#include "world_tick.h"
#include "script/scripts.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <type_traits>

namespace ef::squad {
namespace {
using namespace il2cpp;
enum class State { Idle, Pending, Connecting, Unavailable, Ready };
constexpr const char *labels[]={"off","waiting for Unity","starting","unavailable","active"};
// The game's photo-mode outline effect. Its material is only a dependency
// of this asset, not loadable by itself.
constexpr const char *effectPath="assets/beyond/dynamicassets/gameplay/effects/vfx/p_fxgp_common_char_outline_01_nofade_asset.asset";
// Properties of HGRP/Effect/VFXCharacterOutline.
constexpr const char *tintColor="_TintColor",*outlineWidth="_OutlineWidth";
// A load that is not done after this long counts as failed.
constexpr uint64_t loadTimeout=30000;
constexpr uint64_t scanInterval=250;

// Beyond.Resource.StringPathHash and FAssetProxyHandle, value types of
// 8 and 20 bytes: the first comes back in RAX, the second through a hidden
// pointer, as for the same C++ structs.
struct PathHash {int64_t hash;};
struct AssetHandle {
    int32_t handleObject,assetProxy,assetObject;
    uint8_t handleType,logChannel;
    int32_t mainVersion;
};
static_assert(sizeof(PathHash)==8 && sizeof(AssetHandle)==20);
struct Color {float r,g,b,a;};
// Beyond.Rendering.AddMaterialConfig.
struct AddConfig {
    bool useColorTexture{};
    Object colorTextureName{};
};
static_assert(sizeof(AddConfig)==16);

using GetStatic=Object (*)(const void *);
using StaticBool=bool (*)(const void *);
using GetObject=Object (*)(Object,const void *);
using GetBool=bool (*)(Object,const void *);
using GetInt=int32_t (*)(Object,const void *);
using Member=Object (*)(Object,int32_t,const void *);
using MakeHash=PathHash (*)(Object,const void *);
using Load=AssetHandle (*)(PathHash,Object,uint8_t,const void *);
using HandleObject=Object (*)(AssetHandle *,const void *);
using HandleBool=bool (*)(AssetHandle *,const void *);
using HandleVoid=void (*)(AssetHandle *,const void *);
using Copy=void (*)(Object,Object,const void *);
using SetFloat=void (*)(Object,Object,float,const void *);
using GetColor=Color (*)(Object,Object,const void *);
using SetColor=void (*)(Object,Object,Color,const void *);
using Add=int32_t (*)(Object,Object,int32_t,AddConfig,const void *);
using Remove=void (*)(Object,int32_t,const void *);
using Destroy=void (*)(Object,const void *);

struct Settings {
    bool outline{};
    uint32_t color=0xffffff;
    float width=0.06f;
};

enum class Asset { None, Loading, Ready, Failed };
constexpr const char *assetLabels[]={"none","loading","ready","failed"};

struct Fx;
struct Ops {
    Fx &s;
    // The members' EntityRenderHelper, watched by the slots that attach.
    const std::array<Object,slotCount> *helpers{};
    bool attach(size_t index,const void *controller,Slot &slot);
    void detach(Slot &slot);
};

struct Fx {
    uid::UnityApi api;
    Fields fields;
    Object (*object_new)(Object){};
    Weak (*gchandle_new)(Object,bool){};
    Object (*class_get_type)(Object){};
    Object (*type_get_object)(Object){};
    Object (*object_get_class)(Object){};
    Object (*class_from_type)(Object){};
    std::atomic<State> state{State::Idle};
    std::atomic<bool> wanted{};
    std::atomic<DWORD> mainThread{};
    // Method infos, passed back to the methods they describe.
    struct {
        Object tick{},player{},loading{},count{},member{},model{},helper{};
        Object initialized{},initing{},hash{},load{},get{},done{},error{},dispose{};
        Object copy{},setFloat{},getColor{},setColor{},add{},remove{},destroy{};
    } m;
    GetStatic player{};
    GetBool loading{};
    GetInt count{};
    Member member{};
    GetObject model{},helper{};
    StaticBool initialized{},initing{};
    MakeHash hash{};
    Load load{};
    HandleObject get{};
    HandleBool done{},error{};
    HandleVoid dispose{};
    Copy copy{};
    SetFloat setFloat{};
    GetColor getColor{};
    SetColor setColor{};
    Add add{};
    Remove remove{};
    Destroy destroy{};
    Object materialClass{},effectClass{},effectType{};
    // Keeps the System.Type of the effect alive for the loader.
    Weak typeHandle{};
    // GamePlayer.squadManager, EntityRenderHelper.m_rendererAndMaterialController,
    // EntityVFXAddictiveMaterialAsset.data, EntityVFXAddictiveMaterialData.material
    // and rendererMask, Object.m_CachedPtr.
    size_t squad=SIZE_MAX,controller=SIZE_MAX,data=SIZE_MAX,material=SIZE_MAX,mask=SIZE_MAX,cachedPtr=SIZE_MAX;
    // RootCategory.Main.
    uint8_t mainCategory{};
    // Written by the connecting thread before it publishes the state.
    std::string missing;
    // Published by the render thread under guard.
    std::mutex guard;
    Settings published;
    std::atomic<unsigned> revision{};
    Shortcut shortcut;
    // Main thread only.
    unsigned applied{};
    Settings active;
    uint64_t nextScan{},loadStarted{};
    Asset asset=Asset::None;
    const char *failedStep{};
    AssetHandle handle{};
    // Strong handle of the effect's material, and the mask the effect uses.
    Weak source{};
    int32_t rendererMask{};
    Roster<Ops> roster;
    // Report.
    std::atomic<int> assetState{};
    std::atomic<const char *> failure{};
    std::array<std::atomic<int32_t>,slotCount> handles{};
    std::atomic<uint64_t> loads{},attaches{},removals{},refusals{},failures{};
    // Render thread only.
    struct Snapshot {
        State state=State::Idle;
        int asset{};
        const char *failure{};
        std::array<int32_t,slotCount> handles{};
        uint64_t loads{},attaches{},removals{},refusals{},failures{};
        bool hidden{};
        bool operator==(const Snapshot &) const=default;
    } reported;
    unsigned attempts{};
    uint64_t nextAttempt{};
    Fx() {for (auto &h:handles) h.store(-1);}
};
// The loader pins the runtime for the process lifetime: never destroyed.
Fx &fx() {static auto *s=new Fx;return *s;}

bool on_main(const Fx &s) {return s.mainThread.load(std::memory_order_relaxed)==GetCurrentThreadId();}

bool alive(const Fx &s,Object o) {
    if (!o) return false;
    Object native{};
    std::memcpy(&native,static_cast<char *>(o)+s.cachedPtr,sizeof(native));
    return native!=nullptr;
}
Object field(Object o,size_t offset) {
    Object value{};
    if (o) std::memcpy(&value,static_cast<char *>(o)+offset,sizeof(value));
    return value;
}

// A private copy of the effect's material, its colour and width set, added
// to every renderer the effect itself covers.
bool Ops::attach(size_t index,const void *controller,Slot &slot) {
    const auto source=s.api.gchandle_get_target(s.source);
    const auto material=source?s.object_new(s.materialClass):nullptr;
    if (!material) return false;
    const auto handle=s.gchandle_new(material,false);
    try {
        s.copy(material,source,s.m.copy);
        const auto tint=s.api.string_new(tintColor);
        auto color=s.getColor(source,tint,s.m.getColor);
        color.r=float(s.active.color>>16&0xff)/255;
        color.g=float(s.active.color>>8&0xff)/255;
        color.b=float(s.active.color&0xff)/255;
        s.setColor(material,tint,color,s.m.setColor);
        s.setFloat(material,s.api.string_new(outlineWidth),s.active.width,s.m.setFloat);
        const auto added=s.add(const_cast<void *>(controller),material,s.rendererMask,AddConfig{},s.m.add);
        if (added>=0) {
            slot.handle=added;
            slot.material=handle;
            slot.helper=s.api.gchandle_new_weakref((*helpers)[index],false);
            s.handles[index].store(added,std::memory_order_relaxed);
            s.attaches.fetch_add(1,std::memory_order_relaxed);
            return true;
        }
        s.refusals.fetch_add(1,std::memory_order_relaxed);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    // Never added: nothing else refers to the copy.
    try {s.destroy(material,s.m.destroy);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.api.gchandle_free(handle);
    return false;
}

// Removes only this module's own handle. If the member's renderers are
// gone, so is every use of the copy. A removal that fails leaves the copy
// to the game rather than destroy a material still in use.
void Ops::detach(Slot &slot) {
    const auto helper=s.api.gchandle_get_target(slot.helper);
    const auto material=s.api.gchandle_get_target(slot.material);
    bool removed=true;
    if (alive(s,helper)) {
        try {
            s.remove(const_cast<void *>(slot.controller),slot.handle,s.m.remove);
            s.removals.fetch_add(1,std::memory_order_relaxed);
        } catch (...) {
            removed=false;
            s.failures.fetch_add(1,std::memory_order_relaxed);
        }
    }
    if (removed && alive(s,material))
        try {s.destroy(material,s.m.destroy);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.api.gchandle_free(slot.material);
    s.api.gchandle_free(slot.helper);
}

void clear(Fx &s) {
    if (s.roster.empty()) return;
    Ops ops{s};
    s.roster.clear(ops);
    for (auto &h:s.handles) h.store(-1,std::memory_order_relaxed);
}

void release_asset(Fx &s,Asset next) {
    if (s.source) s.api.gchandle_free(s.source);
    s.source=0;
    if (s.asset==Asset::Loading || s.asset==Asset::Ready)
        try {s.dispose(&s.handle,s.m.dispose);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.handle={};
    s.asset=next;
    s.assetState.store(int(next),std::memory_order_relaxed);
}
void fail(Fx &s,const char *step) {
    release_asset(s,Asset::Failed);
    s.failure.store(step,std::memory_order_relaxed);
}

// Loads the effect once per switch-on and waits for it. A failure stays
// until the next F10 or switch.
bool effect(Fx &s,uint64_t now) {
    if (s.asset==Asset::Ready) {
        // The resource system can unload the effect between maps.
        if (alive(s,s.api.gchandle_get_target(s.source))) return true;
        clear(s);
        release_asset(s,Asset::None);
    }
    if (s.asset==Asset::Failed) return false;
    if (s.asset==Asset::None) {
        if (!s.initialized(s.m.initialized) || s.initing(s.m.initing)) return false;
        const auto path=s.api.string_new(effectPath);
        if (!path) return false;
        try {s.handle=s.load(s.hash(path,s.m.hash),s.effectType,s.mainCategory,s.m.load);}
        catch (...) {
            s.failures.fetch_add(1,std::memory_order_relaxed);
            fail(s,"load call");
            return false;
        }
        s.asset=Asset::Loading;
        s.assetState.store(int(Asset::Loading),std::memory_order_relaxed);
        s.loadStarted=now;
        s.loads.fetch_add(1,std::memory_order_relaxed);
    }
    Object asset{};
    // A failing call to the loader is reported once, not retried.
    try {
        if (s.error(&s.handle,s.m.error)) {fail(s,"load error");return false;}
        if (!s.done(&s.handle,s.m.done)) {
            if (now-s.loadStarted>loadTimeout) fail(s,"load timeout");
            return false;
        }
        asset=s.get(&s.handle,s.m.get);
    } catch (...) {
        s.failures.fetch_add(1,std::memory_order_relaxed);
        fail(s,"load state");
        return false;
    }
    if (!asset) {fail(s,"no asset");return false;}
    if (s.object_get_class(asset)!=s.effectClass) {fail(s,"asset type");return false;}
    const auto data=field(asset,s.data);
    if (!data) {fail(s,"no effect data");return false;}
    const auto material=field(data,s.material);
    if (!alive(s,material) || s.object_get_class(material)!=s.materialClass) {fail(s,"no material");return false;}
    std::memcpy(&s.rendererMask,static_cast<char *>(data)+s.mask,sizeof(s.rendererMask));
    s.source=s.gchandle_new(material,false);
    s.asset=Asset::Ready;
    s.assetState.store(int(Asset::Ready),std::memory_order_relaxed);
    return true;
}

// The material controller of each squad member, null for an empty slot.
// Every effect of this module works on these members.
bool members(Fx &s,std::array<const void *,slotCount> &out,std::array<Object,slotCount> &helpers) {
    out={};
    helpers={};
    const auto player=s.player(s.m.player);
    const auto squad=field(player,s.squad);
    if (!squad || s.loading(squad,s.m.loading)) return false;
    const auto count=std::min<int32_t>(s.count(squad,s.m.count),int32_t(slotCount));
    for (int32_t i=0;i<count;++i) {
        const auto entity=s.member(squad,i,s.m.member);
        const auto model=entity?s.model(entity,s.m.model):nullptr;
        const auto helper=model?s.helper(model,s.m.helper):nullptr;
        if (!alive(s,helper)) continue;
        helpers[i]=helper;
        out[i]=field(helper,s.controller);
    }
    return true;
}

void scan(Fx &s,uint64_t now) {
    if (!s.active.outline || s.shortcut.hidden()) {
        clear(s);
        if (!s.active.outline) release_asset(s,s.asset==Asset::Failed?Asset::Failed:Asset::None);
        return;
    }
    std::array<const void *,slotCount> wanted;
    std::array<Object,slotCount> helpers;
    // Loading a squad or a map, or no world: nothing stays attached.
    if (!members(s,wanted,helpers) || !effect(s,now)) {
        clear(s);
        return;
    }
    for (size_t i=0;i<slotCount;++i)
        if (s.roster.slots[i].controller!=wanted[i]) s.handles[i].store(-1,std::memory_order_relaxed);
    Ops ops{s,&helpers};
    s.roster.sync(wanted,ops);
}

// Runs after the game's TailLateTick and the free camera.
void tick(void *,float) {
    auto &s=fx();
    if (!on_main(s)) return;
    const bool wanted=s.wanted.load(std::memory_order_relaxed);
    const auto revision=s.revision.load(std::memory_order_acquire);
    // Off and nothing held: a few comparisons per frame.
    if (!wanted && revision==s.applied && s.roster.empty() && s.asset!=Asset::Loading && s.asset!=Asset::Ready) return;
    try {
        if (revision!=s.applied) {
            {
                std::lock_guard lock(s.guard);
                s.active=s.published;
            }
            s.applied=revision;
            // New colour or width: attach again. A failed load is tried again.
            clear(s);
            release_asset(s,Asset::None);
            s.failure.store(nullptr,std::memory_order_relaxed);
            s.nextScan=0;
        }
        const auto now=GetTickCount64();
        if (now<s.nextScan) return;
        s.nextScan=now+scanInterval;
        scan(s,now);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
}

// Every class, method, field and enum value the outline uses. Any one
// missing leaves the whole module unavailable.
bool discover(Fx &s,Object domain) {
    auto &api=s.api;
    size_t count{};
    auto assemblies=api.domain_get_assemblies(domain,&count);
    if (!assemblies || !count) return false;
    auto type=[&](const char *ns,const char *name)->Object {
        for (size_t i=0;i<count;++i)
            if (auto image=api.assembly_get_image(assemblies[i]))
                if (auto klass=api.class_from_name(image,ns,name)) return klass;
        return nullptr;
    };
    s.missing.clear();
    auto add=[&](const std::string &item) {s.missing+=(s.missing.empty()?"":",")+item;};
    auto need=[&](Object &slot,Object klass,const char *label,const char *name,int result,
                  std::initializer_list<Param> params,bool isStatic=false) {
        slot=klass?find(api,klass,name,result,params,isStatic):nullptr;
        if (!slot) add(std::string(label)+'.'+name);
    };
    auto offset=[&](size_t &slot,Object klass,const char *label,const char *name) {
        const auto f=klass?s.fields.class_get_field_from_name(klass,name):nullptr;
        slot=f?s.fields.field_get_offset(f):SIZE_MAX;
        if (slot==SIZE_MAX) add(std::string(label)+'.'+name);
    };
    const auto manager=type("Beyond.Gameplay.View","CameraManager");
    const auto game=type("Beyond.Gameplay","GameInstance");
    const auto player=type("Beyond.Gameplay","GamePlayer");
    const auto squad=type("Beyond.Gameplay.Core","SquadManager");
    const auto entity=type("Beyond.Gameplay.Core","Entity");
    const auto model=type("Beyond.Gameplay.View","BaseModelComponent");
    const auto helper=type("Beyond.Gameplay.View","EntityRenderHelper");
    const auto controller=type("Beyond.Rendering","EntityRenderHelperMaterialController");
    const auto resources=type("Beyond.Resource","ResourceManager");
    const auto loader=type("Beyond.Resource","I18NAssetLoader");
    const auto pathHash=type("Beyond.Resource","StringPathHash");
    const auto handle=type("Beyond.Resource","FAssetProxyHandle");
    const auto category=type("Beyond.Resource","RootCategory");
    const auto effectData=type("Beyond.Rendering","EntityVFXAddictiveMaterialData");
    const auto object=type("UnityEngine","Object");
    s.effectClass=type("Beyond.Rendering","EntityVFXAddictiveMaterialAsset");
    s.materialClass=type("UnityEngine","Material");
    if (!s.effectClass) add("EntityVFXAddictiveMaterialAsset");
    if (!s.materialClass) add("Material");
    auto &m=s.m;
    need(m.tick,manager,"CameraManager","TailLateTick",Void,{{Float}});
    need(m.player,game,"GameInstance","get_player",Class,{},true);
    need(m.loading,squad,"SquadManager","get_isSquadLoading",Boolean,{});
    need(m.count,squad,"SquadManager","get_slotCount",Int32,{});
    need(m.member,squad,"SquadManager","GetMemberBySlot",Class,{integer});
    need(m.model,entity,"Entity","get_modelCom",Class,{});
    need(m.helper,model,"BaseModelComponent","get_entityRenderHelper",Class,{});
    need(m.initialized,resources,"ResourceManager","IsInitialized",Boolean,{},true);
    need(m.initing,resources,"ResourceManager","IsAsyncIniting",Boolean,{},true);
    need(m.hash,pathHash,"StringPathHash","CreateStringPathHash",ValueType,{{String}},true);
    need(m.load,loader,"I18NAssetLoader","Load",ValueType,{{ValueType},{Class},integer},true);
    need(m.get,handle,"FAssetProxyHandle","Get",Class,{});
    need(m.done,handle,"FAssetProxyHandle","get_isDone",Boolean,{});
    need(m.error,handle,"FAssetProxyHandle","get_hasError",Boolean,{});
    need(m.dispose,handle,"FAssetProxyHandle","Dispose",Void,{});
    need(m.setFloat,s.materialClass,"Material","SetFloat",Void,{{String},{Float}});
    need(m.getColor,s.materialClass,"Material","GetColor",ValueType,{{String}});
    need(m.setColor,s.materialClass,"Material","SetColor",Void,{{String},{ValueType}});
    need(m.add,controller,"EntityRenderHelperMaterialController","AddMaterialToAllRenderer",Int32,{{Class},integer,{ValueType}});
    need(m.remove,controller,"EntityRenderHelperMaterialController","RemoveMaterialFromAllRenderer",Void,{integer});
    need(m.destroy,object,"Object","Destroy",Void,{{Class}},true);
    // Material(Material): the other one-argument constructors take a Shader
    // or a string.
    if (s.materialClass) {
        Object iter{};
        while (auto method=api.class_get_methods(s.materialClass,&iter))
            if (!std::strcmp(api.method_get_name(method),".ctor") && api.method_get_param_count(method)==1 &&
                s.class_from_type(api.method_get_param(method,0))==s.materialClass) m.copy=method;
    }
    if (!m.copy) add("Material.ctor(Material)");
    offset(s.squad,player,"GamePlayer","squadManager");
    offset(s.controller,helper,"EntityRenderHelper","m_rendererAndMaterialController");
    offset(s.data,s.effectClass,"EntityVFXAddictiveMaterialAsset","data");
    offset(s.material,effectData,"EntityVFXAddictiveMaterialData","material");
    offset(s.mask,effectData,"EntityVFXAddictiveMaterialData","rendererMask");
    offset(s.cachedPtr,object,"Object","m_CachedPtr");
    // RootCategory is an enum of bytes: its members are static literal fields.
    bool main=false;
    if (category) {
        Object iter{};
        while (auto f=s.fields.class_get_fields(category,&iter))
            if (const auto name=s.fields.field_get_name(f);name && !std::strcmp(name,"Main")) {
                uint64_t value{};
                s.fields.field_static_get_value(f,&value);
                s.mainCategory=uint8_t(value);
                main=value<256;
            }
    }
    if (!main) add("RootCategory.Main");
    s.effectType=s.effectClass?s.type_get_object(s.class_get_type(s.effectClass)):nullptr;
    if (s.effectClass && !s.effectType) add("EntityVFXAddictiveMaterialAsset type object");
    else if (s.effectType && !s.typeHandle) s.typeHandle=s.gchandle_new(s.effectType,false);
    return s.missing.empty();
}

bool link(Fx &s,HMODULE game) {
    auto &m=s.m;
    auto bind=[&](Object method,auto &fn,const char *name) {
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(entry(method,game));
        if (!fn) s.missing+=std::string(s.missing.empty()?"":",")+name+" entry";
    };
    bind(m.player,s.player,"get_player");
    bind(m.loading,s.loading,"get_isSquadLoading");
    bind(m.count,s.count,"get_slotCount");
    bind(m.member,s.member,"GetMemberBySlot");
    bind(m.model,s.model,"get_modelCom");
    bind(m.helper,s.helper,"get_entityRenderHelper");
    bind(m.initialized,s.initialized,"IsInitialized");
    bind(m.initing,s.initing,"IsAsyncIniting");
    bind(m.hash,s.hash,"CreateStringPathHash");
    bind(m.load,s.load,"Load");
    bind(m.get,s.get,"Get");
    bind(m.done,s.done,"get_isDone");
    bind(m.error,s.error,"get_hasError");
    bind(m.dispose,s.dispose,"Dispose");
    bind(m.copy,s.copy,"Material.ctor");
    bind(m.setFloat,s.setFloat,"SetFloat");
    bind(m.getColor,s.getColor,"GetColor");
    bind(m.setColor,s.setColor,"SetColor");
    bind(m.add,s.add,"AddMaterialToAllRenderer");
    bind(m.remove,s.remove,"RemoveMaterialFromAllRenderer");
    bind(m.destroy,s.destroy,"Destroy");
    return s.missing.empty();
}

State connect(Fx &s) {
    const auto game=GetModuleHandleW(L"GameAssembly.dll");
    if (!game) return State::Pending;
    auto resolve=[&](auto &fn,const char *name) {
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(game,name));
        return fn!=nullptr;
    };
    if (!s.api.bind(game) || !s.fields.bind(game) || !resolve(s.object_new,"il2cpp_object_new") ||
        !resolve(s.gchandle_new,"il2cpp_gchandle_new") || !resolve(s.class_get_type,"il2cpp_class_get_type") ||
        !resolve(s.type_get_object,"il2cpp_type_get_object") || !resolve(s.object_get_class,"il2cpp_object_get_class") ||
        !resolve(s.class_from_type,"il2cpp_class_from_type")) {
        s.missing="il2cpp exports";
        return State::Unavailable;
    }
    const auto domain=s.api.domain_get();
    if (!domain) return State::Pending;
    const auto thread=s.api.thread_attach(domain);
    if (!thread) return State::Unavailable;
    const bool found=discover(s,domain);
    s.api.thread_detach(thread);
    if (!found || !link(s,game)) return State::Unavailable;
    const auto main=game_thread();
    if (!main) return State::Pending;
    s.mainThread.store(main);
    if (!world::attach(entry(s.m.tick,game),world::Squad,&tick)) {
        s.missing="TailLateTick hook";
        return State::Unavailable;
    }
    return State::Ready;
}
}

void configure(const Scripts &scripts,std::ostream &log) {
    auto &s=fx();
    const auto &options=scripts.options();
    s.shortcut.configure(scripts,log);
    {
        std::lock_guard lock(s.guard);
        s.published={options.outline,options.outlineColor,options.outlineWidth};
    }
    s.revision.fetch_add(1,std::memory_order_release);
    const bool wanted=options.outline;
    if (s.wanted.exchange(wanted)!=wanted) log<<"Squad outline "<<(wanted?"requested":"released")<<'\n';
    const auto state=s.state.load();
    if (wanted && (state==State::Idle || state==State::Unavailable)) {
        s.attempts=0;
        s.nextAttempt=0;
        s.state.store(State::Pending);
    } else if (!wanted && state==State::Pending) s.state.store(State::Idle);
}

void sample(const Frame &input,std::ostream &log) {fx().shortcut.sample(input,log);}

void on_frame() {
    auto &s=fx();
    if (s.state.load()!=State::Pending || !s.wanted.load()) return;
    // The device and the first frames can predate the managed game code.
    // Leave the launch handshake a few seconds, then retry with backoff.
    const auto now=GetTickCount64();
    if (!s.nextAttempt) {s.nextAttempt=now+3000;return;}
    if (now<s.nextAttempt) return;
    if (s.attempts==6) {s.state.store(State::Unavailable);return;}
    s.nextAttempt=now+(1000ull<<s.attempts++);
    s.state.store(State::Connecting);
    try {
        std::thread([&s] {
            try {s.state.store(connect(s));}
            catch (...) {s.state.store(State::Unavailable);}
        }).detach();
    } catch (...) {s.state.store(State::Unavailable);}
}

void report(std::ostream &log) {
    auto &s=fx();
    Fx::Snapshot now{s.state.load(),s.assetState.load(),s.failure.load(),{},s.loads.load(),s.attaches.load(),
        s.removals.load(),s.refusals.load(),s.failures.load(),s.shortcut.hidden()};
    for (size_t i=0;i<slotCount;++i) now.handles[i]=s.handles[i].load();
    if (now==s.reported) return;
    s.reported=now;
    log<<"Squad outline "<<labels[unsigned(now.state)]<<(s.wanted.load()?"":" (switched off)")
       <<" asset="<<assetLabels[now.asset];
    if (now.failure) log<<" ("<<now.failure<<')';
    log<<" slots=";
    for (size_t i=0;i<slotCount;++i) {
        if (i) log<<',';
        if (now.handles[i]<0) log<<'-';
        else log<<now.handles[i];
    }
    log<<" hidden="<<now.hidden<<" loads="<<now.loads<<" attaches="<<now.attaches<<" removals="<<now.removals
       <<" refusals="<<now.refusals<<" failures="<<now.failures;
    // Written by the connecting thread before it publishes the state.
    if (now.state==State::Unavailable && !s.missing.empty()) log<<" missing="<<s.missing;
    log<<std::endl;
}
}
