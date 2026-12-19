#include <winsock2.h>
#include <ws2tcpip.h>
#include "game/crash_upload.h"
#include <MinHook.h>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

struct StubState {
    bool uploadEnabled;
    int setUploadCalls;
    int totalReports;
    std::array<int, 14> calls;
    std::array<uintptr_t, 8> lastArgs;
};

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::cerr << "Failed line " << __LINE__ << ": " << #expr << std::endl;     \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

static bool wait_ready() {
    for (int i = 0; i < 400; ++i) {
        if (ef::crash_upload::stats().ready) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        std::cerr << "Usage: crash_upload_tests <CrashSight64.dll> [--disabled]\n";
        return 2;
    }
    const fs::path dllPath = argv[1];
    const bool startDisabled = argc >= 3 && std::strcmp(argv[2], "--disabled") == 0;

    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    CHECK(MH_Initialize() == MH_OK);

    const auto root = fs::absolute(startDisabled ? "crash-upload-disabled-case" : "crash-upload-enabled-case");
    fs::remove_all(root);
    fs::create_directories(root);
    if (startDisabled) std::ofstream(root / "efmr-options.ini") << "[native]\nblock_log_upload=off\n";

    std::ostringstream log;
    ef::crash_upload::start(root, log);
    auto st = ef::crash_upload::stats();
    CHECK(st.enabled == !startDisabled);
    CHECK(!st.moduleSeen && !st.ready);

    // Load the stub CrashSight64.dll after start() to exercise LdrRegisterDllNotification.
    const HMODULE mod = LoadLibraryW(dllPath.c_str());
    CHECK(mod != nullptr);

    auto *probe_state = reinterpret_cast<StubState *(*)()>(GetProcAddress(mod, "probe_state"));
    auto *probe_dns = reinterpret_cast<int (*)(const char *)>(GetProcAddress(mod, "probe_dns"));
    auto *probe_connect = reinterpret_cast<int (*)(int *)>(GetProcAddress(mod, "probe_connect"));
    auto *set_enable = reinterpret_cast<void (*)(bool)>(GetProcAddress(mod, "CS_SetCrashUploadEnable"));
    auto *report_exc = reinterpret_cast<void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                                 uintptr_t)>(GetProcAddress(mod, "reportException"));
    auto *cs_report_exc = reinterpret_cast<void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                                    uintptr_t)>(GetProcAddress(mod, "CS_ReportException"));
    auto *cs_report_exc_w = reinterpret_cast<void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                                      uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_ReportExceptionW"));
    auto *cs_report_stuck =
        reinterpret_cast<void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                  uintptr_t)>(GetProcAddress(mod, "CS_ReportStuck"));
    auto *cs_post_log = reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_PostLogStatics"));
    auto *cs_report_crash = reinterpret_cast<void (*)()>(GetProcAddress(mod, "CS_ReportCrash"));
    auto *legacy_report_crash = reinterpret_cast<void (*)()>(GetProcAddress(mod, "CsReportCrash"));
    auto *cs_report_crash_exp = reinterpret_cast<void (*)(uintptr_t)>(GetProcAddress(mod, "CS_ReportCrashWithExpInfo"));
    auto *cs_report_custom =
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_ReportCustomCrashWithExpInfo"));
    auto *cs_report_dump = reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_ReportDump"));
    auto *cs_report_dump_w = reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_ReportDumpW"));
    auto *cs_upload_dump =
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "CS_UploadGivenPathDump"));
    auto *legacy_upload_dump =
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(GetProcAddress(mod, "UploadGivenPathDump"));
    auto *cs_upload_guid = reinterpret_cast<void (*)(uintptr_t)>(GetProcAddress(mod, "CS_UploadCrashWithGuid"));
    CHECK(probe_state && probe_dns && probe_connect && set_enable && report_exc && cs_report_exc && cs_report_exc_w &&
          cs_report_stuck && cs_post_log && cs_report_crash && legacy_report_crash && cs_report_crash_exp &&
          cs_report_custom && cs_report_dump && cs_report_dump_w && cs_upload_dump && legacy_upload_dump &&
          cs_upload_guid);

    StubState *stub = probe_state();
    CHECK(stub != nullptr);

    if (startDisabled) {
        // When disabled at launch, CrashSight64.dll is left untouched.
        st = ef::crash_upload::stats();
        CHECK(st.moduleSeen && !st.ready && st.hooks == 0 && st.iatPatches == 0);
        CHECK(probe_dns("127.0.0.1") == 0);
        report_exc(1, 2, 3, 4, 5, 6, 7);
        CHECK(stub->totalReports == 1 && stub->lastArgs[6] == 7);

        // Enabling later via F10 activates all three layers on the loaded module.
        ef::crash_upload::configure(true, log);
        CHECK(wait_ready());
        st = ef::crash_upload::stats();
        CHECK(st.enabled && st.hooks == 15 && st.iatPatches >= 2 && st.uploadDisabled);
        CHECK(!stub->uploadEnabled);
        CHECK(probe_dns("pc.crashsight.qq.com") == WSAHOST_NOT_FOUND);
        cs_report_exc(1, 2, 3, 4, 5, 6, 7);
        CHECK(stub->totalReports == 1 && ef::crash_upload::stats().droppedReports == 1);
        return 0;
    }

    // Layer 1 must already be active immediately after LoadLibraryW returns,
    // before any worker thread delay.
    CHECK(probe_dns("127.0.0.1") == WSAHOST_NOT_FOUND);
    int connErr = 0;
    CHECK(probe_connect(&connErr) == SOCKET_ERROR && connErr == WSAECONNREFUSED);

    // Host process networking outside CrashSight64.dll must stay untouched.
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo *hostRes = nullptr;
    CHECK(getaddrinfo("127.0.0.1", "80", &hints, &hostRes) == 0 && hostRes != nullptr);
    freeaddrinfo(hostRes);

    // Wait for Layer 2 + Layer 3 background installation to finish.
    CHECK(wait_ready());
    st = ef::crash_upload::stats();
    CHECK(st.hooks == 15);
    CHECK(st.iatPatches >= 2);
    CHECK(st.uploadDisabled);
    CHECK(!stub->uploadEnabled);

    // Game attempts to turn crash upload back on must be forced off.
    set_enable(true);
    CHECK(!stub->uploadEnabled);
    CHECK(ef::crash_upload::stats().forcedUploadFlags == 1);

    // All 14 report/upload exports are silently dropped.
    report_exc(1, 2, 3, 4, 5, 6, 7);
    cs_report_exc(11, 12, 13, 14, 15, 16, 17);
    cs_report_exc_w(21, 22, 23, 24, 25, 26, 27);
    cs_report_stuck(31, 32, 33, 34, 35, 36, 37, 38);
    cs_post_log(41, 42);
    cs_report_crash();
    legacy_report_crash();
    cs_report_crash_exp(51);
    cs_report_custom(61, 62);
    cs_report_dump(71, 72);
    cs_report_dump_w(81, 82);
    cs_upload_dump(91, 92);
    legacy_upload_dump(101, 102);
    cs_upload_guid(111);
    CHECK(stub->totalReports == 0);
    CHECK(ef::crash_upload::stats().droppedReports == 14);

    // Turning the option off restores the game's upload flag and passes all
    // arguments (including stack arguments 5..8) through intact.
    ef::crash_upload::configure(false, log);
    CHECK(stub->uploadEnabled);
    CHECK(probe_dns("127.0.0.1") == 0);
    report_exc(101, 102, 103, 104, 105, 106, 107);
    CHECK(stub->calls[0] == 1 && stub->lastArgs[0] == 101 && stub->lastArgs[4] == 105 && stub->lastArgs[6] == 107);
    cs_report_stuck(201, 202, 203, 204, 205, 206, 207, 208);
    CHECK(stub->calls[3] == 1 && stub->lastArgs[0] == 201 && stub->lastArgs[5] == 206 && stub->lastArgs[7] == 208);
    CHECK(ef::crash_upload::stats().droppedReports == 14);

    // Turning it back on re-engages all layers and emits a summary report.
    ef::crash_upload::configure(true, log);
    CHECK(!stub->uploadEnabled);
    cs_report_exc(1, 2, 3, 4, 5, 6, 7);
    CHECK(probe_dns("pc.crashsight.qq.com") == WSAHOST_NOT_FOUND);
    CHECK(ef::crash_upload::stats().droppedReports == 15);
    CHECK(ef::crash_upload::stats().blockedDns == 2);
    CHECK(ef::crash_upload::stats().blockedConnects == 1);

    std::ostringstream reportOut;
    ef::crash_upload::report(reportOut);
    const std::string line = reportOut.str();
    CHECK(line.find("Crash upload block active") != std::string::npos);
    CHECK(line.find("hooks=15") != std::string::npos);
    CHECK(line.find("uploadFlag=off") != std::string::npos);
    CHECK(line.find("dropped=15") != std::string::npos);
    CHECK(line.find("dns=2") != std::string::npos);
    CHECK(line.find("connect=1") != std::string::npos);
    return 0;
}
