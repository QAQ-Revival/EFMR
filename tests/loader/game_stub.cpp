// Stands in for the game. The first argument names the report file, which
// lists the pid, the parent image, whether the probe arrived and all arguments.
// With --window among the arguments it shows a window before it reports, with
// --hooked before it looks for the probe. "--open <program> <report>" starts
// that program and ends, as the wrapper of some games does.
#include <windows.h>
#include <tlhelp32.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
std::string utf8(const std::wstring &text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring parent_image() {
    DWORD parent = 0;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (snapshot != INVALID_HANDLE_VALUE && Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == GetCurrentProcessId()) parent = entry.th32ParentProcessID;
        } while (Process32NextW(snapshot, &entry));
    }
    if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
    std::wstring result;
    if (const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent)) {
        wchar_t image[32768];
        DWORD size = static_cast<DWORD>(std::size(image));
        if (QueryFullProcessImageNameW(process, 0, image, &size)) result.assign(image, size);
        CloseHandle(process);
    }
    return result;
}
} // namespace

void show_window() {
    CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", nullptr, WS_POPUP | WS_VISIBLE, 0, 0, 1, 1,
                    nullptr, nullptr, nullptr, nullptr);
}

bool asked(int argc, wchar_t **argv, const wchar_t *flag) {
    for (int i = 2; i < argc; ++i) if (!wcscmp(argv[i], flag)) return true;
    return false;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 0;
    if (argc == 4 && !wcscmp(argv[1], L"--open")) {
        std::wstring line = L"\"" + std::wstring(argv[2]) + L"\" \"" + argv[3] + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION started{};
        return CreateProcessW(argv[2], line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &started) ? 0 : 1;
    }
    if (asked(argc, argv, L"--hooked")) show_window();
    const auto parent = parent_image();
    bool probe = false;
    for (int i = 0; i < 1000 && !(probe = GetModuleHandleW(L"loader_probe.dll") != nullptr); ++i) Sleep(10);
    if (asked(argc, argv, L"--window")) show_window();
    const std::filesystem::path report = argv[1];
    auto temporary = report;
    temporary += L".partial";
    {
        std::ofstream out(temporary, std::ios::binary);
        out << "pid=" << GetCurrentProcessId() << "\nparent=" << utf8(parent) << "\nprobe=" << probe << "\nfolder=" << utf8(std::filesystem::current_path().wstring()) << "\n";
        for (int i = 1; i < argc; ++i) out << "arg=" << utf8(argv[i]) << "\n";
    }
    MoveFileExW(temporary.c_str(), report.c_str(), MOVEFILE_REPLACE_EXISTING);
    // Without a window this waits like Sleep(INFINITE).
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    return 0;
}
