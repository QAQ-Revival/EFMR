#pragma once
#include "script/scripts.h"

namespace ef::script {
// The passes of one game frame copy the same mapped vertex windows and deform
// them with the same head pose. Repeating either costs a slow read of device
// memory, a new allocation and another upload. Both results last one frame.
class FrameStreams {
    struct Copy {
        uint64_t serial{};
        size_t offset{},length{};
        std::array<unsigned char,64> sample{};
        std::shared_ptr<Bytes> bytes;
        uint64_t content{};
    };
    std::vector<Copy> copies;
    u32 frame{};
    void begin(u32 now);
public:
    static constexpr size_t minimum=8192;
    // A copy of a window that only the game writes. An empty result means
    // that the caller has to make its own.
    View copy(const View &source,u32 now,Statistics &stats);

    // Everything that a head kernel reads.
    struct Head {
        uint64_t vertices{};
        size_t offset{},length{};
        u32 stride{};
        std::shared_ptr<Data> field;
        uint64_t revision{};
        size_t fieldOffset{},fieldLength{};
        // Raw rows, so equal keys always run the same arithmetic.
        std::array<unsigned char,48> pose{};
        bool posed{};
        float scale{},weight{};
        bool operator==(const Head &) const=default;
    };
    // Null when no earlier pass deformed the same vertices the same way.
    const Data *find(const Head &key,u32 now,Statistics &stats);
    void remember(Head key,const View &result);
private:
    std::vector<std::pair<Head,std::shared_ptr<Data>>> heads;
};
}
