#include "menu_input.h"
#include "menu/pointer_gate.h"
#include <commctrl.h>
#include <atomic>
#include <mutex>
#include <optional>
#include <ostream>
#include <vector>

namespace ef::vk {
namespace {
constexpr UINT_PTR subclassId=0x45464d52; // "EFMR"

// Shared between Present and the window thread.
std::mutex regionLock;
std::vector<menu::Rect> region; // guarded by regionLock
std::atomic<HWND> target{};     // the window to filter, null when no widget is drawn
std::atomic<HWND> attached{};   // the window currently subclassed
std::atomic<bool> failed{};
std::atomic<DWORD> failure{};
std::atomic<unsigned> swallowed{},swallowedRaw{};
std::atomic<bool> padPointer{},mouseActivity{};

// Window thread only.
menu::PointerGate gate;

// Present only, under rt->guard.
HHOOK trampoline{};
HWND pending{},refused{},nudged{},logged{};

POINT client_point(HWND w,LPARAM lp,bool screen) {
    POINT p{short(LOWORD(lp)),short(HIWORD(lp))};
    if (screen) ScreenToClient(w,&p);
    return p;
}
bool on_menu(HWND w,POINT p) {
    RECT r{};
    if (!GetClientRect(w,&r) || r.right<=0 || r.bottom<=0) return false;
    const menu::Point at{float(p.x)/float(r.right),float(p.y)/float(r.bottom)};
    std::lock_guard lock(regionLock);
    return menu::covers(region,at);
}
menu::Buttons button_of(UINT msg,WPARAM wp,bool &down) {
    switch (msg) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: down=true; [[fallthrough]];
    case WM_LBUTTONUP: return 1;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: down=true; [[fallthrough]];
    case WM_RBUTTONUP: return 2;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: down=true; [[fallthrough]];
    case WM_MBUTTONUP: return 4;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: down=true; [[fallthrough]];
    case WM_XBUTTONUP: return GET_XBUTTON_WPARAM(wp)==XBUTTON2?16:8;
    default: return 0;
    }
}
void mouse_activity() {
    if (padPointer.exchange(false)) mouseActivity.store(true);
}
std::optional<menu::RawButtons> raw_mouse(LPARAM lp) {
    // A packet that does not fit is from a larger HID device, not a mouse.
    RAWINPUT input{};
    UINT size=sizeof(input);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp),RID_INPUT,&input,&size,sizeof(RAWINPUTHEADER))==UINT(-1) ||
        input.header.dwType!=RIM_TYPEMOUSE) return {};
    const auto &mouse=input.data.mouse;
    const auto buttons=menu::raw_buttons(mouse.usButtonFlags);
    if (buttons.down || buttons.wheel || (input.header.hDevice && !(mouse.usFlags&MOUSE_MOVE_ABSOLUTE) &&
        (mouse.lLastX || mouse.lLastY))) mouse_activity();
    return buttons;
}

LRESULT CALLBACK filter(HWND w,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR) {
    if (msg==WM_NCDESTROY) {
        RemoveWindowSubclass(w,filter,id);
        gate.reset();
        attached.store(nullptr);
        return DefSubclassProc(w,msg,wp,lp);
    }
    bool down=false;
    std::optional<LRESULT> result;
    if (msg==WM_KILLFOCUS || msg==WM_CANCELMODE) {
        gate.reset();
        padPointer.store(false);
    } else if (msg==WM_MOUSEMOVE && padPointer.load() && w==target.load()) {
        // A cursor warp during a UI rebuild is not a mouse gesture.
        // A game window need not subscribe to raw mouse packets.
        INPUT_MESSAGE_SOURCE source{};
        if (GetCurrentInputMessageSource(&source) && source.deviceType==IMDT_MOUSE && source.originId==IMO_HARDWARE)
            mouse_activity();
        else result=0;
    } else if (const auto bit=button_of(msg,wp,down)) {
        if (down) mouse_activity();
        if (gate.button(bit,down,on_menu(w,client_point(w,lp,false))))
            result=msg>=WM_XBUTTONDOWN && msg<=WM_XBUTTONDBLCLK?TRUE:0;
    } else if (msg==WM_MOUSEWHEEL || msg==WM_MOUSEHWHEEL) {
        mouse_activity();
        if (gate.wheel(on_menu(w,client_point(w,lp,true)))) result=0;
    } else if (msg==WM_INPUT && GET_RAWINPUT_CODE_WPARAM(wp)==RIM_INPUT) {
        // A swallowed packet still goes to DefWindowProc, which frees it.
        if (const auto b=raw_mouse(lp);
            b && gate.packet(*b,(b->down || b->wheel) && on_menu(w,client_point(w,LPARAM(GetMessagePos()),true)))) {
            result=DefWindowProcW(w,msg,wp,lp);
            ++swallowedRaw;
        }
    }
    if (result && msg!=WM_INPUT) ++swallowed;
    const auto value=result?*result:DefSubclassProc(w,msg,wp,lp);
    if (target.load()!=w && gate.idle()) {
        RemoveWindowSubclass(w,filter,id);
        attached.store(nullptr);
    }
    return value;
}

// Runs on the window's thread when it next retrieves a message.
LRESULT CALLBACK install(int code,WPARAM wp,LPARAM lp) {
    const auto w=target.load();
    if (code==HC_ACTION && w && !attached.load() && !failed.load() &&
        GetWindowThreadProcessId(w,nullptr)==GetCurrentThreadId()) {
        gate.reset();
        if (SetWindowSubclass(w,filter,subclassId,0)) attached.store(w);
        else {failure.store(GetLastError());failed.store(true);}
    }
    return CallNextHookEx(nullptr,code,wp,lp);
}
} // namespace

bool menu_mouse_activity() {return mouseActivity.exchange(false);}

void filter_menu_input(HWND window,std::span<const menu::Rect> widgets,bool gamepad,std::ostream &log) {
    const bool want=window && !widgets.empty() && window!=refused;
    padPointer.store(want && gamepad);
    {
        std::lock_guard lock(regionLock);
        if (want) region.assign(widgets.begin(),widgets.end());
        else region.clear();
    }
    target.store(want?window:nullptr);
    const auto current=attached.load();
    if (failed.exchange(false)) {
        refused=pending;
        log<<"Menu input filter unavailable subclass error="<<failure.load()<<std::endl;
    }
    // The hook only carries the subclass call onto the window's thread.
    if (trampoline && (current || !want || pending!=window)) {
        UnhookWindowsHookEx(trampoline);
        trampoline=nullptr;
    }
    if (want && !current && !trampoline) {
        trampoline=SetWindowsHookExW(WH_GETMESSAGE,install,nullptr,GetWindowThreadProcessId(window,nullptr));
        if (trampoline) {
            pending=window;
            PostMessageW(window,WM_NULL,0,0);
        } else {
            refused=window;
            log<<"Menu input filter unavailable hook error="<<GetLastError()<<std::endl;
        }
    }
    // The subclass removes itself on its next message once no press is held.
    if (current && current!=target.load()) {
        if (nudged!=current) PostMessageW(current,WM_NULL,0,0);
        nudged=current;
    } else {
        nudged=nullptr;
    }
    if (current!=logged) {
        if (current) log<<"Menu input filter attached"<<std::endl;
        else log<<"Menu input filter detached swallowed="<<swallowed.exchange(0)
                <<" raw="<<swallowedRaw.exchange(0)<<std::endl;
        logged=current;
    }
}
} // namespace ef::vk
