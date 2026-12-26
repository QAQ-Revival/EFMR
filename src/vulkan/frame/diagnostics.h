#pragma once
#include "control/protocol.h"
#include <filesystem>
#include <optional>

namespace ef::vk {
// A missing file keeps the runtime's original reporting behaviour.
struct Diagnostics {
    bool enabled=true,statistics=true,slow=true,features=true,samples=true,menu=true,controls=true;
    bool sampling() const {return enabled && samples;}
    static std::optional<Diagnostics> read(const std::filesystem::path &base);
};

// A live change only restarts a capture when its own settings change.
using Refresh=control::DiagnosticPart;
bool configure_diagnostics(Refresh refresh);
void configure_log(const Diagnostics &settings);
}
