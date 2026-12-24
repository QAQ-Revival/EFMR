// Loaded into the stand-in game by EFMRLoader. Its presence is the result.
// Like 3DMigoto it stays out of every other program a desktop-wide hook would
// bring it into, and stays in the game once the hook is gone.
#include <windows.h>
#include <cwchar>
#include <iterator>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    wchar_t image[32768]{}, own[32768]{};
    GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    const auto name = wcsrchr(image, L'\\');
    if (!name) return FALSE;
    if (!_wcsicmp(name + 1, L"EFMRLoader.exe")) return TRUE;
    if (_wcsnicmp(name + 1, L"loader_", 7)) return FALSE;
    GetModuleFileNameW(instance, own, static_cast<DWORD>(std::size(own)));
    return LoadLibraryW(own) != nullptr;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK CBTProc(int code, WPARAM first, LPARAM second) {
    return CallNextHookEx(nullptr, code, first, second);
}
