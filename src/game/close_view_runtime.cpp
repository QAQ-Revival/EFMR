#include "close_view_runtime.h"
#include <array>
#include <atomic>
#include <cstring>
#include <ostream>
#include <type_traits>

namespace ef::camera::close_view {
namespace {
using il2cpp::Object;
using il2cpp::Weak;

template<class T> struct Method {
    using Call=T;
    Object info{};
    Call fn{};
    bool bind(HMODULE game,Object method) {
        info=method;
        fn=method?reinterpret_cast<Call>(il2cpp::entry(method,game)):nullptr;
        return fn!=nullptr;
    }
    auto operator()(auto... args) const {return fn(args...,info);}
};
using GetObject=Object (*)(Object,const void *);
using GetInt=int32_t (*)(Object,const void *);
using GetBool=bool (*)(Object,const void *);

struct Part {
    Weak renderer{};
    Lease bounds;
    bool changedOcclusion{};
    bool seen{};
};
struct Counters {
    unsigned close{},parts{},bounds{},occlusion{},disabled{},shadows{};
    bool operator==(const Counters &) const=default;
};
struct State {
    const uid::UnityApi *api{};
    Object (*class_get_type)(Object){};
    Object (*type_get_object)(Object){};
    Object (*object_get_class)(Object){};
    Object skinned{},mesh{},renderer{},children{},valueAt{},length{};
    size_t squad=SIZE_MAX,cachedPtr=SIZE_MAX;
    Method<GetBool> loading,allow,enabled,hidden;
    Method<GetInt> count,shadows;
    Method<Object (*)(Object,int32_t,const void *)> member;
    Method<Vec3 (*)(Object,const void *)> position;
    Method<GetObject> model,helper;
    Method<void (*)(Object,Bounds *,const void *)> getBox,setBox;
    Method<void (*)(Object,float *,const void *)> inverse;
    Method<void (*)(Object,bool,const void *)> setAllow;

    std::array<Weak,4> helpers{};
    uint64_t nextScan{};
    std::vector<Part> parts;
    std::atomic<unsigned> close{},tracked{},padded{},occlusion{},disabled{},shadowOnly{};
    std::atomic<uint64_t> writes{},restored{},errors{};
    Counters reported{};
    uint64_t reportedErrors{};

    Object field(Object o,size_t offset) const {
        Object result{};
        if (o) std::memcpy(&result,static_cast<char *>(o)+offset,sizeof(result));
        return result;
    }
    Object target(Weak h) const {return h?api->gchandle_get_target(h):nullptr;}
    void release(Weak &h) const {
        if (h) api->gchandle_free(h);
        h=0;
    }
    void restore(Part &p,Object rendererObject) {
        if (field(rendererObject,cachedPtr)) {
            if (p.bounds.active) {
                Bounds current{},targetBox{};
                getBox(rendererObject,&current);
                if (p.bounds.restore(current,targetBox)) {
                    setBox(rendererObject,&targetBox);
                    ++restored;
                }
            }
            if (p.changedOcclusion && !allow(rendererObject)) setAllow(rendererObject,true);
        }
        p.changedOcclusion=false;
    }

    // Use the managed array API only when the nearby membership changes
    // or on a periodic refresh. Do not assume a List or array layout.
    void collect(Object owner) {
        bool inactive=false;
        Object args[]{type_get_object(class_get_type(renderer)),&inactive},error{};
        if (!args[0]) return;
        const auto array=api->runtime_invoke(children,owner,args,&error);
        if (error || !array) {++errors;return;}
        const auto size=api->runtime_invoke(length,array,nullptr,&error);
        if (error || !size) {++errors;return;}
        const auto unboxed=static_cast<const int32_t *>(api->object_unbox(size));
        if (!unboxed) {++errors;return;}
        const auto n=*unboxed;
        if (n<0 || n>512) {++errors;return;}
        for (int32_t i=0;i<n;++i) {
            Object arg=&i;
            const auto r=api->runtime_invoke(valueAt,array,&arg,&error);
            if (error) {++errors;break;}
            if (!field(r,cachedPtr)) continue;
            const auto klass=object_get_class(r);
            if (klass!=skinned && klass!=mesh) continue;
            auto it=std::find_if(parts.begin(),parts.end(),[&](auto &p){return target(p.renderer)==r;});
            if (it==parts.end()) {
                const auto handle=api->gchandle_new_weakref(r,false);
                if (!handle) continue;
                parts.push_back({handle});
                it=parts.end()-1;
            }
            it->seen=true;
        }
    }

