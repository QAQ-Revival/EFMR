#include "crash_upload.h"
#include "script/options.h"
#include <MinHook.h>
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <ostream>
#include <thread>
#include <utility>
#include <vector>

namespace ef::crash_upload {
namespace {
constexpr ULONG kDllLoaded = 1;
constexpr ULONG kDllUnloaded = 2;
constexpr int kWsaHostNotFound = 11001;
constexpr int kWsaConnRefused = 10061;
constexpr int kSocketError = -1;
constexpr WORD kOrdinalConnect = 4;
constexpr WORD kOrdinalGetHostByName = 52;

struct UnicodeString {
    USHORT length;
    USHORT maximumLength;
    PWSTR buffer;
};
struct DllNotificationData {
    ULONG flags;
    const UnicodeString *fullName;
    const UnicodeString *baseName;
    PVOID dllBase;
    ULONG sizeOfImage;
};
using DllNotificationFn = VOID (CALLBACK *)(ULONG reason, const DllNotificationData *data, PVOID context);
using RegisterDllNotificationFn = LONG (NTAPI *)(ULONG flags, DllNotificationFn callback, PVOID context, PVOID *cookie);

using SetUploadEnableFn = void (*)(bool);
using GetAddrInfoAFn = int (WINAPI *)(const char *node, const char *service, const void *hints, void **res);
using GetAddrInfoWFn = int (WINAPI *)(const wchar_t *node, const wchar_t *service, const void *hints, void **res);
using ConnectFn = int (WINAPI *)(uintptr_t s, const void *name, int namelen);
using WsaConnectFn = int (WINAPI *)(uintptr_t s, const void *name, int namelen, void *callerData, void *calleeData,
                                    void *sqos, void *gqos);
using GetHostByNameFn = void *(WINAPI *)(const char *name);

enum class State { Off, Waiting, Active, Unavailable };
constexpr const char *labels[] = {"off", "waiting for CrashSight", "active", "unavailable"};

struct Guard {
    std::atomic<bool> started{};
    std::atomic<bool> wanted{true};
    std::atomic<bool> moduleSeen{};
    std::atomic<bool> hooksInstalled{};
    std::atomic<bool> uploadDisabled{};
    std::atomic<bool> gameUploadWanted{true};
    std::atomic<HMODULE> module{};
    std::atomic<uint32_t> iatState{}; // 0 = idle, 1 = patching, 2 = done
    std::atomic<unsigned> iatPatches{};
    std::atomic<unsigned> hooks{};
    std::atomic<State> state{State::Off};

    std::atomic<SetUploadEnableFn> setUploadEnable{};
    std::atomic<GetAddrInfoAFn> origGetAddrInfoA{};
    std::atomic<GetAddrInfoWFn> origGetAddrInfoW{};
    std::atomic<ConnectFn> origConnect{};
    std::atomic<WsaConnectFn> origWsaConnect{};
    std::atomic<GetHostByNameFn> origGetHostByName{};

    std::atomic<uint64_t> droppedReports{};
    std::atomic<uint64_t> blockedDns{};
    std::atomic<uint64_t> blockedConnects{};
    std::atomic<uint64_t> forcedUploadFlags{};

    HANDLE wakeEvent{};
    PVOID notificationCookie{};
    std::mutex stateMutex;

