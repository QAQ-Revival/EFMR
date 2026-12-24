#include "squad_fx.h"
#include "il2cpp.h"
#include "squad_shortcut.h"
#include "squad_slots.h"
#include "world_tick.h"
#include "script/scripts.h"
#include <MinHook.h>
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
// The effect is made for a short flash. It asks the upscaler to ignore history,
// leaves no motion vectors and adds up wherever two renderers overlap, so a
// thin line that stays on shimmers, more so with generated frames. The private
// copy takes part in history with its own motion and draws one even colour.
constexpr struct {const char *name;float value;} steady[]={
    {"_Responsive",0},{"_EnableTransparentMV",1},
    // Blend factors: One, Zero.
    {"_MVSrcColorBlend",1},{"_MVDstColorBlend",0},{"_SrcBlend",1},{"_DstBlend",0}
};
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
using SetPerDraw=void (*)(Object,int32_t,float,int32_t,const void *);

constexpr const char *kindNames[]={"RainEffectIntensity","WetEffectIntensity","WetEffectGlobalIntensity","SnowEffectIntensity"};
constexpr const char *channelNames[]={"CHARACTER_RAIN_EFFECT_INTENSITY_CHANNEL_BIT","CHARACTER_WET_EFFECT_INTENSITY_CHANNEL_BIT",
                                      "CHARACTER_WET_EFFECT_GLOBAL_INTENSITY_CHANNEL_BIT","CHARACTER_SNOW_EFFECT_INTENSITY_CHANNEL_BIT"};
constexpr const char *wetLabels[]={"rain","wet","wetGlobal","snow"};

