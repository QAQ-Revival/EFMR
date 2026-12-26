#include "gamepads.h"
#include "script/key_latch.h"
#include <Xinput.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <wrl/client.h>
#include <algorithm>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace ef::vk {
namespace {
using namespace ef::input;
using Microsoft::WRL::ComPtr;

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

uint32_t xbox_buttons(ULONGLONG (&retry)[XUSER_MAX_COUNT],ULONGLONG now) {
    const auto read=xinput();
    if (!read) return 0;
    uint32_t buttons=0;
    for (DWORD i=0;i<XUSER_MAX_COUNT;++i) {
        if (now<retry[i]) continue;
        XINPUT_STATE pad{};
        if (read(i,&pad)!=ERROR_SUCCESS) {retry[i]=now+2000;continue;}
        const auto &g=pad.Gamepad;
        buttons|=g.wButtons;
        if (g.bLeftTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons|=1u<<XboxLeftTrigger;
        if (g.bRightTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons|=1u<<XboxRightTrigger;
    }
    return buttons;
}

// Keep non-exclusive devices open by instance. The legacy WinMM joystick
// API can re-enumerate devices through dinput.dll even on a button read.
struct Joystick {
    GUID instance;
    int family;
    ComPtr<IDirectInputDevice8W> device;
};

struct Reader {
    ULONGLONG retry[XUSER_MAX_COUNT]{},nextScan{};
    HWND window{};
    ComPtr<IDirectInput8W> input;
    std::vector<Joystick> devices;
    bool unavailable{};

    bool open() {
        static const auto create=[] {
            auto library=LoadLibraryExW(L"dinput8.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            return library?reinterpret_cast<decltype(&DirectInput8Create)>(GetProcAddress(library,"DirectInput8Create")):nullptr;
        }();
        return create && SUCCEEDED(create(reinterpret_cast<HINSTANCE>(&__ImageBase),DIRECTINPUT_VERSION,
            IID_IDirectInput8W,reinterpret_cast<void **>(input.GetAddressOf()),nullptr));
    }
    static BOOL CALLBACK attach(const DIDEVICEINSTANCEW *info,void *context) {
        auto &s=*static_cast<Reader *>(context);
        const auto vendor=LOWORD(info->guidProduct.Data1),product=HIWORD(info->guidProduct.Data1);
        int family=0;
        if (vendor==0x054c) {
            // DualShock 4, wireless adapter, DualSense and DualSense Edge.
            for (WORD known:{0x05c4,0x09cc,0x0ba0,0x0ce6,0x0df2}) if (product==known) family=PlayStation;
        } else if (vendor==0x057e && product==0x2009) family=Switch;
        if (!family) return DIENUM_CONTINUE;
        for (const auto &j:s.devices) if (j.instance==info->guidInstance) return DIENUM_CONTINUE;
        ComPtr<IDirectInputDevice8W> device;
        if (SUCCEEDED(s.input->CreateDevice(info->guidInstance,&device,nullptr)) &&
            SUCCEEDED(device->SetDataFormat(&c_dfDIJoystick2)) &&
            SUCCEEDED(device->SetCooperativeLevel(s.window,DISCL_FOREGROUND|DISCL_NONEXCLUSIVE)) &&
            SUCCEEDED(device->Acquire()))
            s.devices.push_back({info->guidInstance,family,std::move(device)});
        return DIENUM_CONTINUE;
    }
    void joysticks(HWND target,ULONGLONG now,PadReading &out) {
        if (window!=target) {
            devices.clear();
            window=target;
            nextScan=0;
        }
        if (!window) return;
        if (now>=nextScan) {
            nextScan=now+3000;
            unavailable=(!input && !open()) ||
                FAILED(input->EnumDevices(DI8DEVCLASS_GAMECTRL,attach,this,DIEDFL_ATTACHEDONLY));
        }
        out.status.unavailable=unavailable;
        std::erase_if(devices,[&](Joystick &j) {
            DIJOYSTATE2 state{};
            auto result=j.device->Poll();
            if (result==DIERR_INPUTLOST || result==DIERR_NOTACQUIRED) {
                if (FAILED(j.device->Acquire())) return true;
                result=j.device->Poll();
            }
            if (FAILED(result) || FAILED(j.device->GetDeviceState(sizeof(state),&state))) return true;
            uint32_t bits=0;
            for (int i=0;i<DpadUp;++i) if (state.rgbButtons[i]&0x80) bits|=1u<<i;
            const auto buttons=pad_buttons(bits,state.rgdwPOV[0]);
            if (j.family==PlayStation) {++out.status.sony;out.buttons.playstation|=buttons;}
            else {++out.status.nintendo;out.buttons.nintendo|=buttons;}
            return false;
        });
    }
};
}

PadReading read_gamepads(HWND window,PadWatch watch) {
    static thread_local Reader reader;
    PadReading out;
    const auto now=GetTickCount64();
    reader.joysticks(watch.direct?window:nullptr,now,out);
    if (window && watch.xbox) out.buttons.xbox=xbox_buttons(reader.retry,now);
    return out;
}
}