    // Render thread only.
    struct Snapshot {
        State state = State::Off;
        bool wanted{};
        bool uploadDisabled{};
        unsigned hooks{};
        unsigned iatPatches{};
        uint64_t dropped{};
        uint64_t dns{};
        uint64_t connects{};
        uint64_t flags{};
        bool operator==(const Snapshot &) const = default;
    } reported;
};

// The loader pins the runtime for the process lifetime: never destroyed.
Guard &guard() {
    static auto *instance = new Guard;
    return *instance;
}

bool ascii_eq(const char *a, const char *b) noexcept {
    while (*a && *b && *a == *b) ++a, ++b;
    return *a == 0 && *b == 0;
}

bool ascii_ieq(const char *a, const char *b) noexcept {
    auto lower = [](unsigned char c) -> unsigned char {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
    };
    while (*a && *b && lower(static_cast<unsigned char>(*a)) == lower(static_cast<unsigned char>(*b))) ++a, ++b;
    return *a == 0 && *b == 0;
}

bool wide_ieq(const wchar_t *text, size_t count, const wchar_t *expected) noexcept {
    auto lower = [](wchar_t c) -> wchar_t { return (c >= L'A' && c <= L'Z') ? wchar_t(c + 32) : c; };
    size_t i = 0;
    for (; i < count && expected[i]; ++i) {
        if (lower(text[i]) != lower(expected[i])) return false;
    }
    return i == count && expected[i] == 0;
}

bool is_crashsight_name(const UnicodeString *name) noexcept {
    if (!name || !name->buffer || (name->length % sizeof(wchar_t)) != 0) return false;
    return wide_ieq(name->buffer, name->length / sizeof(wchar_t), L"CrashSight64.dll");
}

bool invoke_set_upload_enable(SetUploadEnableFn fn, bool value) noexcept {
    if (!fn) return false;
    __try {
        fn(value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void sync_upload_flag(Guard &s) noexcept {
    const auto fn = s.setUploadEnable.load(std::memory_order_acquire);
    if (!fn) return;
    if (s.wanted.load(std::memory_order_acquire)) {
        if (invoke_set_upload_enable(fn, false)) s.uploadDisabled.store(true, std::memory_order_release);
    } else {
        const bool desired = s.gameUploadWanted.load(std::memory_order_relaxed);
        if (invoke_set_upload_enable(fn, desired)) s.uploadDisabled.store(!desired, std::memory_order_release);
    }
}

// Layer 1 detours: scoped exclusively to CrashSight64.dll's own WS2_32 IAT.
int WINAPI detour_getaddrinfo(const char *node, const char *service, const void *hints, void **res) {
    auto &s = guard();
    if (s.wanted.load(std::memory_order_relaxed)) {
        if (res) *res = nullptr;
        s.blockedDns.fetch_add(1, std::memory_order_relaxed);
        return kWsaHostNotFound;
    }
    const auto fn = s.origGetAddrInfoA.load(std::memory_order_acquire);
    return fn ? fn(node, service, hints, res) : kWsaHostNotFound;
}

int WINAPI detour_getaddrinfow(const wchar_t *node, const wchar_t *service, const void *hints, void **res) {
    auto &s = guard();
    if (s.wanted.load(std::memory_order_relaxed)) {
        if (res) *res = nullptr;
        s.blockedDns.fetch_add(1, std::memory_order_relaxed);
        return kWsaHostNotFound;
    }
    const auto fn = s.origGetAddrInfoW.load(std::memory_order_acquire);
    return fn ? fn(node, service, hints, res) : kWsaHostNotFound;
}

int WINAPI detour_connect(uintptr_t sock, const void *name, int namelen) {
    auto &s = guard();
    if (s.wanted.load(std::memory_order_relaxed)) {
        s.blockedConnects.fetch_add(1, std::memory_order_relaxed);
        SetLastError(kWsaConnRefused);
        return kSocketError;
    }
    const auto fn = s.origConnect.load(std::memory_order_acquire);
    if (!fn) {
        SetLastError(kWsaConnRefused);
        return kSocketError;
    }
    return fn(sock, name, namelen);
}

int WINAPI detour_wsa_connect(uintptr_t sock, const void *name, int namelen, void *callerData, void *calleeData,
                              void *sqos, void *gqos) {
    auto &s = guard();
    if (s.wanted.load(std::memory_order_relaxed)) {
        s.blockedConnects.fetch_add(1, std::memory_order_relaxed);
        SetLastError(kWsaConnRefused);
        return kSocketError;
    }
    const auto fn = s.origWsaConnect.load(std::memory_order_acquire);
    if (!fn) {
        SetLastError(kWsaConnRefused);
        return kSocketError;
    }
    return fn(sock, name, namelen, callerData, calleeData, sqos, gqos);
}

void *WINAPI detour_gethostbyname(const char *name) {
    auto &s = guard();
    if (s.wanted.load(std::memory_order_relaxed)) {
        s.blockedDns.fetch_add(1, std::memory_order_relaxed);
        SetLastError(kWsaHostNotFound);
        return nullptr;
    }
    const auto fn = s.origGetHostByName.load(std::memory_order_acquire);
    if (!fn) {
        SetLastError(kWsaHostNotFound);
        return nullptr;
    }
    return fn(name);
}

// Lock-free, loader-lock-safe IAT patching limited to CrashSight64.dll's own
// WS2_32.dll import entries.
template<class Fn>
bool replace_iat_slot(void **slot, std::atomic<Fn> &original, Fn replacement) noexcept {
    void *current = *slot;
    if (!current || current == reinterpret_cast<void *>(replacement)) return false;
    Fn expected{};
    original.compare_exchange_strong(expected, reinterpret_cast<Fn>(current), std::memory_order_acq_rel);
    DWORD oldProtect{};
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &oldProtect)) return false;
    InterlockedExchangePointer(slot, reinterpret_cast<void *>(replacement));
    DWORD ignored{};
    VirtualProtect(slot, sizeof(void *), oldProtect, &ignored);
    return true;
}

void patch_ws2_iat(Guard &s, HMODULE module) noexcept {
    if (!module) return;
    uint32_t expected = 0;
    if (!s.iatState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    unsigned patched = 0;
    const auto *base = reinterpret_cast<const uint8_t *>(module);
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew >= int32_t(sizeof(IMAGE_DOS_HEADER)) &&
        dos->e_lfanew < 0x10000) {
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            const uint32_t imageSize = nt->OptionalHeader.SizeOfImage;
            const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (dir.VirtualAddress && dir.VirtualAddress + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= imageSize) {
                const auto *desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress);
                const auto *limit = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(
                    base + (dir.VirtualAddress + dir.Size <= imageSize ? dir.VirtualAddress + dir.Size : imageSize));
                for (; desc + 1 <= limit && (desc->Name || desc->FirstThunk); ++desc) {
                    if (!desc->Name || desc->Name >= imageSize || !desc->OriginalFirstThunk || !desc->FirstThunk)
                        continue;
                    if (desc->OriginalFirstThunk + sizeof(IMAGE_THUNK_DATA64) > imageSize ||
                        desc->FirstThunk + sizeof(IMAGE_THUNK_DATA64) > imageSize)
                        continue;
                    const auto *dllName = reinterpret_cast<const char *>(base + desc->Name);
                    if (!ascii_ieq(dllName, "ws2_32.dll")) continue;
                    const auto *orig = reinterpret_cast<const IMAGE_THUNK_DATA64 *>(base + desc->OriginalFirstThunk);
                    auto *iat = reinterpret_cast<IMAGE_THUNK_DATA64 *>(const_cast<uint8_t *>(base) + desc->FirstThunk);
                    const size_t maxEntries = (imageSize - (desc->OriginalFirstThunk > desc->FirstThunk
                                                                ? desc->OriginalFirstThunk
                                                                : desc->FirstThunk)) /
                                              sizeof(IMAGE_THUNK_DATA64);
                    for (size_t i = 0; i < maxEntries && orig[i].u1.AddressOfData; ++i) {
                        auto *slot = reinterpret_cast<void **>(&iat[i].u1.Function);
                        if (IMAGE_SNAP_BY_ORDINAL64(orig[i].u1.Ordinal)) {
                            const WORD ord = IMAGE_ORDINAL64(orig[i].u1.Ordinal);
                            if (ord == kOrdinalConnect)
                                patched += replace_iat_slot(slot, s.origConnect, &detour_connect);
                            else if (ord == kOrdinalGetHostByName)
                                patched += replace_iat_slot(slot, s.origGetHostByName, &detour_gethostbyname);
                        } else {
                            const uint64_t rva = orig[i].u1.AddressOfData;
                            if (rva + 2 >= imageSize) continue;
                            const auto *fn = reinterpret_cast<const char *>(base + rva + 2);
                            if (ascii_eq(fn, "getaddrinfo"))
                                patched += replace_iat_slot(slot, s.origGetAddrInfoA, &detour_getaddrinfo);
                            else if (ascii_eq(fn, "GetAddrInfoW"))
                                patched += replace_iat_slot(slot, s.origGetAddrInfoW, &detour_getaddrinfow);
                            else if (ascii_eq(fn, "connect"))
                                patched += replace_iat_slot(slot, s.origConnect, &detour_connect);
                            else if (ascii_eq(fn, "WSAConnect"))
                                patched += replace_iat_slot(slot, s.origWsaConnect, &detour_wsa_connect);
                            else if (ascii_eq(fn, "gethostbyname"))
                                patched += replace_iat_slot(slot, s.origGetHostByName, &detour_gethostbyname);
                        }
                    }
                }
            }
        }
    }
    s.iatPatches.store(patched, std::memory_order_release);
    s.iatState.store(2, std::memory_order_release);
}

// Layer 2 detours: drop all CrashSight report/upload exports while enabled,
// preserving the exact argument count on pass-through when disabled.
template<size_t Index, typename... Args>
struct DropHook {
    using Fn = void (*)(Args...);
    static inline std::atomic<Fn> next{};
    static void detour(Args... args) {
        auto &s = guard();
        if (s.wanted.load(std::memory_order_relaxed)) {
            s.droppedReports.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (const auto fn = next.load(std::memory_order_acquire)) fn(args...);
    }
};

using U = uintptr_t;
using DropReportException = DropHook<0, U, U, U, U, U, U, U>;
using DropCsReportException = DropHook<1, U, U, U, U, U, U, U>;
using DropCsReportExceptionW = DropHook<2, U, U, U, U, U, U, U>;
using DropCsReportStuck = DropHook<3, U, U, U, U, U, U, U, U>;
using DropCsPostLogStatics = DropHook<4, U, U>;
using DropCsReportCrash = DropHook<5>;
using DropLegacyReportCrash = DropHook<6>;
using DropCsReportCrashExp = DropHook<7, U>;
using DropCsReportCustomCrashExp = DropHook<8, U, U>;
using DropCsReportDump = DropHook<9, U, U>;
using DropCsReportDumpW = DropHook<10, U, U>;
using DropCsUploadDump = DropHook<11, U, U>;
using DropLegacyUploadDump = DropHook<12, U, U>;
using DropCsUploadGuid = DropHook<13, U>;

// Layer 3 detour: intercept CS_SetCrashUploadEnable so the game cannot re-enable
// native crash upload while blocking is active.
void detour_set_upload_enable(bool enable) {
    auto &s = guard();
    s.gameUploadWanted.store(enable, std::memory_order_relaxed);
    const auto fn = s.setUploadEnable.load(std::memory_order_acquire);
    if (!fn) return;
    if (s.wanted.load(std::memory_order_relaxed)) {
        if (enable) s.forcedUploadFlags.fetch_add(1, std::memory_order_relaxed);
        invoke_set_upload_enable(fn, false);
        s.uploadDisabled.store(true, std::memory_order_release);
        return;
    }
    invoke_set_upload_enable(fn, enable);
    s.uploadDisabled.store(!enable, std::memory_order_release);
}

void install_exports(Guard &s) {
    if (s.hooksInstalled.load(std::memory_order_acquire) || !s.wanted.load(std::memory_order_acquire)) return;
    const auto mod = s.module.load(std::memory_order_acquire);
    if (!mod) return;
    // Pinning the module prevents it from unloading underneath our hooks, and
    // acquiring the loader lock inside GetModuleHandleExW also ensures that
    // CrashSight64.dll's DllMain has finished before we call its exports.
    HMODULE pinned{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(mod), &pinned) ||
        pinned != mod) {
        return;
    }
    patch_ws2_iat(s, mod);
    std::vector<std::pair<void *, void *>> created;
    std::vector<void *> enable;
    auto attach_addr = [&](void *target, void *detour, void **original) -> bool {
        if (!target) return false;
        for (const auto &[address, next] : created) {
            if (address == target) {
                *original = next;
                return false;
            }
        }
        void *next{};
        if (MH_CreateHook(target, detour, &next) != MH_OK) return false;
        *original = next;
        created.emplace_back(target, next);
        enable.push_back(target);
        return true;
    };
    auto hook_drop = [&]<class Hook>(const char *name) {
        auto *target = reinterpret_cast<void *>(GetProcAddress(mod, name));
        void *next{};
        if (attach_addr(target, reinterpret_cast<void *>(&Hook::detour), &next) || next)
            Hook::next.store(reinterpret_cast<typename Hook::Fn>(next), std::memory_order_release);
    };
    hook_drop.template operator()<DropReportException>("reportException");
    hook_drop.template operator()<DropCsReportException>("CS_ReportException");
    hook_drop.template operator()<DropCsReportExceptionW>("CS_ReportExceptionW");
    hook_drop.template operator()<DropCsReportStuck>("CS_ReportStuck");
    hook_drop.template operator()<DropCsPostLogStatics>("CS_PostLogStatics");
    hook_drop.template operator()<DropCsReportCrash>("CS_ReportCrash");
    hook_drop.template operator()<DropLegacyReportCrash>("CsReportCrash");
    hook_drop.template operator()<DropCsReportCrashExp>("CS_ReportCrashWithExpInfo");
    hook_drop.template operator()<DropCsReportCustomCrashExp>("CS_ReportCustomCrashWithExpInfo");
    hook_drop.template operator()<DropCsReportDump>("CS_ReportDump");
    hook_drop.template operator()<DropCsReportDumpW>("CS_ReportDumpW");
    hook_drop.template operator()<DropCsUploadDump>("CS_UploadGivenPathDump");
    hook_drop.template operator()<DropLegacyUploadDump>("UploadGivenPathDump");
    hook_drop.template operator()<DropCsUploadGuid>("CS_UploadCrashWithGuid");