    void visit(Object player,Vec3 camera) {
        std::array<Object,4> current{};
        unsigned nearbyCount=0;
        const auto party=field(player,squad);
        if (party && !loading(party)) {
            const auto n=std::min(count(party),4);
            for (int i=0;i<n;++i) {
                const auto actor=member(party,i);
                if (!actor || !nearby(camera,position(actor),helpers[i]!=0)) continue;
                const auto body=model(actor);
                const auto root=body?helper(body):nullptr;
                if (field(root,cachedPtr)) {current[i]=root;++nearbyCount;}
            }
        }
        const auto now=GetTickCount64();
        bool scan=nearbyCount && now>=nextScan;
        for (size_t i=0;i<helpers.size();++i) {
            if (target(helpers[i])==current[i] && bool(helpers[i])==bool(current[i])) continue;
            release(helpers[i]);
            if (current[i]) helpers[i]=api->gchandle_new_weakref(current[i],false);
            scan=true;
        }
        if (scan) {
            nextScan=now+750;
            for (auto &p:parts) p.seen=false;
            for (auto root:current) if (root) collect(root);
        }
        if (parts.empty() && !scan && !nearbyCount) return;
        unsigned guarded=0,changed=0,off=0,shadow=0;
        std::erase_if(parts,[&](Part &p) {
            const auto r=target(p.renderer);
            if (!nearbyCount || !p.seen || !field(r,cachedPtr)) {
                restore(p,r);
                release(p.renderer);
                return true;
            }
            // Never force a hidden costume, a shadow proxy or an inactive
            // renderer visible. Only change culling of enabled meshes.
            if (!enabled(r) || hidden(r)) {restore(p,r);++off;return false;}
            if (shadows(r)==3) {restore(p,r);++shadow;return false;}
            Bounds currentBox{},wanted{};
            getBox(r,&currentBox);
            if (!p.bounds.active || !currentBox.same_size(p.bounds.written)) {
                float matrix[16]{};
                inverse(r,matrix);
                if (p.bounds.update(currentBox,matrix,wanted)) {
                    setBox(r,&wanted);
                    ++writes;
                }
            }
            if (p.bounds.active) ++guarded;
            if (p.bounds.active && !p.changedOcclusion && allow(r)) {
                setAllow(r,false);
                p.changedOcclusion=true;
            }
            if (p.changedOcclusion) ++changed;
            return false;
        });
        close=nearbyCount;
        tracked=unsigned(parts.size());
        padded=guarded;
        occlusion=changed;
        disabled=off;
        shadowOnly=shadow;
    }
};
State &state() {static auto *s=new State;return *s;}
}

bool connect(const uid::UnityApi &api,const il2cpp::Fields &fields,HMODULE game,void *domain) {
    using namespace il2cpp;
    auto &s=state();
    auto resolve=[&](auto &fn,const char *name) {
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(game,name));
        return fn!=nullptr;
    };
    if (!resolve(s.class_get_type,"il2cpp_class_get_type") ||
        !resolve(s.type_get_object,"il2cpp_type_get_object") ||
        !resolve(s.object_get_class,"il2cpp_object_get_class")) return false;
    size_t n{};
    auto assemblies=api.domain_get_assemblies(domain,&n);
    auto type=[&](const char *ns,const char *name)->Object {
        for (size_t i=0;assemblies && i<n;++i)
            if (auto image=api.assembly_get_image(assemblies[i]))
                if (auto klass=api.class_from_name(image,ns,name)) return klass;
        return nullptr;
    };
    auto offset=[&](Object klass,const char *name) {
        const auto field=klass?fields.class_get_field_from_name(klass,name):nullptr;
        return field?fields.field_get_offset(field):SIZE_MAX;
    };
    s.squad=offset(type("Beyond.Gameplay","GamePlayer"),"squadManager");
    s.cachedPtr=offset(type("UnityEngine","Object"),"m_CachedPtr");
    const auto squad=type("Beyond.Gameplay.Core","SquadManager");
    const auto entity=type("Beyond.Gameplay.Core","Entity");
    const auto model=type("Beyond.Gameplay.View","BaseModelComponent");
    const auto array=type("System","Array");
    const auto r=type("UnityEngine","Renderer");
    s.renderer=r;
    s.skinned=type("UnityEngine","SkinnedMeshRenderer");
    s.mesh=type("UnityEngine","MeshRenderer");
    constexpr int objectType=28,arrayType=29;
    s.length=find(api,array,"get_Length",Int32,{});
    s.valueAt=find(api,array,"GetValue",objectType,{{Int32}});
    s.children=find(api,type("UnityEngine","Component"),"GetComponentsInChildren",arrayType,{{Class},{Boolean}});
    if (s.squad==SIZE_MAX || s.cachedPtr==SIZE_MAX || !s.skinned || !r || !s.length || !s.valueAt || !s.children ||
        !s.loading.bind(game,find(api,squad,"get_isSquadLoading",Boolean,{})) ||
        !s.count.bind(game,find(api,squad,"get_slotCount",Int32,{})) ||
        !s.member.bind(game,find(api,squad,"GetMemberBySlot",Class,{integer})) ||
        !s.model.bind(game,find(api,entity,"get_modelCom",Class,{})) ||
        !s.position.bind(game,find(api,entity,"get_position",ValueType,{})) ||
        !s.helper.bind(game,find(api,model,"get_entityRenderHelper",Class,{})) ||
        !s.enabled.bind(game,find(api,r,"get_enabled",Boolean,{})) ||
        !s.hidden.bind(game,find(api,r,"get_forceRenderingOff",Boolean,{})) ||
        !s.shadows.bind(game,find(api,r,"get_shadowCastingMode",ValueType,{})) ||
        !s.allow.bind(game,find(api,r,"get_allowOcclusionWhenDynamic",Boolean,{})) ||
        !s.setAllow.bind(game,find(api,r,"set_allowOcclusionWhenDynamic",Void,{{Boolean}})) ||
        !s.getBox.bind(game,find(api,r,"get_localBounds_Injected",Void,{{ValueType}})) ||
        !s.setBox.bind(game,find(api,r,"set_localBounds_Injected",Void,{{ValueType}})) ||
        !s.inverse.bind(game,find(api,r,"get_worldToLocalMatrix_Injected",Void,{{ValueType}}))) return false;
    s.api=&api;
    return true;
}

void update(void *player,Vec3 camera) {
    auto &s=state();
    if (!s.api) return;
    try {s.visit(player,camera);} catch (...) {++s.errors;}
}

void report(std::ostream &log) {
    auto &s=state();
    const Counters now{s.close.load(),s.tracked.load(),s.padded.load(),s.occlusion.load(),s.disabled.load(),s.shadowOnly.load()};
    const auto errors=s.errors.load();
    if (s.reported==now && s.reportedErrors==errors) return;
    s.reported=now;
    s.reportedErrors=errors;
    log<<"Close view members="<<now.close<<" parts="<<now.parts<<" expanded="<<now.bounds
       <<" dynamicOcclusionOff="<<now.occlusion<<" disabled="<<now.disabled<<" shadowOnly="<<now.shadows
       <<" writes="<<s.writes.load()<<" restored="<<s.restored.load()<<" errors="<<errors<<'\n';
}
}
