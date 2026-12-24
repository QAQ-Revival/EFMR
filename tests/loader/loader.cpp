// Runs EFMRLoader against stand-in programs: game, launcher parent and probe DLL.
// Arguments: EFMRLoader.exe, game stub, parent stub, probe DLL.
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <regex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

fs::path loader, game, parent, probe;

std::string utf8(const std::wstring &text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring wide(const std::string &text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring identity(const fs::path &path) {
    auto text = fs::weakly_canonical(path).wstring();
    std::transform(text.begin(), text.end(), text.begin(), towlower);
    return text;
}

std::string read(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool wait_for(const std::function<bool()> &done, int ms) {
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
         std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(std::chrono::milliseconds(20)))
        if (done()) return true;
    return done();
}

std::wstring quote(const std::wstring &value) {
    std::wstring out = L"\"";
    for (auto it = value.begin();; ++it) {
        size_t slashes = 0;
        while (it != value.end() && *it == L'\\') ++it, ++slashes;
        if (it == value.end()) { out.append(slashes * 2, L'\\'); break; }
        if (*it == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        out += *it;
    }
    return out + L"\"";
}

PROCESS_INFORMATION start(const std::vector<std::wstring> &arguments) {
    std::wstring line = quote(loader.wstring());
    for (const auto &argument : arguments) line += L" " + quote(argument);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(loader.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info))
        std::cerr << "cannot start loader: " << GetLastError() << "\n";
    return info;
}

// Exit code of a loader that has to finish on its own.
DWORD finish(PROCESS_INFORMATION info) {
    DWORD code = 0xffffffff;
    if (!info.hProcess) return code;
    if (WaitForSingleObject(info.hProcess, 30000) == WAIT_OBJECT_0) GetExitCodeProcess(info.hProcess, &code);
    else TerminateProcess(info.hProcess, 1);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return code;
}

// Visits every process of the image that has not ended.
void each(const fs::path &image, const std::function<void(HANDLE)> &visit) {
    const auto wanted = identity(image);
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    if (Process32FirstW(snapshot, &entry)) do {
        if (_wcsicmp(entry.szExeFile, image.filename().c_str())) continue;
        const auto process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
                                         entry.th32ProcessID);
        if (!process) continue;
        wchar_t name[32768];
        DWORD size = static_cast<DWORD>(std::size(name));
        if (QueryFullProcessImageNameW(process, 0, name, &size) && identity(name) == wanted &&
            WaitForSingleObject(process, 0) == WAIT_TIMEOUT) visit(process);
        CloseHandle(process);
    } while (Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);
}

void stop_all(const fs::path &image) {
    each(image, [](HANDLE process) { if (TerminateProcess(process, 1)) WaitForSingleObject(process, 5000); });
}

bool running(const fs::path &image) {
    bool found = false;
    each(image, [&](HANDLE) { found = true; });
    return found;
}

struct Status {
    std::string request, state;
    unsigned long pid = 0, error = 0;
};

bool status(const fs::path &dir, Status &out) {
    static const std::regex pattern(
        R"re(^\{"request":"([0-9a-f-]+)","state":"(\w+)","pid":(\d+),"error":(\d+)\}\n$)re");
    std::smatch match;
    const auto text = read(dir / "loader-status.json");
    if (!std::regex_match(text, match, pattern)) return false;
    out = {match[1], match[2], std::stoul(match[3]), std::stoul(match[4])};
    return true;
}

std::string field(const std::string &report, const std::string &key) {
    const auto at = report.find(key + "=");
    if (at == std::string::npos) return {};
    const auto end = report.find('\n', at);
    return report.substr(at + key.size() + 1, end - at - key.size() - 1);
}

bool loaded(unsigned long pid, const wchar_t *name) {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    bool found = false;
    if (Module32FirstW(snapshot, &module)) do found = found || !_wcsicmp(module.szModule, name);
    while (Module32NextW(snapshot, &module));
    CloseHandle(snapshot);
    return found;
}

fs::path workspace(const fs::path &root, const char *name) {
    const auto dir = root / name;
    fs::create_directories(dir);
    fs::copy_file(probe, dir / probe.filename(), fs::copy_options::overwrite_existing);
    return dir;
}

void direct(const fs::path &root) {
    const auto dir = workspace(root, "direct");
    const auto report = dir / "game.txt";
    const std::vector<std::wstring> passed{report.wstring(), L"two words", L"quote\"inside", L"trail\\", L"", L"\x7ec8\x672b\x5730"};
    std::vector<std::wstring> arguments{L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(),
                                        L"--request", L"0123-abcd"};
    for (const auto &value : passed) arguments.insert(arguments.end(), {L"--arg", value});
    CHECK(finish(start(arguments)) == 0);
    Status state;
    CHECK(status(dir, state) && state.request == "0123-abcd" && state.state == "loaded" && state.error == 0);
    CHECK(wait_for([&] { return fs::exists(report); }, 15000));
    const auto text = read(report);
    CHECK(field(text, "pid") == std::to_string(state.pid));
    CHECK(field(text, "probe") == "1");
    std::string expected;
    for (const auto &value : passed) expected += "arg=" + utf8(value) + "\n";
    CHECK(text.size() >= expected.size() && text.compare(text.size() - expected.size(), expected.size(), expected) == 0);
    stop_all(game);
}

// Companions load after the runtime. One that cannot load is reported and the game keeps running.
void companions(const fs::path &root) {
    const auto dir = workspace(root, "companions");
    const auto first = dir / "first.dll", second = dir / L"\x7b2c\x4e8c.dll", absent = dir / "absent.dll";
    for (const auto &file : {first, second}) fs::copy_file(probe, file, fs::copy_options::overwrite_existing);
    const auto run = [&](const char *request, const std::vector<fs::path> &with) {
        const auto report = dir / (std::string(request) + ".txt");
        std::vector<std::wstring> arguments{L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(),
                                            L"--request", wide(request), L"--arg", report.wstring()};
        for (const auto &dll : with) arguments.insert(arguments.end(), {L"--with", dll.wstring()});
        CHECK(finish(start(arguments)) == 0);
        Status state;
        CHECK(status(dir, state) && state.request == request && state.state == "loaded");
        CHECK(wait_for([&] { return fs::exists(report); }, 15000));
        return state;
    };
    const auto both = run("a1", {first, second});
    CHECK(both.error == 0 && loaded(both.pid, L"first.dll") && loaded(both.pid, second.filename().c_str()));
    stop_all(game);
    const auto partial = run("a2", {absent, first});
    CHECK(partial.error == ERROR_FILE_NOT_FOUND && loaded(partial.pid, L"first.dll"));
    stop_all(game);
}

// The hook brings the DLL in with the game's first window, and it stays after
// the loader has gone. Started through the shell and in another folder.
void hooked(const fs::path &root) {
    const auto dir = workspace(root, "hooked");
    const auto report = dir / "game.txt";
    CHECK(finish(start({L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(), L"--request", L"ab",
                        L"--method", L"hook", L"--start", L"shell", L"--folder", dir.wstring(),
                        L"--arg", report.wstring(), L"--arg", L"--hooked"})) == 0);
    Status state;
    CHECK(status(dir, state) && state.state == "loaded" && state.error == 0);
    CHECK(wait_for([&] { return fs::exists(report); }, 15000));
    const auto text = read(report);
    CHECK(field(text, "pid") == std::to_string(state.pid));
    CHECK(field(text, "probe") == "1");
    CHECK(identity(wide(field(text, "folder"))) == identity(dir));
    CHECK(loaded(state.pid, probe.filename().c_str()));
    stop_all(game);
}

// The DLL goes into the program the started one opens, by its name. A copy that
// was running before is left alone.
void opened(const fs::path &root) {
    const auto dir = workspace(root, "opened");
    const auto client = dir / "loader_client.exe", report = dir / "game.txt", earlier = dir / "earlier.txt";
    fs::copy_file(game, client, fs::copy_options::overwrite_existing);
    std::wstring line = quote(client.wstring()) + L" " + quote(earlier.wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION before{};
    CHECK(CreateProcessW(client.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &before));
    CHECK(finish(start({L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(), L"--request", L"cd",
                        L"--process", L"loader_client.exe", L"--arg", L"--open", L"--arg", client.wstring(),
                        L"--arg", report.wstring()})) == 0);
    Status state;
    CHECK(status(dir, state) && state.state == "loaded" && state.error == 0 && state.pid != before.dwProcessId);
    CHECK(wait_for([&] { return fs::exists(report); }, 15000));
    CHECK(field(read(report), "pid") == std::to_string(state.pid) && field(read(report), "probe") == "1");
    CHECK(!loaded(before.dwProcessId, probe.filename().c_str()));
    CloseHandle(before.hThread);
    CloseHandle(before.hProcess);
    stop_all(client);
}

// Nothing is started: the loader says it waits, and the DLL goes into the game
// someone else starts.
void manual(const fs::path &root) {
    const auto dir = workspace(root, "manual");
    const auto client = dir / "loader_manual.exe", report = dir / "game.txt";
    fs::copy_file(game, client, fs::copy_options::overwrite_existing);
    const auto waiting = start({L"--game", client.wstring(), L"--dll", (dir / probe.filename()).wstring(), L"--request", L"ef",
                                L"--start", L"manual"});
    Status state;
    CHECK(wait_for([&] { return status(dir, state) && state.state == "waiting"; }, 15000));
    std::wstring line = quote(client.wstring()) + L" " + quote(report.wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION started{};
    CHECK(CreateProcessW(client.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &started));
    CHECK(finish(waiting) == 0);
    CHECK(status(dir, state) && state.state == "loaded" && state.error == 0 && state.pid == started.dwProcessId);
    CHECK(loaded(state.pid, probe.filename().c_str()));
    CloseHandle(started.hThread);
    CloseHandle(started.hProcess);
    stop_all(client);
}

void launched(const fs::path &root) {
    const auto dir = workspace(root, "launch");
    const auto report = dir / "game.txt";
    auto info = start({L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(), L"--request", L"beef",
                       L"--launch", parent.wstring(), L"--arg", report.wstring()});
    Status state;
    CHECK(wait_for([&] { return status(dir, state) && state.state != "starting"; }, 30000));
    CHECK(state.state == "loaded" && state.request == "beef");
    CHECK(wait_for([&] { return fs::exists(report); }, 15000));
    const auto text = read(report);
    CHECK(field(text, "pid") == std::to_string(state.pid));
    CHECK(field(text, "probe") == "1");
    const auto seen = field(text, "parent");
    CHECK(!seen.empty() && identity(wide(seen)) == identity(parent));
    // A game without a window has not looked at its parent yet.
    CHECK(WaitForSingleObject(info.hProcess, 2000) == WAIT_TIMEOUT);
    CHECK(running(parent));
    stop_all(game);
    CHECK(finish(info) == 0);
    CHECK(wait_for([] { return !running(parent); }, 5000));
    stop_all(parent);
}

// The parent outlives the game's window by 30 seconds, then the loader ends it.
void released(const fs::path &root) {
    const auto dir = workspace(root, "window");
    const auto report = dir / "game.txt";
    const auto info = start({L"--game", game.wstring(), L"--dll", (dir / probe.filename()).wstring(), L"--request", L"cafe",
                             L"--launch", parent.wstring(), L"--arg", report.wstring(), L"--arg", L"--window"});
    CHECK(wait_for([&] { return fs::exists(report); }, 30000));
    CHECK(WaitForSingleObject(info.hProcess, 10000) == WAIT_TIMEOUT);
    CHECK(running(parent));
    CHECK(finish(info) == 0);
    CHECK(wait_for([] { return !running(parent); }, 5000));
    CHECK(running(game));
    stop_all(game);
    stop_all(parent);
}

void rejected(const fs::path &root) {
    const auto dir = workspace(root, "rejected");
    const auto dll = (dir / probe.filename()).wstring();
    const std::vector<std::vector<std::wstring>> cases{
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"ABC"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", std::wstring(65, L'a')},
        {L"--game", game.wstring(), L"--dll", dll},
        {L"--game", L"game.exe", L"--dll", dll, L"--request", L"1"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--launch", L"Games.exe"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--other", L"x"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--with", L"other.dll"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--arg"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--method", L"other"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--process", L"C:\\game.exe"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--before", L"first.dll"},
        {L"--game", game.wstring(), L"--dll", dll, L"--request", L"1", L"--folder", L"here"},
    };
    for (const auto &arguments : cases) CHECK(finish(start(arguments)) == ERROR_INVALID_PARAMETER);
    CHECK(!fs::exists(dir / "loader-status.json"));
}

void missing(const fs::path &root) {
    const auto dir = root / "missing";
    fs::create_directories(dir);
    const auto report = dir / "game.txt";
    CHECK(finish(start({L"--game", game.wstring(), L"--dll", (dir / "absent.dll").wstring(), L"--request", L"42",
                        L"--arg", report.wstring()})) == 1);
    Status state;
    CHECK(status(dir, state) && state.state == "error" && state.error == ERROR_FILE_NOT_FOUND && state.pid == 0);
    CHECK(!fs::exists(report));
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc != 5) return 2;
    loader = argv[1], game = argv[2], parent = argv[3], probe = argv[4];
    const auto root = fs::temp_directory_path() / ("efmr-loader-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    try {
        direct(root);
        companions(root);
        hooked(root);
        opened(root);
        manual(root);
        launched(root);
        released(root);
        rejected(root);
        missing(root);
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        ++failures;
    }
    stop_all(game);
    stop_all(parent);
    std::error_code ignored;
    wait_for([&] { fs::remove_all(root, ignored); return !fs::exists(root); }, 5000);
    if (!failures) std::cout << "Loader launched, loaded and reported\n";
    return failures ? 1 : 0;
}
