#include "service.h"
#include "unity.h"
#include "hud.h"
#include "panels.h"
#include "game/il2cpp.h"
#include <MinHook.h>
#include <atomic>
#include <cstring>
#include <ostream>
#include <thread>
#include <utility>

namespace ef::uid {
namespace {
constexpr unsigned expiryShift=ObservationWindow::selectionBits+targetBits;
enum class State { Idle, Pending, Connecting, Unavailable, Conflict, Waiting, Ready };
constexpr const char *labels[]={"off","waiting for Unity","starting","unavailable","external controller","waiting for canvas","active"};
struct Ui {
    UnityScene scene;
    Controller controller;
    HudShortcut hud;
    WatermarkPanels panels;
    using Canvas=void (*)(Object);
    using Mesh=void (*)(Object,Object);
    Canvas canvas{};
    Mesh mesh{};
    std::atomic<State> state{State::Idle};
    ObservationWindow window;
    std::atomic<uint64_t> lease{};
    std::atomic<DWORD> mainThread{};
    std::atomic<unsigned> hiddenPanels{};
    // Calls of each hook.
    il2cpp::Probe canvasProbe{"Canvas.SendWillRenderCanvases"},meshProbe{"TextMeshProUGUI.GenerateTextMesh"};
    // Hooked methods whose entry other methods share. Written by the
    // connecting thread before it publishes the state.
    std::string shared;
    // Only accessed on the UI thread.
    ObservationWindow::Request applied;
    uint64_t nextFrame{};
    bool syncing{};
    // Only accessed by the render thread, under the existing runtime lock.
    State reported=State::Idle;
    ObservationWindow::Snapshot lastWindow;
    unsigned lastMask{},lastPanels{};
    // Focused frames since the hooks are active.
    uint64_t hookedFrames{};
    bool sharedReported{};
    unsigned attempts{};
    uint64_t nextAttempt{};
};
// The loader pins the runtime for the process lifetime. Avoid managed
// calls from static destructors after the Unity domain has shut down.
Ui &ui() {static auto *service=new Ui;return *service;}

void publish(Ui &s,uint64_t now) {
    const auto event=s.controller.observation();
    if (!s.window.record(s.applied,event)) return;
    const auto mask=event.seen;
    // Include the exact settings that produced the acknowledgement so
    // a reload cannot mistake an old "show" for a confirmed "hide".
    s.lease.store(mask?((now+1000)<<expiryShift)|(s.applied.settings()<<targetBits)|mask:0,std::memory_order_release);
}

void tick(Ui &s) {
    const auto request=s.window.request();
    const auto desired=request.settings();
    if (!desired && !s.controller.tracking() && !s.panels.tracking()) {s.applied=request;return;}
    auto now=GetTickCount64();
    if (s.applied==request && now<s.nextFrame) return;
    s.nextFrame=now+125;
    s.applied=request;
    const auto settings=Settings::decode(desired);
    s.controller.frame(s.scene,settings,now);
    s.panels.frame(s.scene,settings.hides(Target::Watermark),now);
    s.hiddenPanels.store(s.panels.hidden());
    publish(s,now);
}

void canvas_event(Object info) {
    auto &s=ui();
    s.canvasProbe.hit();
    auto state=s.state.load(std::memory_order_acquire);
    if (state==State::Waiting) {
        DWORD process{};
        auto owner=GetWindowThreadProcessId(GetForegroundWindow(),&process);
        if (process==GetCurrentProcessId() && owner==GetCurrentThreadId()) {
            s.mainThread.store(owner);
            s.state.store(State::Ready);
            state=State::Ready;
        }
    }
    if (state==State::Ready && s.mainThread.load()==GetCurrentThreadId() && !s.syncing) {
        s.syncing=true;
        try {
            s.hud.canvas(s.scene,GetTickCount64());
            tick(s);
        } catch (...) {s.lease.store(0);}
        s.syncing=false;
    }
    s.canvas(info);
}

void generate_mesh(Object label,Object info) {
    auto &s=ui();
    s.meshProbe.hit();
    const auto request=s.window.request();
    if (s.mainThread.load()==GetCurrentThreadId() && !s.syncing && (request.settings() || s.applied.settings())) {
        s.syncing=true;
        try {
            if (s.applied!=request) tick(s);
            s.controller.before_mesh(s.scene,label);
            publish(s,GetTickCount64());
        } catch (...) {s.lease.store(0);}
        s.syncing=false;
    }
    s.mesh(label,info);
}

// IL2CPP MethodInfo starts with the generated method entry. Only use
// resolved methods with the exact signatures checked by UnityScene.
Object entry(Object method,HMODULE expected) {
    Object address{};
    std::memcpy(&address,method,sizeof(address));
    HMODULE owner{};
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(address),&owner) ||
        owner!=expected) return nullptr;
    return address;
}

