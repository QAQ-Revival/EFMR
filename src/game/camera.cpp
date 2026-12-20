#include "camera.h"
#include "camera_settings.h"
#include "close_view_runtime.h"
#include "il2cpp.h"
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

namespace ef::camera {
namespace {
using il2cpp::Object;
using il2cpp::Weak;
using il2cpp::Param;
enum class State { Idle, Pending, Connecting, Unavailable, Ready };
constexpr const char *labels[]={"off","waiting for Unity","starting","unavailable","active"};
// PlayerActionBlockSource of this module. The game uses 0 to 7.
constexpr int32_t blockSource=0x5143;
// Beyond.Gameplay.View.DitherSource.CameraPitch.
constexpr int32_t ditherPitch=2;
// Il2CppTypeEnum of a generic instance such as List<Camera>.
constexpr int GenericInst=21;
// What the game shows instead of its world. The free camera yields to it.
enum class Scene {None,Loading,Video,Cutscene};
constexpr const char *scenes[]={"none","loading","video","cutscene"};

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
using Push=void (*)(Object,void *,const void *);
using Turn=void (*)(Object,float,float,const void *);
using Zoom=void (*)(Object,float,bool,const void *);
using Evaluate=void (*)(Object,Object,const void *);
using Clear=void (*)(Object,const void *);
using SetBool=void (*)(Object,bool,const void *);
using GetInt=int32_t (*)(const void *);
using SetDither=void (*)(Object,float,int32_t,const void *);
// ScriptableRenderContext is one pointer, passed by value in a register.
using Render=void (*)(Object,uint64_t,Object,const void *);
using CalcDof=Object (*)(float,float,float,float,const void *);
using TryCamera=Object (*)(Object,int32_t,const void *);

// HGDepthOfFieldFocusMode.ManualRanges.
constexpr int32_t manualRanges=1;
// Fields of HGDepthOfFieldData that HGDepthOfField also has, in this order.
constexpr const char *dofRangeNames[]={"nearFocusStart","nearFocusEnd","nearRadius","farFocusStart","farFocusEnd","farRadius"};
// What the free camera writes into the game's HGDepthOfField.
struct DofFields {
    bool enable{};
    int32_t mode{};
    std::array<float,std::size(dofRangeNames)> ranges{};
    bool operator==(const DofFields &) const=default;
};

struct Cam {
    uid::UnityApi api;
    il2cpp::Fields fields;
    Object (*class_from_type)(Object){};
    std::atomic<State> state{State::Idle};
    // The free camera can be switched on; the module connects (free camera
    // or field of view).
    std::atomic<bool> wanted{},needed{};
    std::atomic<DWORD> mainThread{};
    // Method infos, passed back to the methods they describe.
    struct {
        Object transform{},getPose{},setPose{},getPos{},setPos{},getRot{},setRot{};
        Object getFov{},setFov{},mainCamera{},tick{},push{},turn{},zoom{};
        Object controller{},block{},blocked{},padKey{},stick{},trigger{},scroll{},axis{},player{},snapshot{};
        Object evaluate{},clear{},forceClear{};
        Object getNear{},setNear{},getPhysical{},setPhysical{},frameCount{},render{};
        Object instance{},loading{},loadingCg{},fmv{},timeline{},before{},after{};
        Object mainChar{},entityPos{},setDither{};
        Object dofCalc{},dofActive{},dofManual{},hgCamera{},dofGate{};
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
    Clear clear{},forceClear{};
    GetFloat getNear{};
    SetFloat setNear{};
    GetBool getPhysical{};
    SetBool setPhysical{};
    GetInt frameCount{};
    // GameInstance.get_instance, the scene checks and the main character.
    GetStatic instance{};
    GetBool loading{},loadingCg{},fmv{},timeline{},before{},after{};
    GetStatic mainChar{};
    GetVec entityPos{};
    SetDither setDither{};
    // HGDepthOfField.CalcDataByDistance, set only with every field below.
    // IsActive, get_manualEnable, HGCamera.TryGet and get_enableDepthOfField
    // are read for the report.
    CalcDof dofCalc{};
    GetBool dofActive{},dofManual{},dofGate{};
    TryCamera hgCamera{};
    // CinemachineBrain.m_OutputDOF, the written fields of HGDepthOfField
    // (enable, focusMode, then the ranges) and the ranges of
    // HGDepthOfFieldData.
    size_t outputDof=SIZE_MAX;
    std::array<size_t,2+std::size(dofRangeNames)> dofFields;
    std::array<size_t,std::size(dofRangeNames)> dofData;
    // Originals, each stored before its hook is enabled.
    // The shared world tick is hooked and calls this module.
    bool ticking{};
    Push push{};
    Turn turn{};
    Zoom zoom{};
    Evaluate evaluate{};
    Render render{};
    size_t cachedPtr=SIZE_MAX,outputCamera=SIZE_MAX,snapshotSystem=SIZE_MAX;
    // CameraState.Lens.FieldOfView from the start of the struct, and
    // GameInstance.m_world and CameraMono.m_lastPitchOpacity.
    size_t lensFov=SIZE_MAX,world=SIZE_MAX,pitchOpacity=SIZE_MAX;
    Object inputInstance{};
    // Static fields: GameInstance.videoManager, GameWorld.levelLoader,
    // cutsceneManager and dialogTimelineManager.
    Object videoField{},loaderField{},cutsceneField{},dialogField{};
    // Written by the connecting thread before it publishes the state.
    std::string missing,note;
    std::atomic<unsigned> hooks{};
    // Published by the render thread under guard.
    std::mutex guard;
    Settings chosen,published;
    float loggedFov{};
    std::atomic<unsigned> revision{};
    // Main thread only.
    unsigned applied{};
    Settings active;
    Mode mode;
    pad::State padState;
    Free free;
    Overlay overlay;
    // Near plane and physical lens of the camera.
    Override<float> clip;
    Override<bool> physical;
    Follow follow;
    // Depth of field: focus and blur keys, the distance for this frame, the
    // inputs and ranges of the last calculation, and the component written.
    Focus focus;
    float focusNow{};
    std::array<float,4> dofInput{};
    std::array<float,std::size(dofRangeNames)> dofRanges{};
    bool dofComputed{};
    Override<DofFields> dof;
    Weak dofComp{};
    Object dofSeen{};
    // Keyframes, their keys held last frame and the settings they play with.
    Path path;
    unsigned pathHeld{},pathRevision{};
    Weak camera{},blockedBy{};
    Object cameraSeen{},blockedSeen{};
    // The camera dither evaluator whose fades were cleared this session.
    Object cleared{};
    int64_t lastTick{},frequency{};
    // Time.frameCount of the last frame driven, and of the last TailLateTick.
    int32_t driven{},ticked{};
    bool busy{},swallow{},resetHeld{};
    // The field of view goes into the game's camera state on each push.
    bool fovLive{},closeLive{};
    std::atomic<uint64_t> nearWrites{},gameClears{};
    // Counters for the report.
    std::atomic<bool> on{},held{},blockActive{};
    std::atomic<int> yielded{};
    std::atomic<uint64_t> overlays{},failures{},mouse{},wheel{},zooms{},reblocks{},clears{},yields{};
    std::atomic<uint64_t> untickedFrames{},fovPushes{};
    // Depth of field frames, frames that found the game's values in place of
    // the last written ones, and readings after the latest write: 1, 0, or
    // -1 when not read.
    std::atomic<uint64_t> dofFrames{},dofRewrites{};
    std::atomic<int> dofIsActive{-1},dofIsManual{-1},dofQuality{-1};
    // Focus distance, then the written ranges.
    std::array<std::atomic<float>,1+std::size(dofRangeNames)> dofShown{};
    // Keyframes recorded, playback on, playbacks started, and jumps to the
    // first keyframe when a playback starts or loops.
    std::atomic<unsigned> pathKeys{};
    std::atomic<bool> pathPlaying{};
    std::atomic<uint64_t> pathPlays{},pathJumps{},dollyStops{};
    // Calls of each hook.
    struct {
        il2cpp::Probe tick{"CameraManager.TailLateTick"},push{"CinemachineBrain.PushStateToUnityCamera"};
        il2cpp::Probe render{"HGRenderPipeline.Render"},turn{"CameraManager.OnInput"},zoom{"CameraManager.Zoom"};
        il2cpp::Probe evaluate{"CameraMono.EvaluateAllTouchedEntities"};
    } probes;
    // Render thread only.
    // Focused frames presented since the hooks are active.
    uint64_t readyFrames{};
    struct Snapshot {
        State state=State::Idle;
        unsigned hooks{};
        bool on{},held{},blocked{};
        int yielded{};
        uint64_t failures{},mouse{},wheel{},zooms{},reblocks{},clears{},yields{};
        uint64_t dofRewrites{};
        int dofIsActive{},dofIsManual{},dofQuality{};
        unsigned pathKeys{};
        bool pathPlaying{};
        uint64_t pathPlays{},pathJumps{},dollyStops{};
        bool nearSeen{},gameFadeSeen{};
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

void near_plane(Cam &s,Object camera,bool active) {
    if (!camera || !s.getNear || (!active && !s.clip.valid)) return;
    const float current=s.getNear(camera,s.m.getNear);
    float value{};
    if (active) {
        if (!(current>0 && std::isfinite(current))) return;
        value=close_plane(s.clip.game(current));
        if (!s.clip.want(current,value)) return;
        s.nearWrites.fetch_add(1,std::memory_order_relaxed);
    } else if (!s.clip.restore(current,value)) {
        return;
    }
    s.setNear(camera,value,s.m.setNear);
}

// Only a free lens owns physical-camera properties.
void lens(Cam &s,Object camera) {
    near_plane(s,camera,true);
    if (s.getPhysical) {
        const bool current=s.getPhysical(camera,s.m.getPhysical);
        s.physical.game(current);
        if (s.physical.want(current,false)) s.setPhysical(camera,false,s.m.setPhysical);
    }
}

void overlay(Cam &s,Object camera) {
    const auto transform=s.transform(camera,s.m.transform);
    if (!transform) return;
    Pose current;
    read(s,camera,transform,current);
    const auto want=s.free.pose();
    if (s.overlay.update(current,want)) {
        write(s,camera,transform,want,current);
        s.overlays.fetch_add(1,std::memory_order_relaxed);
    }
    lens(s,camera);
}

void forget(Cam &s) {s.overlay.valid=s.clip.valid=s.physical.valid=false;}

// Writes back only what still shows this module's values. Whatever the game
// wrote since stays, so a fresh game pose is never replaced by an old one.
void hand_back(Cam &s,Object camera) {
    const auto transform=camera?s.transform(camera,s.m.transform):nullptr;
    if (!transform) {forget(s);return;}
    Pose current,target;
    read(s,camera,transform,current);
    if (s.overlay.restore(current,target)) write(s,camera,transform,target,current);
    near_plane(s,camera,s.closeLive);
    if (s.getPhysical) {
        bool physical{};
        if (s.physical.restore(s.getPhysical(camera,s.m.getPhysical),physical)) s.setPhysical(camera,physical,s.m.setPhysical);
    }
}

// The main camera of the manager. A new camera starts from its own pose.
Object main_camera(Cam &s,Object manager) {
    const auto camera=s.mainCamera(manager,s.m.mainCamera);
    if (camera!=s.cameraSeen || (s.camera && !s.api.gchandle_get_target(s.camera))) {
        if (s.camera) s.api.gchandle_free(s.camera);
        s.camera=camera?s.api.gchandle_new_weakref(camera,false):0;
        s.cameraSeen=camera;
        forget(s);
    }
    return alive(s,camera)?camera:nullptr;
}
// The main camera last seen, for frames the game does not tick.
Object last_camera(const Cam &s) {
    const auto camera=s.camera?s.api.gchandle_get_target(s.camera):nullptr;
    return alive(s,camera)?camera:nullptr;
}
// The brain's output camera, if it is the main camera.
Object output(const Cam &s,Object brain) {
    Object output{};
    std::memcpy(&output,static_cast<char *>(brain)+s.outputCamera,sizeof(output));
    const auto camera=last_camera(s);
    return camera && output==camera?camera:nullptr;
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
    if (s.active.autoHold && (GetAsyncKeyState(VK_CONTROL)&0x8000)) pressed&=~(1u<<Hold);
    return pressed;
}

// The game's mouse axes report counts times this, +y up.
constexpr float axisScale=0.1f;

struct Device {
    pad::Sample gamepad;
    bool ready{};
    Vec2 scroll{},mouse{};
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
    d.ready=true;
    auto &p=d.gamepad;
    p.sample(s.active.pad,s.active.padToggle,[&](pad::Button button) -> float {
        if (button==pad::LT || button==pad::RT)
            return s.trigger?s.trigger(input,button==pad::LT,s.m.trigger):0.f;
        return s.padKey && s.padKey(input,button,s.m.padKey)?1.f:0.f;
    });
    if (s.stick) {
        d.gamepad.left=s.stick(input,true,true,s.m.stick);
        d.gamepad.right=s.stick(input,false,true,s.m.stick);
        // With a pad in use the game reports the right stick as the wheel.
        if (d.scroll.x==p.right.x && d.scroll.y==p.right.y) d.scroll={};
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

Object read_static(const Cam &s,Object field) {
    Object value{};
    if (field) s.fields.field_static_get_value(field,&value);
    return value;
}
// GameWorld statics are read only while a world exists, so its class has
// its static data.
Scene scene(const Cam &s) {
    const auto game=s.instance?s.instance(s.m.instance):nullptr;
    if (!game) return Scene::None;
    if (s.fmv)
        if (const auto video=read_static(s,s.videoField);video && s.fmv(video,s.m.fmv)) return Scene::Video;
    Object world{};
    std::memcpy(&world,static_cast<char *>(game)+s.world,sizeof(world));
    if (!world) return Scene::None;
    if (s.loading)
        if (const auto loader=read_static(s,s.loaderField))
            if (s.loading(loader,s.m.loading) || (s.loadingCg && s.loadingCg(loader,s.m.loadingCg))) return Scene::Loading;
    if (s.timeline)
        for (const auto field:{s.cutsceneField,s.dialogField})
            if (const auto manager=read_static(s,field))
                if (s.timeline(manager,s.m.timeline) || (s.before && s.before(manager,s.m.before)) ||
                    (s.after && s.after(manager,s.m.after))) return Scene::Cutscene;
    return Scene::None;
}

void follow(Cam &s) {
    if (!s.mainChar || !s.entityPos) return;
    const auto character=s.mainChar(s.m.mainChar);
    const auto at=character?s.entityPos(character,s.m.entityPos):Vec3{};
    s.free.position=s.free.position+s.follow.step(character,at);
}

// Distance from the free camera to the main character, 0 without one.
float character_distance(const Cam &s) {
    if (!s.mainChar || !s.entityPos) return 0;
    const auto character=s.mainChar(s.m.mainChar);
    return character?distance(s.free.position,s.entityPos(character,s.m.entityPos)):0;
}

DofFields read_dof(const Cam &s,Object component) {
    const auto at=static_cast<const char *>(component);
    DofFields f;
    std::memcpy(&f.enable,at+s.dofFields[0],sizeof(f.enable));
    std::memcpy(&f.mode,at+s.dofFields[1],sizeof(f.mode));
    for (size_t i=0;i<f.ranges.size();++i) std::memcpy(&f.ranges[i],at+s.dofFields[2+i],sizeof(float));
    return f;
}
void write_dof(const Cam &s,Object component,const DofFields &f) {
    const auto at=static_cast<char *>(component);
    std::memcpy(at+s.dofFields[0],&f.enable,sizeof(f.enable));
    std::memcpy(at+s.dofFields[1],&f.mode,sizeof(f.mode));
    for (size_t i=0;i<f.ranges.size();++i) std::memcpy(at+s.dofFields[2+i],&f.ranges[i],sizeof(float));
}
// Hands the game's depth of field back once, where it still holds what was
// written, as the pose.
void dof_release(Cam &s) {
    if (!s.dof.valid) return;
    const auto component=s.dofComp?s.api.gchandle_get_target(s.dofComp):nullptr;
    DofFields target;
    if (alive(s,component) && s.dof.restore(read_dof(s,component),target)) write_dof(s,component,target);
    s.dof.valid=false;
}
// After the brain's push: the brain's HGDepthOfField takes manual ranges
// around the focus distance.
void depth_of_field(Cam &s,Object brain,Object camera) {
    Object component{};
    std::memcpy(&component,static_cast<char *>(brain)+s.outputDof,sizeof(component));
    if (!alive(s,component)) return;
    if (component!=s.dofSeen) {
        dof_release(s);
        if (s.dofComp) s.api.gchandle_free(s.dofComp);
        s.dofComp=s.api.gchandle_new_weakref(component,false);
        s.dofSeen=component;
    }
    const std::array<float,4> input{s.focusNow,s.focus.blur(s.active.dofNear),s.focus.blur(s.active.dofFar),s.active.dofBand};
    if (!s.dofComputed || input!=s.dofInput) {
        const auto data=s.dofCalc(input[0],input[1],input[2],input[3],s.m.dofCalc);
        if (!data) return;
        for (size_t i=0;i<s.dofRanges.size();++i)
            std::memcpy(&s.dofRanges[i],static_cast<char *>(data)+s.dofData[i],sizeof(float));
        s.dofInput=input;
        s.dofComputed=true;
    }
    const DofFields want{true,manualRanges,s.dofRanges};
    const auto current=read_dof(s,component);
    if (s.dof.valid && current!=s.dof.written) s.dofRewrites.fetch_add(1,std::memory_order_relaxed);
    s.dof.game(current);
    if (s.dof.want(current,want)) write_dof(s,component,want);
    s.dofFrames.fetch_add(1,std::memory_order_relaxed);
    if (s.dofActive) s.dofIsActive.store(s.dofActive(component,s.m.dofActive),std::memory_order_relaxed);
    if (s.dofManual) s.dofIsManual.store(s.dofManual(component,s.m.dofManual),std::memory_order_relaxed);
    if (s.hgCamera && s.dofGate) {
        const auto hg=s.hgCamera(camera,0,s.m.hgCamera);
        s.dofQuality.store(hg?s.dofGate(hg,s.m.dofGate):-1,std::memory_order_relaxed);
    }
    s.dofShown[0].store(s.focusNow,std::memory_order_relaxed);
    for (size_t i=0;i<s.dofRanges.size();++i) s.dofShown[1+i].store(s.dofRanges[i],std::memory_order_relaxed);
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
        s.padState={};
        s.focus.start(s.active.dofFocus);
    }
    const bool wanted=s.wanted.load(std::memory_order_relaxed);
    const bool fov=s.active.global_fov()>0;
    const bool close=s.active.closeUp;
    if (!wanted && !s.mode.on && !fov && !close) {
        close_view::update(nullptr,{});
        if (s.closeLive) near_plane(s,last_camera(s),false);
        s.closeLive=false;
        s.swallow=false;
        s.fovLive=false;
        s.cleared=nullptr;
        release(s);
        return;
    }
    // Without a manager the game did not tick this frame.
    const auto camera=manager?main_camera(s,manager):last_camera(s);
    const float dt=elapsed(s);
    const bool focus=wanted && focused();
    const unsigned pressed=focus?keys(s):0;
    Device input;
    bool snapshot{};
    // Optional reads must not keep the mode from switching off.
    try {
        if (focus) input=device(s);
        snapshot=in_snapshot(s);
    } catch (...) {
        input={};
        s.failures.fetch_add(1,std::memory_order_relaxed);
    }
    pad::Controls controls;
    if (input.ready) controls=s.padState.update(s.active.pad,s.active.padToggle,input.gamepad);
    else s.padState={};
    unsigned switches{};
    if (pressed&1u<<Toggle) switches|=ToggleKey;
    if (pressed&1u<<Hold) switches|=HoldKey;
    if (controls.toggle) switches|=PadToggle;
    // Read when it can matter: the camera is on, a switch is held, or the
    // field of view must leave the game's cutscenes alone.
    Scene shown=Scene::None;
    try {
        if (s.mode.on || switches || fov || close) shown=scene(s);
    } catch (...) {snapshot=true;s.failures.fetch_add(1,std::memory_order_relaxed);}
    const bool blocked=snapshot || shown!=Scene::None;
    const unsigned events=!wanted?s.mode.stop():camera?s.mode.step(switches,blocked):NoEvent;
    if ((events&TurnedOff) && shown!=Scene::None) {
        s.yields.fetch_add(1,std::memory_order_relaxed);
        s.yielded.store(int(shown),std::memory_order_relaxed);
    }
    s.fovLive=fov && !blocked;
    s.closeLive=close && camera && !blocked;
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
        s.focus.start(s.active.dofFocus);
        forget(s);
    }
    const bool reset=(pressed&1u<<Reset) || controls.reset;
    const bool resetEdge=reset && !s.resetHeld;
    s.resetHeld=reset;
    // Keyframe keys act once per press, while flying.
    constexpr unsigned pathMask=1u<<PathAdd|1u<<PathPlay|1u<<PathClear;
    const bool changed=revision!=s.pathRevision;
    const unsigned pathPressed=driving?pressed&pathMask:0;
    const unsigned pathEdges=changed?0:pathPressed&~s.pathHeld;
    s.pathHeld=s.active.dollyZoom && !focus?pathMask:pathPressed;
    // Dolly cancellation restores the free view, including its zoom.
    // The game camera itself still uses the ordinary hand-back above.
    if (s.path.playing && (!s.mode.on || changed || (s.path.dolly && (!focus || !camera))))
        s.path.stop(s.free);
    s.pathRevision=revision;
    bool started=false;
    if (driving) {
        block(s);
        if (resetEdge && s.overlay.valid) {
            s.path.stop(s.free);
            s.free.reset(s.overlay.base);
        }
        if (pathEdges&1u<<PathClear) {
            s.path.stop(s.free);
            s.path.clear();
        }
        if (pathEdges&1u<<PathAdd) {
            const auto recorded=s.free.pose();
            s.path.stop(s.free);
            s.path.add(recorded);
        }
        if (pathEdges&1u<<PathPlay) {
            if (s.path.playing) s.path.stop(s.free);
            else started=s.active.dollyZoom?
                s.path.play_dolly(s.free,s.active.pathSubjectDistance,s.active.pathTargetFov):s.path.play();
            if (started) {
                s.pathPlays.fetch_add(1,std::memory_order_relaxed);
                s.pathJumps.fetch_add(1,std::memory_order_relaxed);
            }
        }
    }
    if (driving && !s.path.playing) {
        auto axis=[&](Key plus,Key minus) {return float(bool(pressed&1u<<plus))-float(bool(pressed&1u<<minus));};
        Input in;
        in.move={axis(Right,Left)+controls.move.x,axis(Forward,Back)+controls.move.y};
        in.lift=axis(Up,Down)+controls.lift;
        in.roll=axis(RollLeft,RollRight)+controls.roll;
        in.mouse=input.mouse;
        in.stick=controls.turn;
        in.wheel=input.scroll.y;
        in.zoom=controls.zoom;
        in.fast=(pressed&1u<<Fast) || controls.fast;
        s.free.step(in,dt,s.active.speeds);
        if (in.mouse.x || in.mouse.y) s.mouse.fetch_add(1,std::memory_order_relaxed);
        if (in.wheel) s.wheel.fetch_add(1,std::memory_order_relaxed);
    }
    // Holding the camera lets the path continue. Start a dolly shot at
    // the exact first key, even on a slow frame.
    if (s.path.playing) {
        const auto event=s.path.step(s.free,started && s.path.dolly?0.f:dt,
                                     s.active.pathSegment,s.active.pathLoop,s.active.pathEase);
        if (event==Path::Looped) s.pathJumps.fetch_add(1,std::memory_order_relaxed);
        if (event==Path::OutOfRange) s.dollyStops.fetch_add(1,std::memory_order_relaxed);
    }
    s.pathKeys.store(unsigned(s.path.keys.size()),std::memory_order_relaxed);
    s.pathPlaying.store(s.path.playing,std::memory_order_relaxed);
    // Held included, so the character can be played with the camera in tow.
    // Keyframes are in world space, so playback does not follow.
    if (s.mode.on && s.active.follow && !s.path.playing) {
        try {follow(s);} catch (...) {
            s.follow.reset();
            s.failures.fetch_add(1,std::memory_order_relaxed);
        }
    } else s.follow.reset();
    // The push hook writes the depth of field at this focus distance.
    if (s.mode.on && s.active.dof && s.dofCalc) {
        float target{};
        try {target=character_distance(s);} catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
        auto axis=[&](Key plus,Key minus) {
            return driving?float(bool(pressed&1u<<plus))-float(bool(pressed&1u<<minus)):0.f;
        };
        s.focusNow=s.focus.step(axis(FocusFarther,FocusCloser),axis(BlurMore,BlurLess),dt,target);
    } else dof_release(s);
    if (s.mode.on && camera) overlay(s,camera);
    else near_plane(s,camera,s.closeLive);
    // Match visibility to the lens the player sees, including when the
    // world is paused and the render callback is driving the free camera.
    Object player=s.closeLive && s.player?s.player(s.m.player):nullptr;
    Vec3 eye{};
    if (player && s.mode.on) eye=s.free.position;
    else if (player) {
        const auto transform=s.transform(camera,s.m.transform);
        if (transform) {
            Pose current;
            read(s,camera,transform,current);
            eye=current.position;
        } else player=nullptr;
    }
    close_view::update(player,eye);
    s.on.store(s.mode.on,std::memory_order_relaxed);
    s.held.store(s.mode.held,std::memory_order_relaxed);
}

// Hooks. TailLateTick and the brain hook run after the original, so the
// free pose lands on what the game wrote last in either order. The shared
// world tick calls this after the game's TailLateTick, before any other
// module.
void tail_late_tick(Object self,float dt) {
    auto &s=cam();
    s.probes.tick.hit();
    if (!self || !on_main(s) || s.busy) return;
    s.busy=true;
    // A managed exception must not unwind into the game's caller.
    try {
        if (s.frameCount) s.ticked=s.driven=s.frameCount(s.m.frameCount);
        frame(s,self);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.busy=false;
}
// The field of view is written into the game's state for this push only,
// so Cinemachine keeps its own lens and blends.
struct LensFov {
    float *at{};
    float game{};
    ~LensFov() {if (at) *at=game;}
};
void push_state(Object self,void *state,const void *method) {
    auto &s=cam();
    s.probes.push.hit();
    const bool ours=self && on_main(s) && !s.busy && s.camera && (s.mode.on || s.fovLive || s.closeLive);
    const auto camera=ours?output(s,self):nullptr;
    LensFov fov;
    if (camera && state && s.fovLive && s.lensFov!=SIZE_MAX) {
        fov.at=reinterpret_cast<float *>(static_cast<char *>(state)+s.lensFov);
        fov.game=*fov.at;
        *fov.at=s.active.global_fov();
        s.fovPushes.fetch_add(1,std::memory_order_relaxed);
    }
    s.push(self,state,method);
    if (!camera) return;
    s.busy=true;
    try {
        if (s.mode.on) {
            overlay(s,camera);
            if (s.active.dof && s.dofCalc) depth_of_field(s,self,camera);
        } else near_plane(s,camera,s.closeLive);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
    s.busy=false;
}
// Unity renders each frame, also while Time.timeScale is 0 and the game's
// ticks stop. Once TailLateTick has missed a whole frame, each frame is
// driven here, before the cameras are culled. A render earlier in a frame
// the game still ticks, such as a render texture, leaves the frame alone.
void render(Object self,uint64_t context,Object cameras,const void *method) {
    auto &s=cam();
    s.probes.render.hit();
    if (self && on_main(s) && !s.busy && s.camera && (s.mode.on || s.wanted.load(std::memory_order_relaxed))) {
        s.busy=true;
        try {
            if (const int32_t now=s.frameCount(s.m.frameCount);now!=s.driven && now-s.ticked>1) {
                s.driven=now;
                frame(s,nullptr);
                s.untickedFrames.fetch_add(1,std::memory_order_relaxed);
            }
        } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
        s.busy=false;
    }
    s.render(self,context,cameras,method);
}
// Turns and zoom of the game camera. Dropped while the free camera drives,
// so the game camera stays where it is. The free camera reads the devices.
void on_input(Object self,float x,float y,const void *method) {
    auto &s=cam();
    s.probes.turn.hit();
    if (!s.swallow || !on_main(s)) s.turn(self,x,y,method);
}
void on_zoom(Object self,float delta,bool tween,const void *method) {
    auto &s=cam();
    s.probes.zoom.hit();
    if (!s.swallow || !on_main(s)) {s.zoom(self,delta,tween,method);return;}
    s.zooms.fetch_add(1,std::memory_order_relaxed);
}
// _ClearDither leaves the main character's pitch fade, a source of its own.
// Clears it and records full opacity as the last pitch fade, so the game
// sets its own value again once the evaluation resumes.
void clear_pitch(Cam &s,Object dither) {
    if (!s.setDither || !s.mainChar || s.pitchOpacity==SIZE_MAX) return;
    const auto character=s.mainChar(s.m.mainChar);
    if (!character) return;
    s.setDither(character,1.f,ditherPitch,s.m.setDither);
    const float opaque=1;
    std::memcpy(static_cast<char *>(dither)+s.pitchOpacity,&opaque,sizeof(opaque));
}
// The game fades characters, weapons and NPCs between the camera and its
// target and close to the camera. A free camera reaches distances the game
// camera never does, so while it is on (held included) the evaluation is
// skipped and the fades it left are cleared once. Off, it runs again.
void evaluate_dither(Object self,Object camera,const void *method) {
    auto &s=cam();
    s.probes.evaluate.hit();
    if (!self || !on_main(s) || !s.mode.on) {
        s.evaluate(self,camera,method);
        // Preserve the ordinary game camera evaluation. Only clear its
        // distance/pitch fade on the active world camera, never a preview.
        if (self && camera && on_main(s) && s.closeLive && s.forceClear && camera==s.cameraSeen) {
            try {
                s.forceClear(self,s.m.forceClear);
                s.gameClears.fetch_add(1,std::memory_order_relaxed);
            } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
        }
        return;
    }
    if (self==s.cleared) return;
    s.cleared=self;
    try {
        if (s.forceClear) s.forceClear(self,s.m.forceClear);
        else s.clear(self,s.m.clear);
        clear_pitch(s,self);
    } catch (...) {s.failures.fetch_add(1,std::memory_order_relaxed);}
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
    const auto unityTime=type("UnityEngine","Time");
    const auto pipeline=type("HG.Rendering.Runtime","HGRenderPipeline");
    const auto cameraState=type("Cinemachine","CameraState");
    const auto world=type("Beyond.Gameplay.Core","GameWorld");
    const auto loader=type("Beyond.Gameplay.Core","GameLevelLoader");
    const auto video=type("Beyond.Gameplay.View","VideoManager");
    const auto timeline=type("Beyond.Gameplay.Core","MainStreamTimelineManagerBase");
    const auto entity=type("Beyond.Gameplay.Core","Entity");
    const auto viewUtils=type("Beyond.Gameplay.View","ViewUtils");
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
    want(m.forceClear,dither,"CameraMono","ForceClearDither",Void,{});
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
    // Depth of field, written after the brain's push.
    const auto dof=type("HG.Rendering.Runtime","HGDepthOfField");
    const auto dofData=type("HG.Rendering.Runtime","HGDepthOfFieldData");
    const auto hgCamera=type("HG.Rendering.Runtime","HGCamera");
    auto offset=[&](Object klass,const char *name) {
        const auto field=klass?s.fields.class_get_field_from_name(klass,name):nullptr;
        return field?s.fields.field_get_offset(field):SIZE_MAX;
    };
    s.outputDof=offset(brain,"m_OutputDOF");
    s.dofFields[0]=offset(dof,"enable");
    s.dofFields[1]=offset(dof,"focusMode");
    for (size_t i=0;i<std::size(dofRangeNames);++i) {
        s.dofFields[2+i]=offset(dof,dofRangeNames[i]);
        s.dofData[i]=offset(dofData,dofRangeNames[i]);
    }
    m.dofCalc=get(dof,"CalcDataByDistance",Class,{{Float},{Float},{Float},{Float}},true);
    if (!m.push || !m.dofCalc || s.outputDof==SIZE_MAX || std::ranges::count(s.dofFields,SIZE_MAX) ||
        std::ranges::count(s.dofData,SIZE_MAX)) {
        m.dofCalc=nullptr;
        add(s.note,"no depth of field");
    } else {
        want(m.dofActive,dof,"HGDepthOfField","IsActive",Boolean,{});
        want(m.dofManual,dof,"HGDepthOfField","get_manualEnable",Boolean,{});
        want(m.hgCamera,hgCamera,"HGCamera","TryGet",Class,{{Class},integer},true);
        want(m.dofGate,hgCamera,"HGCamera","get_enableDepthOfField",Boolean,{});
    }
    want(m.getNear,camera,"Camera","get_nearClipPlane",Float,{});
    want(m.setNear,camera,"Camera","set_nearClipPlane",Void,{{Float}});
    if (!m.getNear || !m.setNear) m.getNear=m.setNear=nullptr;
    want(m.getPhysical,camera,"Camera","get_usePhysicalProperties",Boolean,{});
    want(m.setPhysical,camera,"Camera","set_usePhysicalProperties",Void,{{Boolean}});
    if (!m.getPhysical || !m.setPhysical) m.getPhysical=m.setPhysical=nullptr;
    // Field offsets of value types count the boxed object header.
    constexpr size_t header=2*sizeof(void *);
    if (const auto field=cameraState?s.fields.class_get_field_from_name(cameraState,"Lens"):nullptr)
        if (const auto lens=s.class_from_type(s.fields.field_get_type(field)))
            if (const auto fov=s.fields.class_get_field_from_name(lens,"FieldOfView"))
                s.lensFov=s.fields.field_get_offset(field)-header+s.fields.field_get_offset(fov)-header;
    if (s.lensFov==SIZE_MAX) add(s.note,"no CameraState.Lens.FieldOfView");
    // Frames the game does not tick are driven from the render pipeline.
    want(m.frameCount,unityTime,"Time","get_frameCount",Int32,{},true);
    if (m.frameCount) want(m.render,pipeline,"HGRenderPipeline","Render",Void,{{ValueType},{GenericInst}});
    // What the game shows instead of its world.
    want(m.instance,game,"GameInstance","get_instance",Class,{},true);
    if (game)
        if (auto field=s.fields.class_get_field_from_name(game,"m_world")) s.world=s.fields.field_get_offset(field);
    if (s.world==SIZE_MAX) m.instance=nullptr;
    auto statics=[&](Object &slot,Object klass,const char *label,const char *name) {
        slot=klass?s.fields.class_get_field_from_name(klass,name):nullptr;
        if (!slot) add(s.note,std::string("no ")+label+'.'+name);
        return slot!=nullptr;
    };
    if (statics(s.videoField,game,"GameInstance","videoManager"))
        want(m.fmv,video,"VideoManager","get_isPlayingFMV",Boolean,{});
    if (statics(s.loaderField,world,"GameWorld","levelLoader")) {
        want(m.loading,loader,"GameLevelLoader","get_isLoading",Boolean,{});
        want(m.loadingCg,loader,"GameLevelLoader","get_isPlayingLoadingCg",Boolean,{});
    }
    if (statics(s.cutsceneField,world,"GameWorld","cutsceneManager") &&
        statics(s.dialogField,world,"GameWorld","dialogTimelineManager")) {
        want(m.timeline,timeline,"MainStreamTimelineManagerBase","get_isMainTimelinePlaying",Boolean,{});
        want(m.before,timeline,"MainStreamTimelineManagerBase","get_isInBeforeScreen",Boolean,{});
        want(m.after,timeline,"MainStreamTimelineManagerBase","get_isInAfterScreen",Boolean,{});
    }
    if (!m.instance) add(s.note,"no GameInstance.m_world");
    // The main character: following and its pitch fade.
    want(m.mainChar,controller,"PlayerController","GetMainCharacter",Class,{},true);
    want(m.entityPos,entity,"Entity","get_position",ValueType,{});
    want(m.setDither,viewUtils,"ViewUtils","SetEntityDither",Void,{{Class},{Float},integer},true);
    if (dither)
        if (auto field=s.fields.class_get_field_from_name(dither,"m_lastPitchOpacity")) s.pitchOpacity=s.fields.field_get_offset(field);
    if (s.pitchOpacity==SIZE_MAX) add(s.note,"no CameraMono.m_lastPitchOpacity");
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
    bind(m.forceClear,s.forceClear,"ForceClearDither",false);
    bind(m.getNear,s.getNear,"get_nearClipPlane",false);
    bind(m.setNear,s.setNear,"set_nearClipPlane",false);
    if (!s.getNear || !s.setNear) s.getNear=nullptr;
    bind(m.getPhysical,s.getPhysical,"get_usePhysicalProperties",false);
    bind(m.setPhysical,s.setPhysical,"set_usePhysicalProperties",false);
    if (!s.getPhysical || !s.setPhysical) s.getPhysical=nullptr;
    bind(m.frameCount,s.frameCount,"get_frameCount",false);
    bind(m.instance,s.instance,"get_instance",false);
    bind(m.fmv,s.fmv,"get_isPlayingFMV",false);
    bind(m.loading,s.loading,"get_isLoading",false);
    bind(m.loadingCg,s.loadingCg,"get_isPlayingLoadingCg",false);
    bind(m.timeline,s.timeline,"get_isMainTimelinePlaying",false);
    bind(m.before,s.before,"get_isInBeforeScreen",false);
    bind(m.after,s.after,"get_isInAfterScreen",false);
    bind(m.mainChar,s.mainChar,"GetMainCharacter",false);
    bind(m.entityPos,s.entityPos,"get_position",false);
    bind(m.setDither,s.setDither,"SetEntityDither",false);
    bind(m.dofCalc,s.dofCalc,"CalcDataByDistance",false);
    bind(m.dofActive,s.dofActive,"IsActive",false);
    bind(m.dofManual,s.dofManual,"get_manualEnable",false);
    bind(m.hgCamera,s.hgCamera,"TryGet",false);
    bind(m.dofGate,s.dofGate,"get_enableDepthOfField",false);
    return s.missing.empty();
}

unsigned install(Cam &s,HMODULE game) {
    unsigned enabled=0;
    auto hook=[&](Object method,auto detour,auto &original,il2cpp::Probe &probe,const char *name,bool required) {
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
        probe.hooked.store(true,std::memory_order_release);
        if (const auto with=il2cpp::sharers(s.api,method,game);!with.empty())
            s.note+=std::string(s.note.empty()?"":",")+name+" entry shared with "+with;
    };
    auto &p=s.probes;
    if (s.m.zoom) hook(s.m.zoom,&on_zoom,s.zoom,p.zoom,"Zoom",false);
    if (s.clear || s.forceClear) hook(s.m.evaluate,&evaluate_dither,s.evaluate,p.evaluate,"EvaluateAllTouchedEntities",false);
    if (s.m.push) hook(s.m.push,&push_state,s.push,p.push,"PushStateToUnityCamera",false);
    if (s.frameCount && s.m.render) hook(s.m.render,&render,s.render,p.render,"HGRenderPipeline.Render",false);
    hook(s.m.turn,&on_input,s.turn,p.turn,"OnInput",true);
    // The per-frame entry that reads input and drives the camera comes last,
    // and only once the camera input can be taken over.
    if (s.turn) {
        // Shared with other modules that work once per world frame.
        s.ticking=world::attach(il2cpp::entry(s.m.tick,game),world::Camera,&tail_late_tick);
        if (!s.ticking) s.missing+=std::string(s.missing.empty()?"":",")+"TailLateTick hook";
        else {
            ++enabled;
            p.tick.hooked.store(true,std::memory_order_release);
            if (const auto with=il2cpp::sharers(s.api,s.m.tick,game);!with.empty())
                s.note+=std::string(s.note.empty()?"":",")+"TailLateTick entry shared with "+with;
        }
    }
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
    if (found && !close_view::connect(s.api,s.fields,game,domain)) {
        if (!s.note.empty()) s.note+=",";
        s.note+="no close view bounds";
    }
    s.api.thread_detach(thread);
    if (!found || !link(s,game)) return State::Unavailable;
    const auto main=il2cpp::game_thread();
    if (!main) return State::Pending;
    s.mainThread.store(main);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    s.frequency=frequency.QuadPart;
    s.hooks.store(install(s,game));
    return s.ticking && s.turn?State::Ready:State::Unavailable;
}

// Reload, a single-key script binding, the HUD, mods or outline shortcut takes
// precedence over a camera key.
void claim(Settings &s,Key key,const std::string &name,const Scripts &scripts,std::ostream &log,const char *label) {
    if (!s.keys[key]) return;
    const auto &options=scripts.options();
    if (options.reloadKey==name || scripts.uses_single_key(name) || options.hudKey==name ||
        options.modsKey==name || (options.outline && options.outlineKey==name)) {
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
    next.closeUp=next.present && next.enabled && scripts.options().noFade;
    if (next.present) {
        claim(next,Toggle,next.toggle,scripts,log,"toggle");
        const auto &o=scripts.options();
        if (!next.holdExplicit && next.hold==o.hudKey) {
            for (const auto name:{"f8","f9"}) {
                const int code=name[1]=='8'?VK_F8:VK_F9;
                if (std::find(next.keys.begin(),next.keys.end(),code)!=next.keys.end() ||
                    scripts.uses_single_key(name) || o.modsKey==name || o.reloadKey==name ||
                    o.captureKey==name || o.skipKey==name || (o.outline && o.outlineKey==name)) continue;
                next.keys[Hold]=code;
                next.hold=next.names[Hold]=name;
                next.autoHold=true;
                break;
            }
        }
        claim(next,Hold,next.hold,scripts,log,"hold");
        constexpr const char *dofLabels[]={"focus_closer","focus_farther","blur_less","blur_more"};
        for (size_t i=0;i<std::size(dofKeys);++i) claim(next,dofKeys[i],next.names[dofKeys[i]],scripts,log,dofLabels[i]);
        constexpr const char *pathLabels[]={"path_add","path_play","path_clear"};
        for (size_t i=0;i<std::size(pathKeys);++i) claim(next,pathKeys[i],next.names[pathKeys[i]],scripts,log,pathLabels[i]);
        if (next.path && next.dollyZoom)
            log<<"Free camera dolly zoom subjectDistance="<<next.pathSubjectDistance<<" targetFov="<<next.pathTargetFov<<'\n';
    }
    {
        std::lock_guard lock(s.guard);
        s.published=next;
    }
    s.revision.fetch_add(1,std::memory_order_release);
    const bool wanted=next.free_camera();
    const float fov=next.global_fov();
    const bool needed=wanted || fov>0 || next.closeUp;
    if (s.wanted.exchange(wanted)!=wanted) log<<"Free camera "<<(wanted?"requested":"released")<<'\n';
    if (fov!=s.loggedFov) {
        s.loggedFov=fov;
        log<<"Camera field of view ";
        if (fov>0) log<<fov<<'\n';
        else log<<"released\n";
    }
    s.needed.store(needed);
    const auto state=s.state.load();
    if (needed && (state==State::Idle || state==State::Unavailable)) {
        s.attempts=0;
        s.nextAttempt=0;
        s.state.store(State::Pending);
    } else if (!needed && state==State::Pending) s.state.store(State::Idle);
}

const Settings &published_settings() {return cam().published;}

void on_frame() {
    auto &s=cam();
    const auto state=s.state.load();
    if (state==State::Ready) ++s.readyFrames;
    if (state!=State::Pending || !s.needed.load()) return;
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
    close_view::report(log);
    // The render pipeline runs on every frame, title and loading screens
    // included. The other per-frame entries run only in the world, which
    // calls to the camera manager and the dither evaluation attest.
    auto &p=s.probes;
    il2cpp::report_quiet(log,"Free camera",p.render,s.readyFrames,"frames");
    il2cpp::report_quiet(log,"Free camera",p.tick,p.turn.count()+p.evaluate.count(),
                         "calls of CameraManager.OnInput and CameraMono.EvaluateAllTouchedEntities");
    il2cpp::report_quiet(log,"Free camera",p.push,p.tick.count()+p.evaluate.count(),
                         "calls of CameraManager.TailLateTick and CameraMono.EvaluateAllTouchedEntities");
    const Cam::Snapshot now{s.state.load(),s.hooks.load(),s.on.load(),s.held.load(),s.blockActive.load(),s.yielded.load(),
        s.failures.load(),s.mouse.load(),s.wheel.load(),s.zooms.load(),s.reblocks.load(),s.clears.load(),s.yields.load(),
        s.dofRewrites.load(),s.dofIsActive.load(),s.dofIsManual.load(),s.dofQuality.load(),
        s.pathKeys.load(),s.pathPlaying.load(),s.pathPlays.load(),s.pathJumps.load(),s.dollyStops.load(),
        s.nearWrites.load()!=0,s.gameClears.load()!=0};
    if (now==s.reported) return;
    s.reported=now;
    log<<"Free camera "<<labels[unsigned(now.state)]<<(s.wanted.load()?"":" (switched off)")<<" hooks="<<now.hooks
       <<" on="<<now.on<<" mode="<<(now.held?"held":"free")<<" blocked="<<now.blocked<<" reblocks="<<now.reblocks
       <<" mouseFrames="<<now.mouse<<" wheelFrames="<<now.wheel<<" zooms="<<now.zooms<<" fadeClears="<<now.clears
       <<" yields="<<now.yields<<" lastYield="<<scenes[now.yielded]<<" untickedFrames="<<s.untickedFrames.load()
       <<" fovPushes="<<s.fovPushes.load()<<" overlays="<<s.overlays.load()<<" failures="<<now.failures
       <<" nearWrites="<<s.nearWrites.load()<<" gameFadeClears="<<s.gameClears.load();
    if (s.chosen.dof) {
        auto reading=[](int v) {return v<0?"unread":v?"1":"0";};
        auto shown=[&](size_t i) {return s.dofShown[i].load(std::memory_order_relaxed);};
        log<<" dofFrames="<<s.dofFrames.load()<<" dofRewrites="<<now.dofRewrites<<" dofActive="<<reading(now.dofIsActive)
           <<" dofManual="<<reading(now.dofIsManual)<<" dofQuality="<<reading(now.dofQuality)<<" dofFocus="<<shown(0)
           <<" dofNear="<<shown(1)<<".."<<shown(2)<<'@'<<shown(3)<<" dofFar="<<shown(4)<<".."<<shown(5)<<'@'<<shown(6);
    }
    if (s.chosen.path)
        log<<" keyframes="<<now.pathKeys<<" playing="<<now.pathPlaying<<" plays="<<now.pathPlays<<" jumps="<<now.pathJumps;
    if (s.chosen.path && s.chosen.dollyZoom) log<<" dollyStops="<<now.dollyStops;
    // Written by the connecting thread before it publishes the state.
    if (now.state==State::Unavailable && !s.missing.empty()) log<<" missing="<<s.missing;
    if ((now.state==State::Ready || now.state==State::Unavailable) && !s.note.empty()) log<<" ("<<s.note<<')';
    log<<std::endl;
}
}
