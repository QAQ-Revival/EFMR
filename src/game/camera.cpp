#include "camera.h"
#include "camera_settings.h"
#include "il2cpp.h"
#include "script/scripts.h"
#include <MinHook.h>
#include <windows.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <type_traits>

namespace ef::camera {
namespace {
using il2cpp::Object;
using il2cpp::Weak;
using il2cpp::Param;
enum class State { Idle, Pending, Connecting, Unavailable, Ready };
constexpr const char *labels[]={"off","waiting for Unity","starting","unavailable","active"};
// PlayerActionBlockSource of this module. The game uses 0 to 7.
constexpr int32_t blockSource=0x5143;
// Beyond.Input.GamepadKeyCode.
enum Pad : int32_t {LeftStickBtn=3,RightStickBtn=6,ArrowUp=7,ArrowDown=8,LB=15,RB=17};

// Generated entries. Vector2 comes back in RAX; Vector3 and Quaternion by
// value pass through hidden pointers, as for the same C++ structs.
using GetObject=Object (*)(Object,const void *);
using GetStatic=Object (*)(const void *);
using GetPose=void (*)(Object,Vec3 *,Quat *,const void *);
using SetPose=void (*)(Object,Vec3,Quat,const void *);
using GetVec=Vec3 (*)(Object,const void *);
using SetVec=void (*)(Object,Vec3,const void *);
using GetQuat=Quat (*)(Object,const void *);
using SetQuat=void (*)(Object,Quat,const void *);
using GetFloat=float (*)(Object,const void *);
using SetFloat=void (*)(Object,float,const void *);
using GetBool=bool (*)(Object,const void *);
using SetBlock=void (*)(Object,bool,int32_t,const void *);
using PadKey=bool (*)(Object,int32_t,const void *);
using Stick=Vec2 (*)(Object,bool,bool,const void *);
using Trigger=float (*)(Object,bool,const void *);
using Scroll=Vec2 (*)(const void *);
using Tick=void (*)(Object,float,const void *);
using Push=void (*)(Object,void *,const void *);
using Turn=void (*)(Object,float,float,const void *);
using Zoom=void (*)(Object,float,bool,const void *);
using Evaluate=void (*)(Object,Object,const void *);
using Clear=void (*)(Object,const void *);

struct Cam {
    uid::UnityApi api;
    il2cpp::Fields fields;
    Object (*class_from_type)(Object){};
    std::atomic<State> state{State::Idle};
    std::atomic<bool> wanted{};
    std::atomic<DWORD> mainThread{};
    // Method infos, passed back to the methods they describe.
    struct {
        Object transform{},getPose{},setPose{},getPos{},setPos{},getRot{},setRot{};
        Object getFov{},setFov{},mainCamera{},tick{},push{},turn{},zoom{};
        Object controller{},block{},blocked{},padKey{},stick{},trigger{},scroll{},axis{},player{},snapshot{};
        Object evaluate{},clear{};
    } m;
    GetObject transform{},mainCamera{};
    GetPose getPose{};
    SetPose setPose{};
    GetVec getPos{};
    SetVec setPos{};
    GetQuat getRot{};
    SetQuat setRot{};
    GetFloat getFov{};
    SetFloat setFov{};
    GetStatic controller{},player{};
    SetBlock block{};
    GetBool blocked{},snapshot{};
    PadKey padKey{};
    Stick stick{};
    Trigger trigger{};
    Scroll scroll{};
    // UnityEngine.Input.GetAxisRaw and its two axis names, kept alive by
    // strong handles.
    GetFloat axis{};
    Weak (*gchandle_new)(Object,bool){};
    Weak mouseX{},mouseY{};
    Clear clear{};
    // Originals, each stored before its hook is enabled.
    Tick tick{};
    Push push{};
    Turn turn{};
    Zoom zoom{};
    Evaluate evaluate{};
    size_t cachedPtr=SIZE_MAX,outputCamera=SIZE_MAX,snapshotSystem=SIZE_MAX;
    Object inputInstance{};
    // Written by the connecting thread before it publishes the state.
    std::string missing,note;
    std::atomic<unsigned> hooks{};
    // Published by the render thread under guard.
    std::mutex guard;
    Settings chosen,published;
    std::atomic<unsigned> revision{};
    // Main thread only.
    unsigned applied{};
    Settings active;
    Mode mode;
    Free free;
    Overlay overlay;
    Weak camera{},blockedBy{};
    Object cameraSeen{},blockedSeen{};
    // The camera dither evaluator whose fades were cleared this session.
    Object cleared{};
    int64_t lastTick{},frequency{};
    bool busy{},swallow{},resetHeld{};
    // Counters for the report.
    std::atomic<bool> on{},held{},blockActive{};
    std::atomic<uint64_t> overlays{},failures{},mouse{},wheel{},zooms{},reblocks{},clears{};
    // Render thread only.
    struct Snapshot {
        State state=State::Idle;
        unsigned hooks{};
        bool on{},held{},blocked{};
        uint64_t failures{},mouse{},wheel{},zooms{},reblocks{},clears{};
        bool operator==(const Snapshot &) const=default;
    } reported;
    unsigned attempts{};
    uint64_t nextAttempt{};
};
// The loader pins the runtime for the process lifetime: never destroyed.
Cam &cam() {static auto *s=new Cam;return *s;}

bool on_main(const Cam &s) {return s.mainThread.load(std::memory_order_relaxed)==GetCurrentThreadId();}

bool alive(const Cam &s,Object o) {
    if (!o) return false;
    Object native{};
    std::memcpy(&native,static_cast<char *>(o)+s.cachedPtr,sizeof(native));
    return native!=nullptr;
}

void read(const Cam &s,Object camera,Object transform,Pose &p) {
    if (s.getPose) s.getPose(transform,&p.position,&p.rotation,s.m.getPose);
    else {
        p.position=s.getPos(transform,s.m.getPos);
        p.rotation=s.getRot(transform,s.m.getRot);
    }
    p.fov=s.getFov(camera,s.m.getFov);
}

void write(const Cam &s,Object camera,Object transform,const Pose &target,const Pose &current) {
    if (!same_position(target.position,current.position) || !same_rotation(target.rotation,current.rotation)) {
        if (s.setPose) s.setPose(transform,target.position,target.rotation,s.m.setPose);
        else {
            s.setPos(transform,target.position,s.m.setPos);
            s.setRot(transform,target.rotation,s.m.setRot);
        }
    }
    if (!same_fov(target.fov,current.fov)) s.setFov(camera,target.fov,s.m.setFov);
}

void overlay(Cam &s,Object camera) {
    const auto transform=s.transform(camera,s.m.transform);
    if (!transform) return;
    Pose current;
    read(s,camera,transform,current);
    const auto want=s.free.pose();
    if (!s.overlay.update(current,want)) return;
    write(s,camera,transform,want,current);
    s.overlays.fetch_add(1,std::memory_order_relaxed);
}

void hand_back(Cam &s,Object camera) {
    const auto transform=camera?s.transform(camera,s.m.transform):nullptr;
    if (!transform) {s.overlay.valid=false;return;}
    Pose current,target;
    read(s,camera,transform,current);
    if (s.overlay.restore(current,target)) write(s,camera,transform,target,current);
}

// The main camera of the manager. A new camera starts from its own pose.
Object main_camera(Cam &s,Object manager) {
    const auto camera=s.mainCamera(manager,s.m.mainCamera);
    if (camera!=s.cameraSeen || (s.camera && !s.api.gchandle_get_target(s.camera))) {
        if (s.camera) s.api.gchandle_free(s.camera);
        s.camera=camera?s.api.gchandle_new_weakref(camera,false):0;
        s.cameraSeen=camera;
        s.overlay.valid=false;
    }
    return alive(s,camera)?camera:nullptr;
}

// The character ignores its controls while this module's source is in
// the controller's block set. A new controller gets the source again.
void block(Cam &s) {
    const auto controller=s.controller(s.m.controller);
    if (!controller) return;
    if (controller!=s.blockedSeen || !s.api.gchandle_get_target(s.blockedBy)) {
        if (s.blockedBy) s.api.gchandle_free(s.blockedBy);
        s.blockedBy=s.api.gchandle_new_weakref(controller,false);
        s.blockedSeen=controller;
        s.block(controller,true,blockSource,s.m.block);
    } else if (s.blocked && !s.blocked(controller,s.m.blocked)) {
        s.block(controller,true,blockSource,s.m.block);
        s.reblocks.fetch_add(1,std::memory_order_relaxed);
    }
    s.blockActive.store(!s.blocked || s.blocked(controller,s.m.blocked),std::memory_order_relaxed);
}
void release(Cam &s) {
    if (!s.blockedBy) return;
    const auto controller=s.api.gchandle_get_target(s.blockedBy);
    s.api.gchandle_free(s.blockedBy);
    s.blockedBy=0;
    s.blockedSeen=nullptr;
    s.blockActive.store(false,std::memory_order_relaxed);
    if (controller) s.block(controller,false,blockSource,s.m.block);
}

bool focused() {
    DWORD owner{};
    if (auto window=GetForegroundWindow()) GetWindowThreadProcessId(window,&owner);
    return owner==GetCurrentProcessId();
}
unsigned keys(const Cam &s) {
    unsigned pressed{};
    for (unsigned k=0;k<KeyCount;++k)
        if (const int key=s.active.keys[k];key && (GetAsyncKeyState(key)&0x8000)) pressed|=1u<<k;
    return pressed;
}

// The game's mouse axes report counts times this, +y up.
constexpr float axisScale=0.1f;

struct Device {
    bool l3{},r3{},lb{},rb{},up{},down{};
    Vec2 left{},right{},scroll{},mouse{};
    float lt{},rt{};
};
// Reads through Unity and the game's InputManager, so every pad the game
// supports works. A missing method leaves its input at rest.
Device device(Cam &s) {
    Device d;
    // The game holds the hidden cursor in place, so its position says nothing.
    // A visible cursor (menus) does not turn the camera.
    CURSORINFO cursor{sizeof(cursor)};
    if (s.axis && GetCursorInfo(&cursor) && !(cursor.flags&CURSOR_SHOWING))
        d.mouse={s.axis(s.api.gchandle_get_target(s.mouseX),s.m.axis)/axisScale,
                 -s.axis(s.api.gchandle_get_target(s.mouseY),s.m.axis)/axisScale};
    if (s.scroll) d.scroll=s.scroll(s.m.scroll);
    Object input{};
    if (s.inputInstance) s.fields.field_static_get_value(s.inputInstance,&input);
    if (!input) return d;
    if (s.padKey) {
        auto key=[&](int32_t k) {return s.padKey(input,k,s.m.padKey);};
        d.l3=key(LeftStickBtn);d.r3=key(RightStickBtn);d.lb=key(LB);d.rb=key(RB);d.up=key(ArrowUp);d.down=key(ArrowDown);
    }
    if (s.stick) {
        d.left=s.stick(input,true,true,s.m.stick);
        d.right=s.stick(input,false,true,s.m.stick);
        // With a pad in use the game reports the right stick as the wheel.
        if (d.scroll.x==d.right.x && d.scroll.y==d.right.y) d.scroll={};
    }
    if (s.trigger) {
        d.lt=s.trigger(input,true,s.m.trigger);
        d.rt=s.trigger(input,false,s.m.trigger);
    }
    return d;
}

bool in_snapshot(const Cam &s) {
    if (!s.player || !s.snapshot) return false;
    const auto player=s.player(s.m.player);
    if (!player) return false;
    Object system{};
    std::memcpy(&system,static_cast<char *>(player)+s.snapshotSystem,sizeof(system));
    return system && s.snapshot(system,s.m.snapshot);
}

float elapsed(Cam &s) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const float dt=s.lastTick?float(double(now.QuadPart-s.lastTick)/double(s.frequency)):0.f;
    s.lastTick=now.QuadPart;
    return dt;
}

void frame(Cam &s,Object manager) {
    const auto revision=s.revision.load(std::memory_order_acquire);
    if (revision!=s.applied) {
        std::lock_guard lock(s.guard);
        s.active=s.published;
        s.applied=revision;
    }
    const bool wanted=s.wanted.load(std::memory_order_relaxed);
    if (!wanted && !s.mode.on) {
        s.swallow=false;
        s.cleared=nullptr;
        release(s);
        return;
    }
    const auto camera=main_camera(s,manager);
    const float dt=elapsed(s);
    const bool focus=focused();
    const unsigned pressed=focus?keys(s):0;
    Device pad;
    bool snapshot{};
    // Optional reads must not keep the mode from switching off.
    try {
        if (focus) pad=device(s);
        snapshot=in_snapshot(s);
    } catch (...) {
        pad={};
        s.failures.fetch_add(1,std::memory_order_relaxed);
    }
    unsigned switches{};
    if (pressed&1u<<Toggle) switches|=ToggleKey;
    if (pressed&1u<<Hold) switches|=HoldKey;
    if (s.active.padToggle && pad.l3 && pad.r3) switches|=PadToggle;
    const unsigned events=!wanted?s.mode.stop():camera?s.mode.step(switches,snapshot):NoEvent;
    const bool driving=s.mode.driving() && camera;
    // Control goes back to the character first, whatever follows throws.
    if (!driving) release(s);
    s.swallow=driving;
    // The game's camera dither evaluates again from the next frame.
    if (!s.mode.on) s.cleared=nullptr;
    if (events&TurnedOff) hand_back(s,camera);
    if (events&TurnedOn) {
        const auto transform=s.transform(camera,s.m.transform);
        Pose current;
        if (transform) read(s,camera,transform,current);
        s.free.start(current);
        s.overlay.valid=false;
    }
    const bool reset=((pressed&1u<<Reset) || (pad.r3 && !pad.l3));
    const bool resetEdge=reset && !s.resetHeld;
    s.resetHeld=reset;
    if (driving) {
        block(s);
        if (resetEdge && s.overlay.valid) s.free.reset(s.overlay.base);
        auto axis=[&](Key plus,Key minus) {return float(bool(pressed&1u<<plus))-float(bool(pressed&1u<<minus));};
        Input in;
        in.move={axis(Right,Left)+pad.left.x,axis(Forward,Back)+pad.left.y};
        in.lift=axis(Up,Down)+pad.rt-pad.lt;
        in.roll=axis(RollLeft,RollRight)+float(pad.lb)-float(pad.rb);
        in.mouse=pad.mouse;
        in.stick=pad.right;
        in.wheel=pad.scroll.y;
        in.zoom=float(pad.up)-float(pad.down);
        in.fast=(pressed&1u<<Fast) || (pad.l3 && !pad.r3);
        s.free.step(in,dt,s.active.speeds);
        if (in.mouse.x || in.mouse.y) s.mouse.fetch_add(1,std::memory_order_relaxed);
        if (in.wheel) s.wheel.fetch_add(1,std::memory_order_relaxed);
    }
    if (s.mode.on && camera) overlay(s,camera);
    s.on.store(s.mode.on,std::memory_order_relaxed);
    s.held.store(s.mode.held,std::memory_order_relaxed);
}

// Hooks. TailLateTick and the brain hook run after the original, so the
// free pose lands on what the game wrote last in either order.
void tail_late_tick(Object self,float dt,const void *method) {
    auto &s=cam();
    s.tick(self,dt,method);
    if (!self || !on_main(s) || s.busy) return;
    s.busy=true;
    // A managed exception must not unwind into the game's caller.
    try {frame(s,self);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.busy=false;
}
void push_state(Object self,void *state,const void *method) {
    auto &s=cam();
    s.push(self,state,method);
    if (!self || !on_main(s) || s.busy || !s.mode.on || !s.camera) return;
    Object output{};
    std::memcpy(&output,static_cast<char *>(self)+s.outputCamera,sizeof(output));
    const auto camera=s.api.gchandle_get_target(s.camera);
    if (!camera || output!=camera || !alive(s,camera)) return;
    s.busy=true;
    try {overlay(s,camera);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.busy=false;
}
// Turns and zoom of the game camera. Dropped while the free camera drives,
// so the game camera stays where it is. The free camera reads the devices.
void on_input(Object self,float x,float y,const void *method) {
    auto &s=cam();
    if (!s.swallow || !on_main(s)) s.turn(self,x,y,method);
}
void on_zoom(Object self,float delta,bool tween,const void *method) {
    auto &s=cam();
    if (!s.swallow || !on_main(s)) {s.zoom(self,delta,tween,method);return;}
    s.zooms.fetch_add(1,std::memory_order_relaxed);
}
// The game fades characters, weapons and NPCs between the camera and its
// target and close to the camera. A free camera reaches distances the game
// camera never does, so while it is on (held included) the evaluation is
// skipped and the fades it left are cleared once. Off, it runs again.
void evaluate_dither(Object self,Object camera,const void *method) {
    auto &s=cam();
    if (!self || !on_main(s) || !s.mode.on) {s.evaluate(self,camera,method);return;}
    if (self==s.cleared) return;
    s.cleared=self;
    try {s.clear(self,s.m.clear);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.clears.fetch_add(1,std::memory_order_relaxed);
}

// InputManager.GetKey has a keyboard and a pad overload with the same
// shape; tell them apart by the parameter's enum class.
Object pad_key(const Cam &s,Object input,Object padCode) {
    if (!input || !padCode) return nullptr;
    Object iter{};
    while (auto method=s.api.class_get_methods(input,&iter))
        if (!std::strcmp(s.api.method_get_name(method),"GetKey") && s.api.method_get_param_count(method)==1 &&
            s.api.type_get_type(s.api.method_get_return_type(method))==il2cpp::Boolean &&
            s.class_from_type(s.api.method_get_param(method,0))==padCode) return method;
    return nullptr;
}

bool discover(Cam &s,Object domain) {
    using namespace il2cpp;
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
    const auto component=type("UnityEngine","Component");
    const auto transform=type("UnityEngine","Transform");
    const auto camera=type("UnityEngine","Camera");
    const auto object=type("UnityEngine","Object");
    const auto manager=type("Beyond.Gameplay.View","CameraManager");
    const auto brain=type("Cinemachine","CinemachineBrain");
    const auto game=type("Beyond.Gameplay","GameInstance");
    const auto controller=type("Beyond.Gameplay.Core","PlayerController");
    const auto input=type("Beyond.Input","InputManager");
    const auto padCode=type("Beyond.Input","GamepadKeyCode");
    const auto gamePlayer=type("Beyond.Gameplay","GamePlayer");
    const auto snapshot=type("Beyond.Gameplay","SnapshotSystem");
    const auto dither=type("Beyond.Gameplay.View","CameraMono");
    const auto legacy=type("UnityEngine","Input");
    s.missing.clear();
    s.note.clear();
    auto add=[](std::string &list,const std::string &item) {list+=(list.empty()?"":",")+item;};
    auto get=[&](Object klass,const char *name,int result,std::initializer_list<Param> params,bool isStatic=false) {
        return klass?il2cpp::find(api,klass,name,result,params,isStatic):nullptr;
    };
    auto need=[&](Object &slot,Object klass,const char *label,const char *name,int result,
                  std::initializer_list<Param> params,bool isStatic=false) {
        slot=get(klass,name,result,params,isStatic);
        if (!slot) add(s.missing,std::string(label)+'.'+name);
    };
    auto want=[&](Object &slot,Object klass,const char *label,const char *name,int result,
                  std::initializer_list<Param> params,bool isStatic=false) {
        slot=get(klass,name,result,params,isStatic);
        if (!slot) add(s.note,std::string("no ")+label+'.'+name);
    };
    auto &m=s.m;
    need(m.transform,component,"Component","get_transform",Class,{});
    need(m.getFov,camera,"Camera","get_fieldOfView",Float,{});
    need(m.setFov,camera,"Camera","set_fieldOfView",Void,{{Float}});
    need(m.mainCamera,manager,"CameraManager","get_mainCamera",Class,{});
    need(m.tick,manager,"CameraManager","TailLateTick",Void,{{Float}});
    need(m.turn,manager,"CameraManager","OnInput",Void,{{Float},{Float}});
    need(m.controller,game,"GameInstance","get_playerController",Class,{},true);
    need(m.block,controller,"PlayerController","SetBlockAllPlayerAction",Void,{{Boolean},integer});
    m.getPose=get(transform,"GetPositionAndRotation",Void,{{ValueType},{ValueType}});
    m.setPose=get(transform,"SetPositionAndRotation",Void,{{ValueType},{ValueType}});
    if (!m.getPose || !m.setPose) {
        m.getPose=m.setPose=nullptr;
        need(m.getPos,transform,"Transform","get_position",ValueType,{});
        need(m.setPos,transform,"Transform","set_position",Void,{{ValueType}});
        need(m.getRot,transform,"Transform","get_rotation",ValueType,{});
        need(m.setRot,transform,"Transform","set_rotation",Void,{{ValueType}});
        add(s.note,"separate position and rotation");
    }
    if (object)
        if (auto field=s.fields.class_get_field_from_name(object,"m_CachedPtr")) s.cachedPtr=s.fields.field_get_offset(field);
    if (s.cachedPtr==SIZE_MAX) add(s.missing,"Object.m_CachedPtr");
    // Optional: each one only disables its own path.
    want(m.zoom,manager,"CameraManager","Zoom",Void,{{Float},{Boolean}});
    want(m.blocked,controller,"PlayerController","get_blockPlayerInput",Boolean,{});
    want(m.stick,input,"InputManager","GetGamepadStickValue",ValueType,{{Boolean},{Boolean}});
    want(m.trigger,input,"InputManager","GetGamepadTriggerValue",Float,{{Boolean}});
    want(m.scroll,input,"InputManager","get_mouseScrollDelta",ValueType,{},true);
    if (s.gchandle_new) want(m.axis,legacy,"Input","GetAxisRaw",Float,{{String}},true);
    else add(s.note,"no il2cpp_gchandle_new");
    // discover runs again after a pending start.
    if (m.axis && !s.mouseX) {
        s.mouseX=s.gchandle_new(api.string_new("Mouse X"),false);
        s.mouseY=s.gchandle_new(api.string_new("Mouse Y"),false);
    }
    want(m.player,game,"GameInstance","get_player",Class,{},true);
    want(m.snapshot,snapshot,"SnapshotSystem","get_isInSnapshotMode",Boolean,{});
    want(m.evaluate,dither,"CameraMono","EvaluateAllTouchedEntities",Void,{{Class}});
    want(m.clear,dither,"CameraMono","_ClearDither",Void,{});
    if (!m.evaluate || !m.clear) m.evaluate=m.clear=nullptr;
    m.padKey=pad_key(s,input,padCode);
    if (!m.padKey) add(s.note,"no InputManager.GetKey(GamepadKeyCode)");
    // Singleton<InputManager>.s_instance, a static of the parent class.
    if (const auto parent=input?api.class_get_parent(input):nullptr)
        s.inputInstance=s.fields.class_get_field_from_name(parent,"s_instance");
    if (!s.inputInstance) add(s.note,"no InputManager instance");
    if (gamePlayer)
        if (auto field=s.fields.class_get_field_from_name(gamePlayer,"snapshotSystem")) s.snapshotSystem=s.fields.field_get_offset(field);
    if (s.snapshotSystem==SIZE_MAX) {
        m.snapshot=nullptr;
        add(s.note,"no GamePlayer.snapshotSystem");
    }
    // The brain hook is optional: TailLateTick alone still sees each frame.
    m.push=get(brain,"PushStateToUnityCamera",Void,{{ValueType}});
    if (brain)
        if (auto field=s.fields.class_get_field_from_name(brain,"m_OutputCamera")) s.outputCamera=s.fields.field_get_offset(field);
    if (!m.push || s.outputCamera==SIZE_MAX) {
        m.push=nullptr;
        add(s.note,brain?"no brain hook ("+signatures(api,brain,"PushStateToUnityCamera")+")":"no CinemachineBrain");
    }
    return s.missing.empty();
}

bool link(Cam &s,HMODULE game) {
    auto &m=s.m;
    auto bind=[&](Object method,auto &fn,const char *name,bool required) {
        if (!method) return;
        fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(il2cpp::entry(method,game));
        if (!fn) (required?s.missing:s.note)+=std::string((required?s.missing:s.note).empty()?"":",")+name+" entry";
    };
    bind(m.transform,s.transform,"get_transform",true);
    bind(m.mainCamera,s.mainCamera,"get_mainCamera",true);
    bind(m.getPose,s.getPose,"GetPositionAndRotation",true);
    bind(m.setPose,s.setPose,"SetPositionAndRotation",true);
    bind(m.getPos,s.getPos,"get_position",true);
    bind(m.setPos,s.setPos,"set_position",true);
    bind(m.getRot,s.getRot,"get_rotation",true);
    bind(m.setRot,s.setRot,"set_rotation",true);
    bind(m.getFov,s.getFov,"get_fieldOfView",true);
    bind(m.setFov,s.setFov,"set_fieldOfView",true);
    bind(m.controller,s.controller,"get_playerController",true);
    bind(m.block,s.block,"SetBlockAllPlayerAction",true);
    bind(m.blocked,s.blocked,"get_blockPlayerInput",false);
    bind(m.padKey,s.padKey,"GetKey",false);
    bind(m.stick,s.stick,"GetGamepadStickValue",false);
    bind(m.trigger,s.trigger,"GetGamepadTriggerValue",false);
    bind(m.scroll,s.scroll,"get_mouseScrollDelta",false);
    bind(m.axis,s.axis,"GetAxisRaw",false);
    bind(m.player,s.player,"get_player",false);
    bind(m.snapshot,s.snapshot,"get_isInSnapshotMode",false);
    bind(m.clear,s.clear,"_ClearDither",false);
    return s.missing.empty();
}

unsigned install(Cam &s,HMODULE game) {
    unsigned enabled=0;
    auto hook=[&](Object method,auto detour,auto &original,const char *name,bool required) {
        const auto target=il2cpp::entry(method,game);
        void *next{};
        auto &list=required?s.missing:s.note;
        if (!target || MH_CreateHook(target,reinterpret_cast<void *>(detour),&next)!=MH_OK) {
            list+=std::string(list.empty()?"":",")+name+" hook";
            return;
        }
        original=reinterpret_cast<std::remove_reference_t<decltype(original)>>(next);
        if (MH_EnableHook(target)!=MH_OK) {
            MH_RemoveHook(target);
            original=nullptr;
            list+=std::string(list.empty()?"":",")+name+" hook";
            return;
        }
        ++enabled;
    };
    if (s.m.zoom) hook(s.m.zoom,&on_zoom,s.zoom,"Zoom",false);
    if (s.clear) hook(s.m.evaluate,&evaluate_dither,s.evaluate,"EvaluateAllTouchedEntities",false);
    if (s.m.push) hook(s.m.push,&push_state,s.push,"PushStateToUnityCamera",false);
    hook(s.m.turn,&on_input,s.turn,"OnInput",true);
    // The per-frame entry that reads input and drives the camera comes last,
    // and only once the camera input can be taken over.
    if (s.turn) hook(s.m.tick,&tail_late_tick,s.tick,"TailLateTick",true);
    return enabled;
}

State connect(Cam &s) {
    const auto game=GetModuleHandleW(L"GameAssembly.dll");
    if (!game) return State::Pending;
    s.class_from_type=reinterpret_cast<decltype(s.class_from_type)>(GetProcAddress(game,"il2cpp_class_from_type"));
    s.gchandle_new=reinterpret_cast<decltype(s.gchandle_new)>(GetProcAddress(game,"il2cpp_gchandle_new"));
    if (!s.api.bind(game) || !s.fields.bind(game) || !s.class_from_type) {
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
    const auto main=il2cpp::game_thread();
    if (!main) return State::Pending;
    s.mainThread.store(main);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    s.frequency=frequency.QuadPart;
    s.hooks.store(install(s,game));
    return s.tick && s.turn?State::Ready:State::Unavailable;
}

// A single-key script binding or the HUD shortcut takes precedence over a camera key.
void claim(Settings &s,Key key,const std::string &name,const Scripts &scripts,std::ostream &log,const char *label) {
    if (!s.keys[key]) return;
    if (scripts.uses_single_key(name) || scripts.options().hudKey==name) {
        log<<"Free camera "<<label<<" conflict key="<<name<<'\n';
        s.keys[key]=0;
    } else log<<"Free camera "<<label<<" key="<<name<<'\n';
}
}

void configure(const std::filesystem::path &base,const Scripts &scripts,std::ostream &log) {
    auto &s=cam();
    auto next=read_settings(base,s.chosen);
    if (!next.valid) log<<"Camera settings unrecognised, keeping previous selection\n";
    s.chosen=next;
    if (next.present) {
        claim(next,Toggle,next.toggle,scripts,log,"toggle");
        claim(next,Hold,next.hold,scripts,log,"hold");
    }
    {
        std::lock_guard lock(s.guard);
        s.published=next;
    }
    s.revision.fetch_add(1,std::memory_order_release);
    // Without a way to switch it on, stay disconnected.
    const bool enabled=next.present && next.enabled && (next.keys[Toggle] || next.padToggle);
    if (s.wanted.exchange(enabled)!=enabled) log<<"Free camera "<<(enabled?"requested":"released")<<'\n';
    const auto state=s.state.load();
    if (enabled && (state==State::Idle || state==State::Unavailable)) {
        s.attempts=0;
        s.nextAttempt=0;
        s.state.store(State::Pending);
    } else if (!enabled && state==State::Pending) s.state.store(State::Idle);
}

void on_frame() {
    auto &s=cam();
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
    auto &s=cam();
    const Cam::Snapshot now{s.state.load(),s.hooks.load(),s.on.load(),s.held.load(),s.blockActive.load(),
        s.failures.load(),s.mouse.load(),s.wheel.load(),s.zooms.load(),s.reblocks.load(),s.clears.load()};
    if (now==s.reported) return;
    s.reported=now;
    log<<"Free camera "<<labels[unsigned(now.state)]<<(s.wanted.load()?"":" (switched off)")<<" hooks="<<now.hooks
       <<" on="<<now.on<<" mode="<<(now.held?"held":"free")<<" blocked="<<now.blocked<<" reblocks="<<now.reblocks
       <<" mouseFrames="<<now.mouse<<" wheelFrames="<<now.wheel<<" zooms="<<now.zooms<<" fadeClears="<<now.clears
       <<" overlays="<<s.overlays.load()<<" failures="<<now.failures;
    // Written by the connecting thread before it publishes the state.
    if (now.state==State::Unavailable && !s.missing.empty()) log<<" missing="<<s.missing;
    if ((now.state==State::Ready || now.state==State::Unavailable) && !s.note.empty()) log<<" ("<<s.note<<')';
    log<<std::endl;
}
}
