#pragma once
#include "efmi/resources.h"

namespace ef {
struct Output;
namespace rig {struct Selection;struct PoseLinks;}
namespace script {
// Script palettes keep their stable bone numbering. A shared VS/PS draw
// additionally needs the three original direction rows before each pose.
class RollingDraws {
    struct Record {
        std::weak_ptr<const Bytes> config,palette;
        u32 first{},rows{};
        std::array<u32,2> original{};
        std::array<std::array<unsigned char,48>,2> headers{};
        u32 available{};
        View boundConfig,boundPalette;
        bool prepare(const View &cb,const View &bones);
    };
    std::vector<Record> records;
    void rebase_waits(Output &out);
public:
    void remember(std::span<const unsigned char> source,const View &matrices,const View &config,const View &palette,
                  const rig::Selection &pose);
    bool bind(Output &out,u32 mask);
    void clear() {records.clear();}
};
}
}