    if (auto *target = reinterpret_cast<void *>(GetProcAddress(mod, "CS_SetCrashUploadEnable"))) {
        void *next{};
        if (attach_addr(target, reinterpret_cast<void *>(&detour_set_upload_enable), &next) || next)
            s.setUploadEnable.store(reinterpret_cast<SetUploadEnableFn>(next), std::memory_order_release);
    }

    unsigned enabled = 0;
    for (void *target : enable) enabled += MH_EnableHook(target) == MH_OK;
    {
        std::lock_guard lock(s.stateMutex);
        s.hooks.store(enabled, std::memory_order_release);
        sync_upload_flag(s);
        const bool active = enabled > 0 || s.iatPatches.load(std::memory_order_acquire) > 0 ||
                            s.uploadDisabled.load(std::memory_order_acquire);
        s.state.store(active ? State::Active : State::Unavailable, std::memory_order_release);
        // Publish hooksInstalled last so readers seeing ready also see uploadDisabled and state.
        s.hooksInstalled.store(true, std::memory_order_release);
    }
}

void worker_loop(Guard *s) {
    while (WaitForSingleObject(s->wakeEvent, INFINITE) == WAIT_OBJECT_0) {
        try {
            install_exports(*s);
        } catch (...) {
            s->state.store(State::Unavailable, std::memory_order_release);
        }
    }
}

VOID CALLBACK on_dll_notification(ULONG reason, const DllNotificationData *data, PVOID) {
    if (!data || !is_crashsight_name(data->baseName)) return;
    auto &s = guard();
    const auto mod = static_cast<HMODULE>(data->dllBase);
    if (reason == kDllLoaded && mod) {
        s.module.store(mod, std::memory_order_release);
        s.moduleSeen.store(true, std::memory_order_release);
        if (s.wanted.load(std::memory_order_acquire)) {
            patch_ws2_iat(s, mod);
            if (s.wakeEvent) SetEvent(s.wakeEvent);
        }
    } else if (reason == kDllUnloaded && mod && !s.hooksInstalled.load(std::memory_order_acquire)) {
        HMODULE expected = mod;
        if (s.module.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
            s.iatState.store(0, std::memory_order_release);
            s.iatPatches.store(0, std::memory_order_release);
        }
    }
}

void attach_if_loaded(Guard &s) {
    if (!s.wanted.load(std::memory_order_acquire)) return;
    auto mod = s.module.load(std::memory_order_acquire);
    if (!mod) {
        mod = GetModuleHandleW(L"CrashSight64.dll");
        if (mod) {
            s.module.store(mod, std::memory_order_release);
            s.moduleSeen.store(true, std::memory_order_release);
        }
    }
    if (!mod) return;
    patch_ws2_iat(s, mod);
    if (!s.hooksInstalled.load(std::memory_order_acquire) && s.wakeEvent) SetEvent(s.wakeEvent);
}
} // namespace

