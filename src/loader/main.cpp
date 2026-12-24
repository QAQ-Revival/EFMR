// Starts Endfield and loads efmr.dll into it with a remote LoadLibraryW.
// The manager reads loader-status.json beside the DLL to follow the launch.
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
struct Handle {
    HANDLE value;
    explicit Handle(HANDLE v) : value(v) {}
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    bool valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

std::wstring identity(const fs::path &path) {
    std::error_code failed;
    auto text = fs::weakly_canonical(path, failed).wstring();
    if (failed) text = path.wstring();
    if (text.rfind(L"\\\\?\\", 0) == 0) text.erase(0, 4);
    std::transform(text.begin(), text.end(), text.begin(), towlower);
    return text;
}

bool write_status(const fs::path &root, const std::string &request, const char *state, DWORD pid, DWORD error) {
    const auto target = root / "loader-status.json";
    const auto temporary = root / (".loader-status-" + std::to_string(GetCurrentProcessId()));
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << "{\"request\":\"" << request << "\",\"state\":\"" << state << "\",\"pid\":" << pid
            << ",\"error\":" << error << "}\n";
        if (!out.flush()) return false;
    }
    return MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

// Quoted as CommandLineToArgvW and the CRT split it again.
void append_argument(std::wstring &line, const std::wstring &value) {
    if (!line.empty()) line += L' ';
    if (!value.empty() && value.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        line += value;
        return;
    }
    line += L'"';
    for (auto it = value.begin();; ++it) {
        size_t slashes = 0;
        while (it != value.end() && *it == L'\\') ++it, ++slashes;
        if (it == value.end()) {
            line.append(slashes * 2, L'\\');
            break;
        }
        if (*it == L'"') line.append(slashes * 2 + 1, L'\\');
        else line.append(slashes, L'\\');
        line += *it;
    }
    line += L'"';
}

// 0 while the snapshot is unavailable or the module is absent.
uintptr_t module_base(DWORD pid, const fs::path &wanted, bool by_name) {
    // A list that changes while it is read fails this way and is to be read again. The game maps modules all through
    // its start, so taking it for "absent" would report a loaded runtime as missing.
    HANDLE taken;
    do taken = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    while (taken == INVALID_HANDLE_VALUE && GetLastError() == ERROR_BAD_LENGTH);
    Handle snapshot(taken);
    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    if (!snapshot.valid() || !Module32FirstW(snapshot.value, &module)) return 0;
    const auto name = wanted.filename().wstring();
    const auto path = by_name ? std::wstring() : identity(wanted);
    do {
        const bool match = by_name ? !_wcsicmp(module.szModule, name.c_str()) : identity(module.szExePath) == path;
        if (match) return reinterpret_cast<uintptr_t>(module.modBaseAddr);
    } while (Module32NextW(snapshot.value, &module));
    return 0;
}

DWORD inject(HANDLE process, DWORD pid, const fs::path &dll) {
    const auto kernel = GetModuleHandleW(L"kernel32.dll");
    const auto load = reinterpret_cast<uintptr_t>(GetProcAddress(kernel, "LoadLibraryW"));
    if (!kernel || !load) return GetLastError();
    // A new process lists its modules only after the loader has mapped them.
    uintptr_t base = 0;
    const auto start = GetTickCount64();
    while (!(base = module_base(pid, L"kernel32.dll", true))) {
        if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return ERROR_PROCESS_ABORTED;
        if (GetTickCount64() - start > 15000) return ERROR_TIMEOUT;
        Sleep(5);
    }
    const auto remote = reinterpret_cast<LPTHREAD_START_ROUTINE>(base + load - reinterpret_cast<uintptr_t>(kernel));
    const auto text = fs::path(dll).make_preferred().wstring();
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    const auto memory = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!memory) return GetLastError();
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, memory, text.c_str(), bytes, &written) || written != bytes) {
        const auto error = GetLastError();
        VirtualFreeEx(process, memory, 0, MEM_RELEASE);
        return error ? error : ERROR_WRITE_FAULT;
    }
    Handle thread(CreateRemoteThread(process, nullptr, 0, remote, memory, 0, nullptr));
    if (!thread.valid()) {
        const auto error = GetLastError();
        VirtualFreeEx(process, memory, 0, MEM_RELEASE);
        return error;
    }
    const auto waited = WaitForSingleObject(thread.value, 15000);
    // After a timeout the thread may still read the path.
    if (waited != WAIT_OBJECT_0) return waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    VirtualFreeEx(process, memory, 0, MEM_RELEASE);
    return module_base(pid, dll, false) ? ERROR_SUCCESS : ERROR_DLL_INIT_FAILED;
}

// A top-level window of the process that is shown and not minimised.
bool has_window(DWORD pid) {
    struct Search {
        DWORD pid;
        bool found;
    } search{pid, false};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto &wanted = *reinterpret_cast<Search *>(data);
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        wanted.found = owner == wanted.pid && IsWindowVisible(window) && !IsIconic(window);
        return !wanted.found;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// A game installed by the official launcher only starts with that launcher's
// Games.exe as parent. As in the XXMI Launcher, a suspended, hidden Games.exe
// stands in for it.
void stop_running(const fs::path &executable) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!snapshot.valid() || !Process32FirstW(snapshot.value, &entry)) return;
    const auto name = executable.filename().wstring();
    const auto path = identity(executable);
    do {
        if (_wcsicmp(entry.szExeFile, name.c_str())) continue;
        Handle process(OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
                                   entry.th32ProcessID));
        wchar_t image[32768];
        DWORD size = static_cast<DWORD>(std::size(image));
        if (!process.valid() || !QueryFullProcessImageNameW(process.value, 0, image, &size) || identity(image) != path)
            continue;
        if (TerminateProcess(process.value, 0)) WaitForSingleObject(process.value, 5000);
    } while (Process32NextW(snapshot.value, &entry));
}

