#pragma once
#include "state.h"

namespace ef::vk {
void prewarm_variants(GraphicsPipeline &layout) noexcept;
VkPipeline take_warmed(std::shared_ptr<WarmVariant> &pending);
} // namespace ef::vk
