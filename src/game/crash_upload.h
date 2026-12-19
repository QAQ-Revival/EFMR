#pragma once
#include <cstdint>
#include <filesystem>
#include <iosfwd>

namespace ef::crash_upload {
// Blocks in-game CrashSight64.dll exception and crash log uploads so Mod
// diagnostics are not reported to the game servers. Operates strictly inside
// CrashSight64.dll (export hooks, SDK upload flag, and its own WS2_32 IAT)
// without touching global Winsock or any anti-cheat module.
struct Stats {
    unsigned hooks{};
    unsigned iatPatches{};
    bool uploadDisabled{};
    bool moduleSeen{};
    bool ready{};
    bool enabled{};
    uint64_t droppedReports{};
    uint64_t blockedDns{};
    uint64_t blockedConnects{};
    uint64_t forcedUploadFlags{};
};

// Registers module-load monitoring during runtime startup (after MH_Initialize)
// and reads the initial block_log_upload option before CrashSight64.dll loads.
void start(const std::filesystem::path &base, std::ostream &log);
// Applies F10 and device-creation option changes.
void configure(bool enabled, std::ostream &log);
// Logs state or counter updates on the render thread.
void report(std::ostream &log);
Stats stats() noexcept;
}
