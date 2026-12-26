#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <vulkan/vulkan.h>

namespace ef::vk {
struct CommandState;

// Called under the runtime guard. No resources or mappings are retained.
class UiProbe {
    using Clock=std::chrono::steady_clock;
    struct Session;
    std::unique_ptr<Session> session;
    bool capture{};
public:
    UiProbe();
    ~UiProbe();
    bool enabled() const {return session!=nullptr;}
    bool sampling() const {return capture;}
    void configure(const std::filesystem::path &base,std::ostream &log,bool allowed=true) noexcept;
    void observe(VkCommandBuffer cmd,const CommandState &state,uint32_t count,uint32_t instances,
                 uint32_t first,int base,uint32_t start) noexcept;
    void end_frame(uint32_t frame,std::ostream &log,Clock::time_point now=Clock::now()) noexcept;
};
}
