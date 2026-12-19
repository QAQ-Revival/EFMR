#include <winsock2.h>
#include <ws2tcpip.h>
#include <array>
#include <cstdint>

struct StubState {
    bool uploadEnabled{true};
    int setUploadCalls{};
    int totalReports{};
    std::array<int, 14> calls{};
    std::array<uintptr_t, 8> lastArgs{};
};

static StubState g_state{};

static void record(size_t index, std::initializer_list<uintptr_t> args) {
    ++g_state.totalReports;
    ++g_state.calls[index];
    g_state.lastArgs.fill(0);
    size_t i = 0;
    for (auto v : args) {
        if (i < g_state.lastArgs.size()) g_state.lastArgs[i++] = v;
    }
}

extern "C" {
__declspec(dllexport) StubState *probe_state() { return &g_state; }

__declspec(dllexport) int probe_dns(const char *host) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *res = reinterpret_cast<addrinfo *>(uintptr_t(0xdeadbeef));
    const int rc = getaddrinfo(host, "443", &hints, &res);
    if (rc == 0 && res) freeaddrinfo(res);
    return rc;
}

__declspec(dllexport) int probe_connect(int *outError) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        if (outError) *outError = WSAGetLastError();
        return SOCKET_ERROR;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int rc = connect(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    const int err = WSAGetLastError();
    closesocket(s);
    if (outError) *outError = err;
    return rc;
}

__declspec(dllexport) __declspec(noinline) void CS_SetCrashUploadEnable(bool enable) {
    ++g_state.setUploadCalls;
    g_state.uploadEnabled = enable;
}
__declspec(dllexport) __declspec(noinline) void reportException(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4,
                                                                uintptr_t a5, uintptr_t a6, uintptr_t a7) {
    record(0, {a1, a2, a3, a4, a5, a6, a7});
}
__declspec(dllexport) __declspec(noinline) void CS_ReportException(uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                                                   uintptr_t a4, uintptr_t a5, uintptr_t a6,
                                                                   uintptr_t a7) {
    record(1, {a1, a2, a3, a4, a5, a6, a7});
}
__declspec(dllexport) __declspec(noinline) void CS_ReportExceptionW(uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                                                    uintptr_t a4, uintptr_t a5, uintptr_t a6,
                                                                    uintptr_t a7) {
    record(2, {a1, a2, a3, a4, a5, a6, a7});
}
__declspec(dllexport) __declspec(noinline) void CS_ReportStuck(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4,
                                                               uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8) {
    record(3, {a1, a2, a3, a4, a5, a6, a7, a8});
}
__declspec(dllexport) __declspec(noinline) void CS_PostLogStatics(uintptr_t a1, uintptr_t a2) { record(4, {a1, a2}); }
__declspec(dllexport) __declspec(noinline) void CS_ReportCrash() { record(5, {}); }
__declspec(dllexport) __declspec(noinline) void CsReportCrash() { record(6, {}); }
__declspec(dllexport) __declspec(noinline) void CS_ReportCrashWithExpInfo(uintptr_t a1) { record(7, {a1}); }
__declspec(dllexport) __declspec(noinline) void CS_ReportCustomCrashWithExpInfo(uintptr_t a1, uintptr_t a2) {
    record(8, {a1, a2});
}
__declspec(dllexport) __declspec(noinline) void CS_ReportDump(uintptr_t a1, uintptr_t a2) { record(9, {a1, a2}); }
__declspec(dllexport) __declspec(noinline) void CS_ReportDumpW(uintptr_t a1, uintptr_t a2) { record(10, {a1, a2}); }
__declspec(dllexport) __declspec(noinline) void CS_UploadGivenPathDump(uintptr_t a1, uintptr_t a2) {
    record(11, {a1, a2});
}
__declspec(dllexport) __declspec(noinline) void UploadGivenPathDump(uintptr_t a1, uintptr_t a2) {
    record(12, {a1, a2});
}
__declspec(dllexport) __declspec(noinline) void CS_UploadCrashWithGuid(uintptr_t a1) { record(13, {a1}); }
}
