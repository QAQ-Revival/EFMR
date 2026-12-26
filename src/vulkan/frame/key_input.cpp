#include "key_input.h"
#include "gamepads.h"
#include <atomic>
#include <mutex>
#include <ostream>
#include <thread>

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

struct State {
    std::mutex lock;
    // Guarded by lock.
    KeyLatches latches;
    std::array<uint32_t,PulseCount> seen{};
    bool active{};
    PadCache pads;
    PadStatus controllers;
    // Shared without the lock.
    std::atomic<bool> enterDown{},rawWheel{},rawEnter{};
    std::array<std::atomic<uint32_t>,PulseCount> pulses{};
    HANDLE wake{};
    // Render thread only.
    KeyFrame frame;
    bool started{},messages{};
    PadStatus logged;
    HHOOK hook{};
    DWORD hookThread{};
};
State &state() {static auto *s=new State;return *s;}

// Caller holds s.lock.
void skip_pulses(State &s) {
    for (int i=0;i<PulseCount;++i) s.seen[i]=s.pulses[i].load(std::memory_order_relaxed);
}

// Caller holds s.lock. Samples every watched input once.
void sample(State &s,ULONGLONG now) {
    auto &latches=s.latches;
    const auto &codes=latches.watched();
    if (codes.empty()) return;
    const auto down=[](int key) {return (GetAsyncKeyState(key)&0x8000)!=0;};
    const auto mods=uint8_t((down(VK_SHIFT)?ModShift:0)|(down(VK_CONTROL)?ModControl:0)|(down(VK_MENU)?ModAlt:0));
    const auto pads=s.pads.current(now);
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
        } else latches.sample(code,pads.down(code),mods);
    }
}

// Caller holds s.lock. Invalidate a read that may still be inside a driver.
void pause(State &s) {
    s.active=false;
    s.pads.reset();
    s.latches.release();
    skip_pulses(s);
}

HWND focused_window() {
    DWORD owner=0;
    auto window=GetForegroundWindow();
    if (window) GetWindowThreadProcessId(window,&owner);
    return owner==GetCurrentProcessId()?window:nullptr;
}

void poll(State &s) {
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if (!timer) timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
    for (;;) {
        PadWatch watch;
        uint64_t generation;
        bool active;
        {
            std::lock_guard lock(s.lock);
            active=s.active;
            watch=s.pads.watch;
            generation=s.pads.generation;
        }
        if (!active) {
            read_gamepads(nullptr,{});
            WaitForSingleObject(s.wake,INFINITE);
            continue;
        }
        // No driver call may hold the latch lock: Present consumes the
        // latches while holding the runtime's rendering lock.
        const auto window=focused_window();
        const auto reading=read_gamepads(window,watch);
        const bool focused=window && (!(watch.xbox || watch.direct) || focused_window()==window);
        {
            std::lock_guard lock(s.lock);
            const auto now=GetTickCount64();
            if (!s.pads.publish(generation,reading.buttons,now)) continue;
            if (!focused) {pause(s);continue;}
            s.controllers=reading.status;
            sample(s,now);
        }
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
    if (s.wake) {CloseHandle(s.wake);s.wake=nullptr;}
    log<<"Key input polling unavailable, controllers disabled, keyboard and mouse sampled per frame"<<std::endl;
}
} // namespace

KeyFrame &sample_keys(HWND window,bool focused,const FrameworkKeys &shortcuts,std::ostream &log) {
    auto &s=state();
    auto &frame=s.frame;
    shortcuts.watch(frame);
    bool wake=false;
    PadStatus controllers;
    {
        std::lock_guard lock(s.lock);
        const auto now=GetTickCount64();
        auto &latches=s.latches;
        if (latches.watch(frame,now)) {
            PadWatch watch;
            s.messages=false;
            for (int code:latches.watched()) {
                watch.xbox|=code>=Xbox && code<PlayStation;
                watch.direct|=code>=PlayStation;
                s.messages|=code>=WheelUp && code<Xbox;
            }
            s.pads.configure(watch);
            skip_pulses(s);
        }
        if (focused && !latches.watched().empty()) {
            wake=!s.active;
            s.active=true;
            sample(s,now);
        } else pause(s);
        latches.consume(frame);
        controllers=s.controllers;
    }
    if (controllers.sony!=s.logged.sony || controllers.nintendo!=s.logged.nintendo)
        log<<"Key input controllers playstation="<<controllers.sony<<" switch="<<controllers.nintendo<<std::endl;
    if (controllers.unavailable && !s.logged.unavailable) log<<"Key input DirectInput 8 unavailable"<<std::endl;
    s.logged=controllers;
    frame.focused=focused;
    if (focused || !s.messages) hook_messages(s,window,log);
    if (wake) {
        if (!s.started) start(s,log);
        if (s.wake) SetEvent(s.wake);
    }
    return frame;
}

void reset_keys() {
    auto &s=state();
    std::lock_guard lock(s.lock);
    pause(s);
    s.frame.down.reset();
    s.frame.fresh.reset();
}
} // namespace ef::vk
