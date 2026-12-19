#pragma once
#include "controller.h"
#include <array>
#include <cstdint>

namespace ef::uid {
struct UnityScene;

// Watermark panels that tile or repeat the UID have no single label to cull.
// Unity thread only. Only panels deactivated by the runtime are reactivated.
class WatermarkPanels {
    std::array<Weak,32> owned{};
    std::uint64_t nextSearch{};
    bool hide(UnityScene &scene,Object panel);
public:
    void frame(UnityScene &scene,bool hidden,std::uint64_t now);
    bool tracking() const {return hidden()!=0;}
    unsigned hidden() const;
};
}