struct Parent {
    PROCESS_INFORMATION info{};
    ~Parent() {
        if (!info.hProcess) return;
        TerminateProcess(info.hProcess, 0);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
};

DWORD start_game(const fs::path &game, const std::wstring &line, Parent *parent, PROCESS_INFORMATION &started) {
    auto command = line;
    const auto folder = game.parent_path();
    if (!parent) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        return CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(),
                              &startup, &started) ? ERROR_SUCCESS : GetLastError();
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    HANDLE owner = parent->info.hProcess;
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &owner, sizeof(owner), nullptr,
                                   nullptr)) error = GetLastError();
    if (!error) {
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = list;
        if (!CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                            nullptr, folder.c_str(), &startup.StartupInfo, &started)) error = GetLastError();
    }
    DeleteProcThreadAttributeList(list);
    return error;
}

// Started from Steam, this process carries Steam's overlay, which patches the
// kernel32!CreateProcessW stub to follow child processes. The stand-in is
// created through the KernelBase implementation behind that stub so that
// Steam never takes it for the game; the game itself still goes through
// kernel32 so the overlay follows it.
DWORD start_parent(const fs::path &launcher, Parent &parent) {
    stop_running(launcher);
    const auto create = reinterpret_cast<decltype(&CreateProcessW)>(
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CreateProcessW"));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    std::wstring command;
    append_argument(command, launcher.wstring());
    return create(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                  nullptr, launcher.parent_path().c_str(), &startup, &parent.info) ? ERROR_SUCCESS : GetLastError();
}

struct Options {
    fs::path game, dll, launcher;
    std::string request;
    std::vector<std::wstring> arguments;
    // Loaded after the runtime, in order. The game runs without one that fails.
    std::vector<fs::path> companions;
};

bool parse(int argc, wchar_t **argv, Options &options) {
    if (argc % 2 == 0) return false;
    for (int i = 1; i < argc; i += 2) {
        const std::wstring key = argv[i], value = argv[i + 1];
        if (key == L"--game") options.game = value;
        else if (key == L"--dll") options.dll = value;
        else if (key == L"--launch") options.launcher = value;
        else if (key == L"--arg") options.arguments.push_back(value);
        else if (key == L"--with") options.companions.emplace_back(value);
        else if (key == L"--request") {
            if (value.empty() || value.size() > 64 || value.find_first_not_of(L"0123456789abcdef-") != std::wstring::npos)
                return false;
            options.request.clear();
            for (const auto c : value) options.request += static_cast<char>(c);
        } else return false;
    }
    return !options.request.empty() && options.game.is_absolute() && options.dll.is_absolute() &&
           (options.launcher.empty() || options.launcher.is_absolute()) &&
           std::ranges::all_of(options.companions, [](const auto &dll) { return dll.is_absolute(); });
}

int run(const Options &options) {
    const auto root = options.dll.parent_path();
    if (!write_status(root, options.request, "starting", 0, 0)) return 1;
    const auto fail = [&](DWORD pid, DWORD error) {
        write_status(root, options.request, "error", pid, error);
        return 1;
    };
    std::error_code failed;
    if (!fs::is_regular_file(options.dll, failed)) return fail(0, ERROR_FILE_NOT_FOUND);
    std::wstring line;
    append_argument(line, options.game.wstring());
    for (const auto &argument : options.arguments) append_argument(line, argument);
    Parent parent;
    if (!options.launcher.empty())
        if (const auto error = start_parent(options.launcher, parent)) return fail(0, error);
    PROCESS_INFORMATION game{};
    if (const auto error = start_game(options.game, line, options.launcher.empty() ? nullptr : &parent, game))
        return fail(0, error);
    Handle process(game.hProcess), thread(game.hThread);
    if (const auto error = inject(process.value, game.dwProcessId, options.dll)) return fail(game.dwProcessId, error);
    DWORD companion = ERROR_SUCCESS;
    for (const auto &dll : options.companions) {
        const auto error = fs::is_regular_file(dll, failed) ? inject(process.value, game.dwProcessId, dll)
                                                            : static_cast<DWORD>(ERROR_FILE_NOT_FOUND);
        if (!companion) companion = error;
    }
    write_status(root, options.request, "loaded", game.dwProcessId, companion);
    // The game looks up its parent about a second after its window appears,
    // some 20 seconds into the start. The stand-in stays well past that.
    if (parent.info.hProcess) {
        while (!has_window(game.dwProcessId))
            if (WaitForSingleObject(process.value, 100) == WAIT_OBJECT_0) return 0;
        WaitForSingleObject(process.value, 30000);
    }
    return 0;
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return ERROR_INVALID_PARAMETER;
    Options options;
    const bool valid = parse(argc, argv, options);
    LocalFree(argv);
    if (!valid) return ERROR_INVALID_PARAMETER;
    try {
        return run(options);
    } catch (...) {
        write_status(options.dll.parent_path(), options.request, "error", 0, ERROR_GEN_FAILURE);
        return 1;
    }
}
