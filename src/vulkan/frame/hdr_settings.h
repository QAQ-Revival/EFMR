#pragma once
#include <filesystem>
#include <string_view>

namespace ef::hdr {
enum class Curve {Gamma22,Srgb};
struct Settings {
    // The file exists. Without it HDR output stays off and nothing is logged.
    bool present{};
    // Read at each swapchain creation only. The rest apply at the next present.
    bool enabled{};
    // Missing/auto tracks Windows SDR white. UI follows it unless overridden.
    float paperWhite{},uiWhite{};
    // 0 selects the display's reported peak.
    float peak{};
    float highlights=1;
    Curve curve=Curve::Gamma22;
    bool valid=true;
};
Settings parse_settings(std::string_view text);
// efmr-hdr.ini beside the runtime. A malformed file keeps previous
// and marks it invalid.
Settings read_settings(const std::filesystem::path &base,const Settings &previous) noexcept;
}
