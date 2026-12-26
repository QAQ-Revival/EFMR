#pragma once
#include "surface.h"
#include "script/scripts.h"
#include "shader/shader.h"

namespace ef::vk {
bool record_layers(Surface &surface,SurfaceSlot &slot,const std::vector<OverlayItem> &items,bool privateOnly,
                   VkFramebuffer framebuffer={});
bool link_overlay(OverlayPipeline &pipeline,const Interface &stage,std::vector<u32> &words,bool builtin);
bool bind_overlay(VkCommandBuffer cmd,const Surface &surface,VkDescriptorSet set,
                  const OverlayPipeline &pipeline,const OverlayItem &item,const OverlayTargets *targets,OverlayDraw *draw);
bool same_overlay_images(const OverlayDraw &draw,const OverlayPipeline &pipeline,const OverlayItem &item);
}