State connect(Ui &s) {
    if (GetModuleHandleW(L"hide_uid.dll") || GetModuleHandleW(L"applepie_manager.dll")) return State::Conflict;
    auto game=GetModuleHandleW(L"GameAssembly.dll");
    if (!game) return State::Pending;
    auto &api=s.scene.api;
    if (!api.bind(game)) return State::Unavailable;
    auto domain=api.domain_get();
    if (!domain) return State::Pending;
    auto thread=api.thread_attach(domain);
    if (!thread) return State::Unavailable;
    const auto ready=s.scene.discover(domain);
    api.thread_detach(thread);
    if (!ready) return State::Pending;
    auto canvas=entry(s.scene.methods.canvasEvent,game);
    auto mesh=entry(s.scene.methods.generateMesh,game);
    if (!canvas || !mesh || canvas==mesh) return State::Unavailable;
    if (MH_CreateHook(canvas,reinterpret_cast<Object>(canvas_event),reinterpret_cast<Object *>(&s.canvas))!=MH_OK)
        return State::Unavailable;
    if (MH_CreateHook(mesh,reinterpret_cast<Object>(generate_mesh),reinterpret_cast<Object *>(&s.mesh))!=MH_OK) {
        MH_RemoveHook(canvas);
        return State::Unavailable;
    }
    if (MH_EnableHook(mesh)==MH_OK && MH_EnableHook(canvas)==MH_OK) {
        s.shared.clear();
        for (auto [method,probe]:{std::pair{s.scene.methods.canvasEvent,&s.canvasProbe},
                                  std::pair{s.scene.methods.generateMesh,&s.meshProbe}}) {
            probe->hooked.store(true,std::memory_order_release);
            if (const auto with=il2cpp::sharers(api,method,game);!with.empty())
                s.shared+=std::string(s.shared.empty()?"":",")+probe->name+'='+with;
        }
        return State::Waiting;
    }
    MH_RemoveHook(mesh);
    MH_RemoveHook(canvas);
    return State::Unavailable;
}

void report_window(Ui &s,std::ostream &log,ObservationWindow::Snapshot window,unsigned mask) {
    auto state=window.request.settings()?s.state.load():State::Idle;
    const auto panels=s.hiddenPanels.load();
    if (s.reported==state && s.lastMask==mask && s.lastWindow==window && s.lastPanels==panels) return;
    s.reported=state;s.lastMask=mask;s.lastWindow=window;s.lastPanels=panels;
    const auto &m=window.masks;
    log<<"UID controls "<<labels[unsigned(state)]<<" confirmed="<<mask
       <<" seen="<<m.seen<<" hiddenReadback="<<m.hidden<<" restored="<<m.restored<<" panels="<<panels<<std::endl;
}
}

void configure(const std::filesystem::path &base,const Scripts &scripts,std::ostream &log) {
    auto &s=ui();
    s.hud.configure(scripts,log);
    const auto previousSelection=Settings::decode(s.window.request().settings());
    auto group=[&](Settings selected,unsigned mask,const char *name) {
        if (selected.valid) return selected;
        log<<name<<" settings unrecognised; previous selection retained\n";
        return Settings{previousSelection.controlled&mask,previousSelection.hidden&mask};
    };
    const auto ids=group(read_settings(base),uidMask,"UID");
    const auto names=group(read_names(base),nameMask,"Nickname");
    const Settings settings{ids.controlled|names.controlled,ids.hidden|names.hidden};
    const auto desired=settings.bits();
    if (s.window.request().settings()!=desired) {
        // Flush the previous window even if a reload preceded the 10 s log.
        const auto mask=confirmed().controlled;
        const auto previous=s.window.select(desired);
        s.lease.store(0);
        report_window(s,log,previous,mask);
    }
    const auto state=s.state.load();
    s.attempts=0;
    s.nextAttempt=0;
    if (state==State::Idle || state==State::Pending || state==State::Unavailable || state==State::Conflict) {
        s.state.store(desired || s.hud.enabled()?State::Pending:State::Idle);
    }
    if (desired) log<<"UID controls requested="<<settings.controlled<<" hidden="<<settings.hidden<<'\n';
}

void sample_hud(const Frame &input) {
    auto &s=ui();
    if (s.hud.enabled()) s.hud.sample(input);
}
bool hud_hidden() noexcept {return ui().hud.hiding();}
bool hud_shortcut_enabled() noexcept {return ui().hud.enabled();}

void on_frame() {
    auto &s=ui();
    const auto state=s.state.load();
    if (state==State::Waiting || state==State::Ready) ++s.hookedFrames;
    if (state!=State::Pending || !(s.window.request().settings() || s.hud.enabled())) return;
    // The Vulkan device can predate the managed UI assemblies. Retry from
    // foreground frames only, with no sleeping worker during device shutdown.
    const auto now=GetTickCount64();
    if (now<s.nextAttempt) return;
    if (s.attempts==6) {s.state.store(State::Unavailable);return;}
    s.nextAttempt=now+(500ull<<s.attempts++);
    s.state.store(State::Connecting);
    try {
        std::thread([&s] {
            try {s.state.store(connect(s));}
            catch (...) {s.state.store(State::Unavailable);}
        }).detach();
    } catch (...) {s.state.store(State::Unavailable);}
}

void suspend() {
    ui().hud.cancel();
    ui().window.select(0);
    ui().lease.store(0);
}
Settings confirmed() noexcept {
    const auto &s=ui();
    const auto lease=s.lease.load(std::memory_order_acquire);
    const auto applied=unsigned(lease>>targetBits)&ObservationWindow::selectionMask;
    if (!lease || GetTickCount64()>=(lease>>expiryShift) ||
        applied!=s.window.request().settings()) return {};
    const auto mask=unsigned(lease)&targetMask;
    return {mask,mask&Settings::decode(applied).hidden};
}
void report(std::ostream &log) {
    auto &s=ui();
    const auto state=s.state.load();
    // Unity sends the canvas event on every frame, title and loading
    // screens included.
    il2cpp::report_quiet(log,"UID controls",s.canvasProbe,s.hookedFrames,"frames");
    if ((state==State::Waiting || state==State::Ready) && !s.shared.empty() && !s.sharedReported) {
        s.sharedReported=true;
        log<<"UID controls hook entry shared: "<<s.shared<<std::endl;
    }
    s.hud.report(log,state==State::Unavailable || state==State::Conflict);
    report_window(s,log,s.window.snapshot(),confirmed().controlled);
}
}