void start(const std::filesystem::path &base, std::ostream &log) {
    auto &s = guard();
    if (s.started.exchange(true, std::memory_order_acq_rel)) return;
    const auto options = read_options(base, {});
    const bool enabled = options.blockLogUpload;
    s.wanted.store(enabled, std::memory_order_release);
    s.state.store(enabled ? State::Waiting : State::Off, std::memory_order_release);
    s.wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (s.wakeEvent) {
        try {
            std::thread(worker_loop, &s).detach();
        } catch (...) {
            CloseHandle(s.wakeEvent);
            s.wakeEvent = nullptr;
        }
    }
    bool notifier = false;
    if (const auto ntdll = GetModuleHandleW(L"ntdll.dll")) {
        const auto reg =
            reinterpret_cast<RegisterDllNotificationFn>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
        if (reg && reg(0, &on_dll_notification, nullptr, &s.notificationCookie) == 0) notifier = true;
    }
    if (enabled) attach_if_loaded(s);
    log << "Crash upload block " << (enabled ? "enabled" : "disabled") << " notifier=" << notifier << std::endl;
}

void configure(bool enabled, std::ostream &log) {
    auto &s = guard();
    std::lock_guard lock(s.stateMutex);
    const bool previous = s.wanted.exchange(enabled, std::memory_order_acq_rel);
    if (previous != enabled) log << "Crash upload block " << (enabled ? "enabled" : "disabled") << '\n';
    if (s.hooksInstalled.load(std::memory_order_acquire)) {
        sync_upload_flag(s);
        return;
    }
    if (enabled) {
        if (s.state.load(std::memory_order_acquire) == State::Off)
            s.state.store(State::Waiting, std::memory_order_release);
        attach_if_loaded(s);
    } else if (s.state.load(std::memory_order_acquire) == State::Waiting) {
        s.state.store(State::Off, std::memory_order_release);
    }
}

