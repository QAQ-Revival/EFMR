#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "frame.h"
#include "menu_input.h"
#include "uid/service.h"
#include "game/lod_lock.h"
#include "game/camera.h"
#include "script/virtual_key.h"
#include <Xinput.h>
#include <algorithm>
#include <cstring>

namespace ef::vk {
// Sample only the game's own bound controls, once per game frame.
static WORD gamepad_buttons() {
    // The extended ordinal also reports Guide on compatible XInput
    // providers. Ordinary XInput still supplies the d-pad and thumb keys.
    static const auto state=[]() -> decltype(&XInputGetState) {
        auto module=LoadLibraryExW(L"xinput1_4.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return nullptr;
        auto fn=GetProcAddress(module,MAKEINTRESOURCEA(100));
        if (!fn) fn=GetProcAddress(module,"XInputGetState");
        return reinterpret_cast<decltype(&XInputGetState)>(fn);
    }();
    if (!state) return 0;
    static ULONGLONG retry[XUSER_MAX_COUNT]{};
    const auto tick=GetTickCount64();
    WORD buttons=0;
    for (DWORD i=0;i<XUSER_MAX_COUNT;++i) {
        if (tick<retry[i]) continue;
        XINPUT_STATE sample{};
        if (state(i,&sample)==ERROR_SUCCESS) buttons|=sample.Gamepad.wButtons;
        else retry[i]=tick+2000;
    }
    return buttons;
}
static WORD gamepad_mask(std::string_view key) {
    static const std::map<std::string_view,WORD> buttons={
        {"xb_dpad_up",XINPUT_GAMEPAD_DPAD_UP},{"xb_dpad_down",XINPUT_GAMEPAD_DPAD_DOWN},
        {"xb_dpad_left",XINPUT_GAMEPAD_DPAD_LEFT},{"xb_dpad_right",XINPUT_GAMEPAD_DPAD_RIGHT},
        {"xb_left_thumb",XINPUT_GAMEPAD_LEFT_THUMB},{"xb_right_thumb",XINPUT_GAMEPAD_RIGHT_THUMB},
        {"xb_left_shoulder",XINPUT_GAMEPAD_LEFT_SHOULDER},{"xb_right_shoulder",XINPUT_GAMEPAD_RIGHT_SHOULDER},
        {"xb_a",XINPUT_GAMEPAD_A},{"xb_b",XINPUT_GAMEPAD_B},{"xb_x",XINPUT_GAMEPAD_X},{"xb_y",XINPUT_GAMEPAD_Y},
        {"xb_start",XINPUT_GAMEPAD_START},{"xb_back",XINPUT_GAMEPAD_BACK},{"xb_guide",0x0400}
    };
    auto it=buttons.find(key);
    return it==buttons.end()?0:it->second;
}
void sample_menu_key(uint64_t now) {
    if (now-rt->lastKeySample<4) return;
    rt->lastKeySample=now;
    DWORD owner=0;
    if (auto window=GetForegroundWindow()) GetWindowThreadProcessId(window,&owner);
    rt->transitions.focus(owner==GetCurrentProcessId());
    if (owner!=GetCurrentProcessId()) {rt->slash={};return;}
    rt->slash.sample((GetAsyncKeyState(VK_OEM_2)&0x8000)!=0);
}
static void present_scripts() {
    auto hwnd=GetForegroundWindow();
    DWORD owner=0;
    if (hwnd) GetWindowThreadProcessId(hwnd,&owner);
    const bool focused=owner==GetCurrentProcessId();
    if (focused) {
        uid::on_frame();
        lod::on_frame();
        camera::on_frame();
    }
    const auto now=std::chrono::steady_clock::now();
    ef::Frame f;
    f.focused=focused;
    f.time=std::chrono::duration<float>(now-rt->started).count();
    if (focused) {
        RECT rect{}; POINT p{};
        if (GetClientRect(hwnd,&rect) && rect.right>0 && rect.bottom>0) {
            rt->windowW=rect.right;rt->windowH=rect.bottom;
            if (GetCursorPos(&p) && ScreenToClient(hwnd,&p)) {
                f.cursorX=float(p.x)/rect.right;f.cursorY=float(p.y)/rect.bottom;
            }
        }
        f.dpi=float(GetDpiForWindow(hwnd));
    }
    f.width=rt->windowW; f.height=rt->windowH;
    std::array<signed char,256> sampled{};
    if (!focused) rt->slash={};
    else rt->slash.sample((GetAsyncKeyState(VK_OEM_2)&0x8000)!=0);
    const bool menuEdge=rt->slash.pending;
    sampled[VK_OEM_2]=rt->slash.consume()?1:-1;
    std::optional<WORD> gamepad;
    auto pressed=[&](int k) {
        if (!focused || k<=0 || k>255) return false;
        if (!sampled[k]) sampled[k]=(GetAsyncKeyState(k)&0x8000)?1:-1;
        return sampled[k]>0;
    };
    f.pressed=[&](std::string_view chord) {
        while(!chord.empty()) {
            auto end=chord.find_first_of(" \t");
            auto name=chord.substr(0,end);
            if (name.starts_with("xb_")) {
                if (!focused) return false;
                if (!gamepad) gamepad=gamepad_buttons();
                if (!(*gamepad&gamepad_mask(name))) return false;
            } else if (name=="no_modifiers") {
                if (pressed(VK_SHIFT) || pressed(VK_CONTROL) || pressed(VK_MENU)) return false;
            } else if (!name.empty()) {
                bool inverse=name.starts_with("no_");
                if (inverse) name.remove_prefix(3);
                auto key=virtual_key(name);
                if (!key || pressed(key)==inverse) return false;
            }
            if (end==chord.npos) break;
            chord.remove_prefix(end+1);
        }
        return true;
    };
    const bool reload=pressed(VK_F10);
    if (rt->hunting.enabled()) {
        const bool control=focused && pressed(VK_CONTROL);
        rt->hunting.advance(rt->frame-1,rt->log,focused,control && pressed(VK_F8),control && pressed(VK_F9));
    }
    reload_scripts(reload);
    uid::sample_hud(f);
    rt->mods.sample(f,rt->log);
    // Hidden mods keep running and saving, but their keys and menus see no
    // input, so nothing changes out of sight. Held keys release as on focus loss.
    const bool hidden=rt->mods.hidden();
    if (hidden) f.pressed=[](std::string_view) {return false;};
    const auto before=rt->scripts.stats().keyActivations;
    rt->scripts.present(f);
    static std::vector<menu::Rect> widgets;
    widgets.clear();
    for (const auto &item:rt->scripts.overlay())
        if (item.widget) widgets.push_back({item.params[0],item.params[1],item.params[2],item.params[3]});
    filter_menu_input(focused && !hidden?hwnd:nullptr,widgets,rt->log);
    if (menuEdge) {
        rt->log<<"Menu shortcut frame="<<rt->frame<<" accepted="<<rt->scripts.stats().keyActivations-before<<std::endl;
        rt->traceMenu=3;
    }
    if (rt->traceMenu) {
        --rt->traceMenu;
        rt->log<<"Menu frame="<<rt->frame<<" items="<<rt->scripts.overlay().size()
               <<" owner="<<rt->scripts.value("$\\local\\modularmenufocus\\owner")<<std::endl;
    }
    rt->activity.publish(rt->scripts,f.time);
    if (now-rt->saved>std::chrono::seconds(2)) {
        rt->scripts.persist(rt->base/"efmr-user.ini");
        rt->saved=now;
    }
}

void end_frame(char boundary) {
    rt->watchDepthCopy.store(false,std::memory_order_relaxed);
    const auto now=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto last=rt->frameTimes.last;
    rt->metrics.finish_pipelines(rt->frame,last && now>last?now-last:0);
    rt->frameTimes.note(now);
    if (rt->metrics.sampleStart && rt->frame==rt->metrics.sampleStart+1) {
        for (const auto &[key,n]:rt->metrics.samples)
            rt->log<<"passes "<<rt->metrics.sampleStart<<" "<<n[0]<<"/"<<n[1]<<" "<<key<<'\n';
        rt->metrics.samples.clear();
        rt->metrics.sampleStart=0;
        rt->log.flush();
    }
    const bool capture=rt->transitions.finish(rt->frame,boundary,[](const auto &s) {
        rt->log<<"transition frame="<<s.frame<<" by="<<s.boundary<<" focus="<<s.focus
               <<" focusChanged="<<s.focusChange<<" multi="<<s.multi<<" rateChanged="<<s.rateChange
               <<" presents="<<s.presents<<" during="<<s.during<<" batches="<<s.batches
               <<" signalled="<<s.signals<<" paired="<<s.paired<<" unmatched="<<s.unpaired
               <<" mismatches="<<s.mismatches<<" example="<<std::hex<<s.example<<std::dec<<'\n';
    });
    if (rt->uiProbe.enabled()) rt->uiProbe.end_frame(rt->frame,rt->log);
    ++rt->frame;
    if (capture && !rt->metrics.sampleStart) rt->metrics.sampleStart=rt->frame;
    rt->meshes.expire(rt->frame);
    rt->uploads.expire(rt->frame,rt->budget.limit && rt->budget.usage>=rt->budget.limit-rt->budget.limit/10);
    rt->kernels.advance_images(GetTickCount64());
    Timing::Measure timer{rt->metrics.uiCost};
    try { present_scripts(); } catch (...) { rt->log<<"Frame scripts failed"<<std::endl; }
    // Non-indexed draws read this without the guard. The gate follows one frame late.
    rt->scaledVertices.store(rt->watchScaledCommands && rt->scripts.follow_active(),std::memory_order_relaxed);
}
void onSetLatencyMarkerNV(PFN_vkSetLatencyMarkerNV next,VkDevice device,VkSwapchainKHR swapchain,const VkSetLatencyMarkerInfoNV *info) {
    next(device,swapchain,info);
    if (device==active.load() && info && info->marker==VK_LATENCY_MARKER_PRESENT_START_NV) {
        std::unique_lock lock(rt->guard);
        if (rt->clock.marker(info->presentID,GetTickCount64())) end_frame('R');
    }
}
} // namespace ef::vk
