#include "key_input.h"
#include <mmsystem.h>
#include <Xinput.h>
#include <atomic>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif

namespace ef::vk {
namespace {
using namespace ef::input;

// A synthetic press of 18 ms spans several polls.
constexpr LONGLONG PollInterval=40000; // 100 ns units

// Wheel notches and numpad Enter only arrive as window messages. The
// window thread counts them and the samplers compare the counts.
enum Pulse {PulseWheelUp,PulseWheelDown,PulseWheelLeft,PulseWheelRight,PulseEnter,PulseCount};

struct Joystick {
    UINT id;
    int family;
    bool operator==(const Joystick &) const=default;
};

struct State {
    std::mutex lock;
    // Guarded by lock.
    KeyLatches latches;
    std::array<uint32_t,PulseCount> seen{};
    ULONGLONG xinputRetry[XUSER_MAX_COUNT]{};
    std::vector<Joystick> joysticks;
    std::string notes;
    // Shared without the lock.
    std::atomic<bool> active{},pads{},enterDown{},rawWheel{},rawEnter{};
    std::array<std::atomic<uint32_t>,PulseCount> pulses{};
    HANDLE wake{};
    // Polling thread only.
    ULONGLONG nextScan{};
    std::vector<Joystick> lastScan;
    // Render thread only.
    KeyFrame frame;
    bool started{},messages{};
    HHOOK hook{};
    DWORD hookThread{};
};
State &state() {static auto *s=new State;return *s;}

using XInputRead=DWORD(WINAPI *)(DWORD,XINPUT_STATE *);
XInputRead xinput() {
    static const auto read=[]() -> XInputRead {
        auto module=LoadLibraryExW(L"xinput1_4.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return nullptr;
        // The extended ordinal also reports Guide on compatible providers.
        auto fn=GetProcAddress(module,MAKEINTRESOURCEA(100));
        if (!fn) fn=GetProcAddress(module,"XInputGetState");
        return reinterpret_cast<XInputRead>(fn);
    }();
    return read;
}

struct Winmm {
    decltype(&joyGetNumDevs) count{};
    decltype(&joyGetDevCapsW) caps{};
    decltype(&joyGetPosEx) position{};
};
const Winmm &winmm() {
    static const Winmm fns=[] {
        Winmm w;
        if (auto module=LoadLibraryExW(L"winmm.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            w.count=reinterpret_cast<decltype(w.count)>(GetProcAddress(module,"joyGetNumDevs"));
            w.caps=reinterpret_cast<decltype(w.caps)>(GetProcAddress(module,"joyGetDevCapsW"));
            w.position=reinterpret_cast<decltype(w.position)>(GetProcAddress(module,"joyGetPosEx"));
        }
        return w;
    }();
    return fns;
}

// DualShock 4 (both models and the wireless adapter), DualSense and
// DualSense Edge share one DirectInput button order. The DualShock 3
// differs and is left out.
bool sony_layout(WORD vendor,WORD product) {
    if (vendor!=0x054c) return false;
    for (WORD known:{0x05c4,0x09cc,0x0ba0,0x0ce6,0x0df2}) if (product==known) return true;
    return false;
}

// The system joystick driver reads without taking the controller from
// the game. Capabilities carry the USB vendor and product.
std::vector<Joystick> scan_joysticks() {
    std::vector<Joystick> found;
    const auto &w=winmm();
    if (!w.count || !w.caps || !w.position) return found;
    const UINT slots=w.count();
    for (UINT id=0;id<slots;++id) {
        JOYCAPSW caps{};
        if (w.caps(id,&caps,sizeof(caps))!=JOYERR_NOERROR) continue;
        const int family=sony_layout(caps.wMid,caps.wPid)?PlayStation:caps.wMid==0x057e && caps.wPid==0x2009?Switch:0;
        if (!family) continue;
        JOYINFOEX info{};
        info.dwSize=sizeof(info);
        info.dwFlags=JOY_RETURNBUTTONS;
        if (w.position(id,&info)==JOYERR_NOERROR) found.push_back({id,family});
    }
    return found;
}

// Caller holds s.lock. Triggers press past XInput's own threshold.
uint32_t xbox_buttons(State &s) {
    const auto read=xinput();
    if (!read) return 0;
    const auto tick=GetTickCount64();
    uint32_t buttons=0;
    for (DWORD i=0;i<XUSER_MAX_COUNT;++i) {
        if (tick<s.xinputRetry[i]) continue;
        XINPUT_STATE pad{};
        if (read(i,&pad)!=ERROR_SUCCESS) {s.xinputRetry[i]=tick+2000;continue;}
        const auto &g=pad.Gamepad;
        buttons|=g.wButtons;
        if (g.bLeftTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons|=1u<<XboxLeftTrigger;
        if (g.bRightTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons|=1u<<XboxRightTrigger;
    }
    return buttons;
}

// Caller holds s.lock. Index 0 is PlayStation, 1 is Switch.
void pad_states(State &s,std::array<uint32_t,2> &pads) {
    const auto read=winmm().position;
    if (!read) return;
    for (auto it=s.joysticks.begin();it!=s.joysticks.end();) {
        JOYINFOEX info{};
        info.dwSize=sizeof(info);
        info.dwFlags=JOY_RETURNBUTTONS|JOY_RETURNPOVCTS;
        // A detached controller is found again by the next scan.
        if (read(it->id,&info)!=JOYERR_NOERROR) {it=s.joysticks.erase(it);continue;}
        pads[it->family==Switch]|=pad_buttons(info.dwButtons,info.dwPOV);
        ++it;
    }
}

// Caller holds s.lock.
void skip_pulses(State &s) {
    for (int i=0;i<PulseCount;++i) s.seen[i]=s.pulses[i].load(std::memory_order_relaxed);
}

// Caller holds s.lock. Samples every watched input once.
void sample(State &s) {
    auto &latches=s.latches;
    const auto &codes=latches.watched();
    if (codes.empty()) return;
    const auto down=[](int key) {return (GetAsyncKeyState(key)&0x8000)!=0;};
    const auto mods=uint8_t((down(VK_SHIFT)?ModShift:0)|(down(VK_CONTROL)?ModControl:0)|(down(VK_MENU)?ModAlt:0));
    uint32_t xbox=0;
    std::array<uint32_t,2> pads{};
    bool xboxRead=false,padsRead=false;
    latches.next();
    for (int code:codes) {
        if (code<WheelUp) {
            latches.sample(code,down(code),mods);
        } else if (code<Xbox) {
            const int pulse=code-WheelUp;
            if (pulse>=PulseCount) continue;
            const bool held=code==NumpadEnter && s.enterDown.load(std::memory_order_relaxed);
            const auto total=s.pulses[pulse].load(std::memory_order_relaxed);
            // A press and release between two polls is one tap.
            if (total!=s.seen[pulse]) {
                s.seen[pulse]=total;
                if (latches[code].down) latches.sample(code,false,mods);
                latches.sample(code,true,mods);
            }
            latches.sample(code,held,mods);
        } else if (code<PlayStation) {
            if (!xboxRead) {xbox=xbox_buttons(s);xboxRead=true;}
            latches.sample(code,(xbox>>(code-Xbox)&1)!=0,mods);
        } else {
            if (!padsRead) {pad_states(s,pads);padsRead=true;}
            const bool sw=code>=Switch;
            latches.sample(code,(pads[sw]>>(code-(sw?Switch:PlayStation))&1)!=0,mods);
        }
    }
}

void scan(State &s) {
    const auto now=GetTickCount64();
    if (now<s.nextScan) return;
    s.nextScan=now+3000;
    auto found=scan_joysticks();
    std::lock_guard lock(s.lock);
    if (found!=s.lastScan) {
        int sony=0,nintendo=0;
        for (const auto &j:found) ++(j.family==Switch?nintendo:sony);
        s.notes+="Key input controllers playstation="+std::to_string(sony)+" switch="+std::to_string(nintendo)+"\n";
        s.lastScan=found;
    }
    s.joysticks=std::move(found);
}

bool focused_here() {
    DWORD owner=0;
    if (auto window=GetForegroundWindow()) GetWindowThreadProcessId(window,&owner);
    return owner==GetCurrentProcessId();
}

void poll(State &s) {
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if (!timer) timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
    for (;;) {
        if (!s.active.load(std::memory_order_relaxed)) {
            WaitForSingleObject(s.wake,INFINITE);
            continue;
        }
        const bool focused=focused_here();
        if (focused && s.pads.load(std::memory_order_relaxed)) scan(s);
        {
            std::lock_guard lock(s.lock);
            if (focused) sample(s);
            else {s.latches.release();skip_pulses(s);}
        }
        // The render thread resumes polling once the window has focus again.
        if (!focused) {s.active.store(false,std::memory_order_relaxed);continue;}
        LARGE_INTEGER due{};
        due.QuadPart=-PollInterval;
        if (timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,INFINITE);
        else Sleep(4);
    }
}

void count(Pulse pulse) {state().pulses[pulse].fetch_add(1,std::memory_order_relaxed);}
void wheel(int delta,bool horizontal) {
    if (!delta) return;
    if (horizontal) count(delta>0?PulseWheelRight:PulseWheelLeft);
    else count(delta>0?PulseWheelUp:PulseWheelDown);
}
void enter(bool down) {
    auto &s=state();
    if (!down) s.enterDown.store(false,std::memory_order_relaxed);
    else if (!s.enterDown.exchange(true,std::memory_order_relaxed)) count(PulseEnter);
}
void raw(LPARAM lp) {
    // A packet that does not fit is from a larger HID device.
    RAWINPUT input{};
    UINT size=sizeof(input);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp),RID_INPUT,&input,&size,sizeof(RAWINPUTHEADER))==UINT(-1)) return;
    if (input.header.dwType==RIM_TYPEMOUSE) {
        const auto flags=input.data.mouse.usButtonFlags;
        if (!(flags&(RI_MOUSE_WHEEL|RI_MOUSE_HWHEEL))) return;
        state().rawWheel.store(true,std::memory_order_relaxed);
        wheel(SHORT(input.data.mouse.usButtonData),(flags&RI_MOUSE_HWHEEL)!=0);
    } else if (input.header.dwType==RIM_TYPEKEYBOARD && input.data.keyboard.VKey==VK_RETURN &&
               (input.data.keyboard.Flags&RI_KEY_E0)) {
        state().rawEnter.store(true,std::memory_order_relaxed);
        enter(!(input.data.keyboard.Flags&RI_KEY_BREAK));
    }
}

// Runs on the window's thread for each message it removes from its queue.
LRESULT CALLBACK observe(int code,WPARAM wp,LPARAM lp) {
    if (code==HC_ACTION && wp==PM_REMOVE) {
        const auto &m=*reinterpret_cast<const MSG *>(lp);
        // Once raw packets report an input, its window messages are
        // ignored. Posted raw packets can overtake them in the queue.
        auto &s=state();
        switch (m.message) {
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            if (!s.rawWheel.load(std::memory_order_relaxed))
                wheel(GET_WHEEL_DELTA_WPARAM(m.wParam),m.message==WM_MOUSEHWHEEL);
            break;
        case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP:
            // Bit 24 marks the extended (numpad) Enter.
            if (m.wParam==VK_RETURN && (m.lParam>>24&1) && !s.rawEnter.load(std::memory_order_relaxed))
                enter(m.message==WM_KEYDOWN || m.message==WM_SYSKEYDOWN);
            break;
        case WM_INPUT:
            if (GET_RAWINPUT_CODE_WPARAM(m.wParam)==RIM_INPUT) raw(m.lParam);
            break;
        }
    }
    return CallNextHookEx(nullptr,code,wp,lp);
}

// The hook is local to the window's thread and only exists while a chord
// reads the wheel or numpad Enter.
void hook_messages(State &s,HWND window,std::ostream &log) {
    const DWORD thread=s.messages && window?GetWindowThreadProcessId(window,nullptr):0;
    if (thread==s.hookThread) return;
    if (s.hook) UnhookWindowsHookEx(s.hook);
    s.hook=nullptr;
    s.hookThread=thread;
    if (!thread) return;
    s.hook=SetWindowsHookExW(WH_GETMESSAGE,observe,nullptr,thread);
    if (!s.hook) log<<"Key input message hook unavailable error="<<GetLastError()<<std::endl;
}

void start(State &s,std::ostream &log) {
    s.started=true;
    s.wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    try {
        if (s.wake) {
            std::thread([&s] {poll(s);}).detach();
            return;
        }
    } catch (...) {}
    s.active.store(false);
    log<<"Key input polling unavailable, sampling once per frame"<<std::endl;
}
} // namespace

KeyFrame &sample_keys(HWND window,bool focused,const FrameworkKeys &shortcuts,std::ostream &log) {
    auto &s=state();
    auto &frame=s.frame;
    shortcuts.watch(frame);
    bool any=false;
    {
        std::lock_guard lock(s.lock);
        auto &latches=s.latches;
        if (latches.watch(frame,GetTickCount64())) {
            bool pads=false,messages=false;
            for (int code:latches.watched()) {
                pads|=code>=PlayStation;
                messages|=code>=WheelUp && code<Xbox;
            }
            s.pads.store(pads,std::memory_order_relaxed);
            s.messages=messages;
            skip_pulses(s);
        }
        any=!latches.watched().empty();
        if (focused) sample(s);
        else {latches.release();skip_pulses(s);}
        latches.consume(frame);
        if (!s.notes.empty()) {
            log<<s.notes<<std::flush;
            s.notes.clear();
        }
    }
    frame.focused=focused;
    if (focused || !s.messages) hook_messages(s,window,log);
    const bool run=focused && any;
    if (run && !s.started) start(s,log);
    if (s.wake && s.active.exchange(run,std::memory_order_relaxed)!=run && run) SetEvent(s.wake);
    return frame;
}

void reset_keys() {
    auto &s=state();
    std::lock_guard lock(s.lock);
    s.latches.release();
    s.frame.down.reset();
    s.frame.fresh.reset();
}
} // namespace ef::vk