struct Settings {
    struct Style {uint32_t color;float width;};
    std::array<Style,slotCount> styles{};
    Wetness wetness;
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
    Object (*object_get_virtual_method)(Object,Object){};
    HMODULE game{};
    std::atomic<State> state{State::Idle};
    // Either effect is switched on; each one on its own.
    std::atomic<bool> wanted{},outlineWanted{},wetWanted{};
    // outline_key is bound: the loaded effect stays for its next press.
    std::atomic<bool> switchable{};
    std::atomic<DWORD> mainThread{};
    // Method infos, passed back to the methods they describe.
    struct {
        Object tick{},player{},loading{},count{},member{},model{},helper{};
        Object initialized{},initing{},hash{},load{},get{},done{},error{},dispose{};
        Object copy{},setFloat{},getColor{},setColor{},add{},remove{},destroy{};
        Object setPerDraw{},writePerDraw{};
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
    // EntityRenderHelperCustomPerDrawType of each Kind, EntityVFXRendererMask.All,
    // and the readable EntityRenderHelperMaterialController.m_customPerDrawDataController
    // and its m_characterEnvironmentEffectPackedValue.
    std::array<int32_t,KindCount> kinds{};
    unsigned available{};
    int32_t allRenderers{};
    size_t perDraw=SIZE_MAX,packed=SIZE_MAX;
    // EntityRenderHelperMaterialController.SetFloatToCustomPerDraw behind the
    // detour, set before it is enabled. Every write of the game ends here.
    std::atomic<SetPerDraw> writePerDraw{};
    // Written by the connecting thread before it publishes the state: what
    // the squad scan lacks, and what each effect lacks on its own.
    std::string missing,outlineMissing,wetMissing,wetNote;
    bool outlineReady{},wetReady{},holding{};
    // Published by the render thread under guard.
    std::mutex guard;
    Settings published;
    std::atomic<unsigned> revision{};
    Shortcut shortcut;
    // Render thread only: where outline_key saves the switch.
    std::filesystem::path base;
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
    WetTeam wet;
    // This module is writing: the detour lets the value through.
    bool writing{};
    // Report.
    std::atomic<int> assetState{};
    std::atomic<const char *> failure{};
    std::array<std::atomic<int32_t>,slotCount> handles{};
    std::atomic<uint64_t> loads{},attaches{},removals{},refusals{},failures{};
    // Count member updates as before, plus separate channel outcomes.
    std::atomic<uint64_t> pushes{},rewrites{},returns{};
    std::array<std::atomic<int64_t>,slotCount> packedShown{};
    struct Counters {
        std::atomic<unsigned> drift{},restored{},kept{},missed{},held{};
    };
    std::array<Counters,KindCount> counters{};
    // Four slot bits per channel.
    std::atomic<unsigned> matched{},unavailable{};
    // Render thread only.
    struct Snapshot {
        State state=State::Idle;
        int asset{};
        const char *failure{};
        std::array<int32_t,slotCount> handles{};
        uint64_t loads{},attaches{},removals{},refusals{},failures{};
        bool operator==(const Snapshot &) const=default;
    } reported;
    struct WetSnapshot {
        State state=State::Idle;
        std::array<int64_t,slotCount> packed{-1,-1,-1,-1};
        uint64_t pushes{},rewrites{},returns{},failures{};
        unsigned requested{},matched{},unavailable{};
        struct Channel {
            unsigned drift{},restored{},kept{},missed{},held{};
            bool operator==(const Channel &) const=default;
        };
        std::array<Channel,KindCount> channels{};
        bool operator==(const WetSnapshot &) const=default;
    } wetReported;
    unsigned requested{};
    bool outlineReported{},wetReportedOnce{};
    unsigned attempts{};
    uint64_t nextAttempt{};
    Fx() {
        for (auto &h:handles) h.store(-1);
        for (auto &p:packedShown) p.store(-1);
    }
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
        const auto style=s.active.styles[index];
        color.r=float(style.color>>16&0xff)/255;
        color.g=float(style.color>>8&0xff)/255;
        color.b=float(style.color&0xff)/255;
        s.setColor(material,tint,color,s.m.setColor);
        s.setFloat(material,s.api.string_new(outlineWidth),style.width,s.m.setFloat);
        for (const auto &[name,value]:steady) s.setFloat(material,s.api.string_new(name),value,s.m.setFloat);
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

// The environment float is a container for four bytes. Always compare
// the original controller as a helper can outlive its material state.
Object per_draw(const Fx &s,Object helper) {
    return field(field(helper,s.controller),s.perDraw);
}

WetResult apply_wet(Fx &s,WetMember &member,const Wetness &want,std::optional<uint32_t> &word) {
    const auto helper=s.api.gchandle_get_target(member.helper);
    const auto controller=s.api.gchandle_get_target(member.perDraw);
    auto read=[&]() -> std::optional<uint32_t> {
        if (!controller || !alive(s,helper) || per_draw(s,helper)!=controller) return {};
        uint32_t bits;
        std::memcpy(&bits,static_cast<char *>(controller)+s.packed,sizeof(bits));
        return bits;
    };
    word=read();
    auto set=[&](Kind kind,float value) -> std::optional<uint32_t> {
        try {
            const auto method=s.object_get_virtual_method(helper,s.m.setPerDraw);
            if (auto write=reinterpret_cast<SetPerDraw>(entry(method,s.game))) {
                struct Scope {bool &flag;~Scope() {flag=false;}} scope{s.writing=true};
                write(helper,s.kinds[kind],value,s.allRenderers,method);
                return read();
            }
        } catch (...) {}
        s.failures.fetch_add(1,std::memory_order_relaxed);
        return {};
    };
    const auto owned=member.state.owned();
    const auto releasing=owned&~want.mask();
    const auto result=member.state.apply(want,s.available,word,set);
    if (result.written) ++s.pushes;
    if (result.drift) ++s.rewrites;
    if (result.restored || result.kept) ++s.returns;
    for (unsigned k=0;k<KindCount;++k) {
        auto &c=s.counters[k];
        const auto bit=channel(Kind(k));
        if (result.drift&bit) ++c.drift;
        if (result.restored&bit) ++c.restored;
        if (result.kept&bit) ++c.kept;
        if (result.unavailable&releasing&bit) ++c.missed;
    }
    return result;
}

// Ticks of the game write a channel again and again while its own rain or
// wetness changes. For a held channel the override goes through instead, once
// per scan so that renderers added meanwhile get it too; the rest are dropped.
void write_per_draw(Object self,int32_t type,float value,int32_t mask,const void *method) {
    auto &s=fx();
    const auto next=s.writePerDraw.load(std::memory_order_acquire);
    if (on_main(s) && !s.writing && !s.wet.empty()) {
        unsigned k{};
        while (k<KindCount && !((s.available&channel(Kind(k))) && s.kinds[k]==type)) ++k;
        const auto controller=k<KindCount?field(self,s.perDraw):nullptr;
        if (controller) for (auto &member:s.wet.slots) {
            if (!member.perDraw || s.api.gchandle_get_target(member.perDraw)!=controller) continue;
            const auto held=member.state.hold(Kind(k),value);
            if (!held) break;
            s.counters[k].held.fetch_add(1,std::memory_order_relaxed);
            uint32_t bits;
            std::memcpy(&bits,static_cast<char *>(controller)+s.packed,sizeof(bits));
            const auto bit=channel(Kind(k));
            if ((member.forwarded&bit) && intensity(bits,Kind(k))==member.state.records[k].written) return;
            member.forwarded|=bit;
            value=*held;
            break;
        }
    }
    next(self,type,value,mask,method);
}

void release_wet(Fx &s,WetMember &member) {
    if (member.state.owned()) {
        std::optional<uint32_t> word;
        try {apply_wet(s,member,{},word);}
        catch (...) {++s.failures;}
    }
    s.api.gchandle_free(member.helper);
    s.api.gchandle_free(member.perDraw);
    member={};
}

void clear_wet(Fx &s) {
    if (s.wet.empty() && !s.unavailable.load(std::memory_order_relaxed)) return;
    for (auto &member:s.wet.slots) if (member.helper) release_wet(s,member);
    for (auto &p:s.packedShown) p.store(-1,std::memory_order_relaxed);
    s.matched.store(0,std::memory_order_relaxed);
    s.unavailable.store(0,std::memory_order_relaxed);
}

void update_wet(Fx &s,const std::array<Object,slotCount> &helpers) {
    std::array<Object,slotCount> controllers{};
    for (size_t i=0;i<slotCount;++i) if (helpers[i]) controllers[i]=per_draw(s,helpers[i]);
    s.wet.sync([&](const WetMember &old,size_t i) {
        // A temporarily unreadable controller does not erase this member's
        // observations. A replacement controller must start from scratch.
        return helpers[i] && s.api.gchandle_get_target(old.helper)==helpers[i] &&
               (!controllers[i] || s.api.gchandle_get_target(old.perDraw)==controllers[i]);
    },[&](WetMember &old){release_wet(s,old);});

    unsigned matched{},unavailable{};
    for (size_t i=0;i<slotCount;++i) {
        auto &member=s.wet.slots[i];
        std::optional<uint32_t> word;
        if (helpers[i]) {
            if (!member.helper && controllers[i]) {
                const auto h=s.api.gchandle_new_weakref(helpers[i],false);
                const auto p=s.api.gchandle_new_weakref(controllers[i],false);
                if (h && p) member={h,p};
                else {
                    if (h) s.api.gchandle_free(h);
                    if (p) s.api.gchandle_free(p);
                }
            }
            WetResult result;
            member.forwarded=0;
            if (member.helper) result=apply_wet(s,member,s.active.wetness,word);
            else result.unavailable=s.active.wetness.mask();
            for (unsigned k=0;k<KindCount;++k) {
                const auto bit=1u<<(k*slotCount+i);
                if (result.matched&channel(Kind(k))) matched|=bit;
                if (result.unavailable&channel(Kind(k))) unavailable|=bit;
            }
        }
        s.packedShown[i].store(word?int64_t(*word):-1,std::memory_order_relaxed);
    }
    s.matched.store(matched,std::memory_order_relaxed);
    s.unavailable.store(unavailable,std::memory_order_relaxed);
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
    const bool outline=s.shortcut.shown() && s.outlineReady;
    const bool wet=s.wetReady && (s.active.wetness.mask()&s.available);
    if (!outline) {
        clear(s);
        if (!s.switchable.load(std::memory_order_relaxed)) release_asset(s,s.asset==Asset::Failed?Asset::Failed:Asset::None);
    }
    if (!wet) clear_wet(s);
    if (!outline && !wet) return;
    std::array<const void *,slotCount> wanted;
    std::array<Object,slotCount> helpers;
    // Loading a squad or a map, or no world: nothing stays attached.
    if (!members(s,wanted,helpers)) {
        clear(s);
        clear_wet(s);
        return;
    }
    if (outline) {
        if (effect(s,now)) {
            for (size_t i=0;i<slotCount;++i)
                if (s.roster.slots[i].controller!=wanted[i]) s.handles[i].store(-1,std::memory_order_relaxed);
            Ops ops{s,&helpers};
            s.roster.sync(wanted,ops);
        } else clear(s);
    }
    if (wet) update_wet(s,helpers);
}

// Runs after the game's TailLateTick and the free camera.
void tick(void *,float) {
    auto &s=fx();
    if (!on_main(s)) return;
    const bool wanted=s.wanted.load(std::memory_order_relaxed);
    const auto revision=s.revision.load(std::memory_order_acquire);
    // Off and nothing held: a few comparisons per frame.
    if (!wanted && revision==s.applied && s.roster.empty() && s.wet.empty() && s.asset!=Asset::Loading &&
        (s.asset!=Asset::Ready || s.switchable.load(std::memory_order_relaxed))) return;
    try {
        if (revision!=s.applied) {
            // Keep weather ownership across reloads. The next scan releases
            // only channels that were turned off or members that left.
            clear(s);
            if (s.asset!=Asset::Ready) release_asset(s,Asset::None);
            {
                std::lock_guard lock(s.guard);
                s.active=s.published;
            }
            s.applied=revision;
            s.failure.store(nullptr,std::memory_order_relaxed);
            s.nextScan=0;
        }
        const auto now=GetTickCount64();
        if (now<s.nextScan) return;
        s.nextScan=now+scanInterval;
        scan(s,now);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
}

// Every class, method, field and enum value the module uses. Anything the
// squad scan lacks leaves the module unavailable; anything one effect lacks
// leaves that effect unavailable.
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
    s.outlineMissing.clear();
    s.wetMissing.clear();
    s.wetNote.clear();
    std::string *list=&s.missing;
    auto add=[&](const std::string &item) {*list+=(list->empty()?"":",")+item;};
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
    const auto perDrawType=type("Beyond.Rendering","EntityRenderHelperCustomPerDrawType");
    const auto rendererMask=type("Beyond.Rendering","EntityVFXRendererMask");
    auto &m=s.m;
    // The squad scan.
    need(m.tick,manager,"CameraManager","TailLateTick",Void,{{Float}});
    need(m.player,game,"GameInstance","get_player",Class,{},true);
    need(m.loading,squad,"SquadManager","get_isSquadLoading",Boolean,{});
    need(m.count,squad,"SquadManager","get_slotCount",Int32,{});
    need(m.member,squad,"SquadManager","GetMemberBySlot",Class,{integer});
    need(m.model,entity,"Entity","get_modelCom",Class,{});
    need(m.helper,model,"BaseModelComponent","get_entityRenderHelper",Class,{});
    offset(s.squad,player,"GamePlayer","squadManager");
    offset(s.controller,helper,"EntityRenderHelper","m_rendererAndMaterialController");
    offset(s.cachedPtr,object,"Object","m_CachedPtr");
    // Enum members are static literal fields of the enum type, read into a
    // zeroed 64-bit buffer.
    auto member=[&](Object klass,const char *label,const char *name,int64_t &out) {
        Object iter{};
        while (auto f=klass?s.fields.class_get_fields(klass,&iter):nullptr)
            if (const auto n=s.fields.field_get_name(f);n && !std::strcmp(n,name)) {
                s.fields.field_static_get_value(f,&out);
                return true;
            }
        add(std::string(label)+'.'+name);
        return false;
    };
    // The outline.
    list=&s.outlineMissing;
    s.effectClass=type("Beyond.Rendering","EntityVFXAddictiveMaterialAsset");
    s.materialClass=type("UnityEngine","Material");
    if (!s.effectClass) add("EntityVFXAddictiveMaterialAsset");
    if (!s.materialClass) add("Material");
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
    offset(s.data,s.effectClass,"EntityVFXAddictiveMaterialAsset","data");
    offset(s.material,effectData,"EntityVFXAddictiveMaterialData","material");
    offset(s.mask,effectData,"EntityVFXAddictiveMaterialData","rendererMask");
    // RootCategory is an enum of bytes.
    if (int64_t main{};member(category,"RootCategory","Main",main)) s.mainCategory=uint8_t(main);
    s.effectType=s.effectClass?s.type_get_object(s.class_get_type(s.effectClass)):nullptr;
    if (s.effectClass && !s.effectType) add("EntityVFXAddictiveMaterialAsset type object");
    else if (s.effectType && !s.typeHandle) s.typeHandle=s.gchandle_new(s.effectType,false);
    // Wetness: the helper's own setter, the effect types and every renderer.
    list=&s.wetMissing;
    need(m.setPerDraw,helper,"EntityRenderHelper","SetFloatToCustomPerDraw",Void,{integer,{Float},integer});
    if (int64_t all{};member(rendererMask,"EntityVFXRendererMask","All",all)) s.allRenderers=int32_t(all);
    m.writePerDraw=controller?find(api,controller,"SetFloatToCustomPerDraw",Void,{integer,{Float},integer}):nullptr;
    // Without a readable pre-write value there is no safe hand-back.
    size_t perDraw=SIZE_MAX;
    const auto perDrawField=controller?s.fields.class_get_field_from_name(controller,"m_customPerDrawDataController"):nullptr;
    if (perDrawField) perDraw=s.fields.field_get_offset(perDrawField);
    const auto perDrawClass=perDrawField?s.class_from_type(s.fields.field_get_type(perDrawField)):nullptr;
    constexpr const char *packedName="m_characterEnvironmentEffectPackedValue";
    const auto packedField=perDrawClass?s.fields.class_get_field_from_name(perDrawClass,packedName):nullptr;
    if (packedField && api.type_get_type(s.fields.field_get_type(packedField))==Float)
        offset(s.packed,perDrawClass,"CustomPerDrawDataController",packedName);
    else {s.packed=SIZE_MAX;add(packedName);}
    if (perDraw==SIZE_MAX) add("EntityRenderHelperMaterialController.m_customPerDrawDataController");
    s.perDraw=s.packed==SIZE_MAX?SIZE_MAX:perDraw;
    // Optional channels fail independently. In particular the global
    // wetness field may be missing on a game with the original three.
    const auto utils=type("Beyond.Rendering","CustomPerDrawDataChannelUtils");
    int64_t bias{};
    member(utils,"CustomPerDrawDataChannelUtils","CHARACTER_PARAMS_CHANNEL_BIT_BIAS",bias);
    list=&s.wetNote;
    s.available=0;
    for (unsigned k=0;k<KindCount;++k) {
        int64_t value{},bit{};
        if (!member(perDrawType,"EntityRenderHelperCustomPerDrawType",kindNames[k],value) ||
            !member(utils,"CustomPerDrawDataChannelUtils",channelNames[k],bit)) continue;
        if (!known_channel(Kind(k),value,bit,bias)) {add(std::string(wetLabels[k])+" layout");continue;}
        s.kinds[k]=int32_t(value);
        s.available|=channel(Kind(k));
    }
    return s.missing.empty();
}

bool link(Fx &s,HMODULE game) {
    auto &m=s.m;
    std::string *list=&s.missing;
    auto bind=[&](Object method,auto &fn,const char *name) {
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(entry(method,game));
        if (!fn) *list+=std::string(list->empty()?"":",")+name+" entry";
    };
    bind(m.player,s.player,"get_player");
    bind(m.loading,s.loading,"get_isSquadLoading");
    bind(m.count,s.count,"get_slotCount");
    bind(m.member,s.member,"GetMemberBySlot");
    bind(m.model,s.model,"get_modelCom");
    bind(m.helper,s.helper,"get_entityRenderHelper");
    if (!s.missing.empty()) return false;
    // A missing entry leaves only the outline unavailable. Wetness calls
    // the override of each member's class through its own entry.
    list=&s.outlineMissing;
    if (!s.outlineMissing.empty()) return true;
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
    return true;
}

// Without the detour the scan still restores the override four times a second.
bool hold_writes(Fx &s) {
    if (s.writePerDraw.load(std::memory_order_relaxed)) return true;
    const auto target=entry(s.m.writePerDraw,s.game);
    void *next{};
    if (!target || MH_CreateHook(target,reinterpret_cast<void *>(&write_per_draw),&next)!=MH_OK) return false;
    s.writePerDraw.store(reinterpret_cast<SetPerDraw>(next),std::memory_order_release);
    if (MH_EnableHook(target)==MH_OK) return true;
    MH_RemoveHook(target);
    s.writePerDraw.store(nullptr,std::memory_order_release);
    return false;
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
        !resolve(s.class_from_type,"il2cpp_class_from_type") ||
        !resolve(s.object_get_virtual_method,"il2cpp_object_get_virtual_method")) {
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
    s.game=game;
    s.outlineReady=s.outlineMissing.empty();
    s.wetReady=s.wetMissing.empty();
    const auto main=game_thread();
    if (!main) return State::Pending;
    s.mainThread.store(main);
    s.holding=s.wetReady && hold_writes(s);
    if (!world::attach(entry(s.m.tick,game),world::Squad,&tick)) {
        s.missing="TailLateTick hook";
        return State::Unavailable;
    }
    return State::Ready;
}
}

// Render thread. Connects to the game the first time an effect is wanted.
static void request(Fx &s,std::ostream &log) {
    const bool outline=s.shortcut.shown(),wet=s.requested!=0;
    if (s.outlineWanted.exchange(outline)!=outline) log<<"Squad outline "<<(outline?"requested":"released")<<'\n';
    if (s.wetWanted.exchange(wet)!=wet) log<<"Squad wetness "<<(wet?"requested":"released")<<'\n';
    const bool wanted=outline || wet;
    s.wanted.store(wanted);
    const auto state=s.state.load();
    if (wanted && (state==State::Idle || state==State::Unavailable)) {
        s.attempts=0;
        s.nextAttempt=0;
        s.state.store(State::Pending);
    } else if (!wanted && state==State::Pending) s.state.store(State::Idle);
}

void configure(const std::filesystem::path &base,const Scripts &scripts,std::ostream &log) {
    auto &s=fx();
    s.base=base;
    const auto &options=scripts.options();
    const Wetness strengths{{options.squadRain,options.squadWet,options.squadWetGlobal,options.squadSnow}};
    s.requested=strengths.mask();
    s.shortcut.configure(scripts,log);
    s.switchable.store(s.shortcut.enabled(),std::memory_order_relaxed);
    {
        std::lock_guard lock(s.guard);
        static_assert(slotCount==std::tuple_size_v<decltype(options.outlineSlots)>);
        for (size_t i=0;i<slotCount;++i)
            s.published.styles[i]={options.outline_color(i),options.outline_width(i)};
        s.published.wetness=strengths;
    }
    s.revision.fetch_add(1,std::memory_order_release);
    request(s,log);
}

void sample(const Frame &input,std::ostream &log) {
    auto &s=fx();
    if (!s.shortcut.sample(input)) return;
    const bool shown=s.shortcut.shown();
    const bool saved=save_option(s.base,"outline",shown?"on":"off");
    log<<(shown?"Outline on":"Outline off")<<(saved?"":", not saved: efmr-options.ini cannot be updated")<<'\n';
    request(s,log);
    // The game is long past its launch: connect at once.
    if (s.state.load()==State::Pending && !s.nextAttempt) s.nextAttempt=GetTickCount64();
}
bool shortcut_enabled() noexcept {return fx().shortcut.enabled();}
bool outline_shown() noexcept {return fx().shortcut.shown();}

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
    const auto state=s.state.load();
    // Written by the connecting thread before it publishes the state.
    const bool written=state==State::Ready || state==State::Unavailable;
    Fx::Snapshot now{state,s.assetState.load(),s.failure.load(),{},s.loads.load(),s.attaches.load(),
        s.removals.load(),s.refusals.load(),s.failures.load()};
    for (size_t i=0;i<slotCount;++i) now.handles[i]=s.handles[i].load();
    // Each line once its effect was requested.
    s.outlineReported|=s.outlineWanted.load();
    if (s.outlineReported && !(now==s.reported)) {
        s.reported=now;
        log<<"Squad outline "<<labels[unsigned(now.state)]<<(s.outlineWanted.load()?"":" (switched off)")
           <<" asset="<<assetLabels[now.asset];
        if (now.failure) log<<" ("<<now.failure<<')';
        log<<" slots=";
        for (size_t i=0;i<slotCount;++i) {
            if (i) log<<',';
            if (now.handles[i]<0) log<<'-';
            else log<<now.handles[i];
        }
        log<<" loads="<<now.loads<<" attaches="<<now.attaches<<" removals="<<now.removals
           <<" refusals="<<now.refusals<<" failures="<<now.failures;
        if (now.state==State::Unavailable && !s.missing.empty()) log<<" missing="<<s.missing;
        else if (written && !s.outlineMissing.empty()) log<<" missing="<<s.outlineMissing;
        log<<std::endl;
    }
    Fx::WetSnapshot wet{state,{},s.pushes.load(),s.rewrites.load(),s.returns.load(),s.failures.load()};
    for (size_t i=0;i<slotCount;++i) wet.packed[i]=s.packedShown[i].load();
    wet.requested=s.requested;
    wet.matched=s.matched.load();
    wet.unavailable=s.unavailable.load();
    for (unsigned k=0;k<KindCount;++k) {
        const auto &c=s.counters[k];
        wet.channels[k]={c.drift.load(),c.restored.load(),c.kept.load(),c.missed.load(),c.held.load()};
    }
    s.wetReportedOnce|=s.wetWanted.load();
    if (s.wetReportedOnce && !(wet==s.wetReported)) {
        s.wetReported=wet;
        log<<"Squad wetness "<<labels[unsigned(wet.state)]<<(s.wetWanted.load()?"":" (switched off)")<<" packed=";
        for (size_t i=0;i<slotCount;++i) {
            if (i) log<<',';
            if (wet.packed[i]<0) log<<'-';
            else log<<std::hex<<wet.packed[i]<<std::dec;
        }
        log<<" pushes="<<wet.pushes<<" rewrites="<<wet.rewrites<<" returns="<<wet.returns<<" failures="<<wet.failures;
        for (unsigned k=0;k<KindCount;++k) {
            const auto &c=wet.channels[k];
            const auto bit=channel(Kind(k));
            log<<' '<<wetLabels[k]<<'=';
            if (!(wet.requested&bit)) log<<"off";
            else if (!written) log<<"pending";
            else if (state!=State::Ready || !s.wetReady || !(s.available&bit)) log<<"unavailable";
            else log<<"slots:"<<((wet.matched>>(k*slotCount))&15)<<" unavailable:"<<((wet.unavailable>>(k*slotCount))&15);
            log<<" held:"<<c.held<<" drift:"<<c.drift<<" restored:"<<c.restored<<" kept:"<<c.kept<<" missed:"<<c.missed;
        }
        if (wet.state==State::Unavailable && !s.missing.empty()) log<<" missing="<<s.missing;
        else if (written && !s.wetMissing.empty()) log<<" missing="<<s.wetMissing;
        if (state==State::Ready && s.wetReady && !s.holding) log<<" (game writes not held)";
        if (written && !s.wetNote.empty()) log<<" (unavailable channels: "<<s.wetNote<<')';
        log<<std::endl;
    }
}
}