void report(std::ostream &log) {
    auto &s = guard();
    const Guard::Snapshot now{
        s.state.load(std::memory_order_acquire),
        s.wanted.load(std::memory_order_relaxed),
        s.uploadDisabled.load(std::memory_order_relaxed),
        s.hooks.load(std::memory_order_relaxed),
        s.iatPatches.load(std::memory_order_relaxed),
        s.droppedReports.load(std::memory_order_relaxed),
        s.blockedDns.load(std::memory_order_relaxed),
        s.blockedConnects.load(std::memory_order_relaxed),
        s.forcedUploadFlags.load(std::memory_order_relaxed),
    };
    if (now == s.reported) return;
    s.reported = now;
    log << "Crash upload block " << labels[unsigned(now.state)] << (now.wanted ? "" : " (switched off)")
        << " hooks=" << now.hooks << " iat=" << now.iatPatches << " uploadFlag=" << (now.uploadDisabled ? "off" : "on")
        << " dropped=" << now.dropped << " dns=" << now.dns << " connect=" << now.connects
        << " forcedFlag=" << now.flags << std::endl;
}

Stats stats() noexcept {
    const auto &s = guard();
    const bool ready = s.hooksInstalled.load(std::memory_order_acquire);
    return {
        s.hooks.load(std::memory_order_acquire),
        s.iatPatches.load(std::memory_order_acquire),
        s.uploadDisabled.load(std::memory_order_acquire),
        s.moduleSeen.load(std::memory_order_acquire),
        ready,
        s.wanted.load(std::memory_order_acquire),
        s.droppedReports.load(std::memory_order_relaxed),
        s.blockedDns.load(std::memory_order_relaxed),
        s.blockedConnects.load(std::memory_order_relaxed),
        s.forcedUploadFlags.load(std::memory_order_relaxed),
    };
}
} // namespace ef::crash_upload
