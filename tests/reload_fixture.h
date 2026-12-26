#pragma once
#include "compute/kernels.h"
#include "efmi/file_version.h"
#include "vulkan/resources/images.h"
#include <cstring>
#include <fstream>
#include <iostream>

namespace reload_fixture {
inline bool texture_aliases(ef::Kernels &kernels) {
    namespace fs=std::filesystem;
    const auto root=fs::absolute("gpu-case");
    const auto path=root/"levels.dds";
    std::uint32_t dds[37+16+4+1]{};
    dds[0]=0x20534444;dds[1]=124;dds[3]=dds[4]=4;dds[7]=3;dds[19]=32;
    dds[21]=0x30315844;dds[32]=28;dds[33]=3;dds[35]=1;
    std::ofstream(path,std::ios::binary).write(reinterpret_cast<char *>(dds),sizeof(dds));
    ef::View first{std::make_shared<ef::Data>()},other{std::make_shared<ef::Data>()};
    first.data->file=path;
    const auto link=root/"levels-link.dds";
    std::error_code ec;
    fs::remove(link,ec);
    fs::create_hard_link(path,link,ec);
    other.data->file=ec?root/"."/"levels.dds":link;
    kernels.take_stats();
    auto full=kernels.image(first);
    auto alias=kernels.image(other);
    auto stats=kernels.take_stats();
    if (!full || !alias || full->width!=4 || full->mips!=3) return false;
    const bool journaled=bool(ef::file_version(path));
    std::cout<<"Texture paths=2 hardLink="<<!ec<<" journaled="<<journaled
             <<" decoded="<<stats.decoded<<" uploaded="<<stats.images<<"\n";
    if (journaled && (alias!=full || stats.decoded!=1 || stats.images!=1)) return false;
    auto half=kernels.image(first,2);
    auto quarter=kernels.image(first,1);
    if (!half || half->width!=2 || !quarter || quarter->width!=1 || kernels.image(first,2)!=half) return false;
    return kernels.image(first)==full && first.data->width==4 && first.data->mips==3;
}

inline bool verify(ef::Kernels &kernels) {
    namespace fs=std::filesystem;
    const auto root=fs::absolute("gpu-case");
    const auto main=root/"reload.hlsl",alias=root/"reload-alias.hlsl";
    for (auto &file:{main,alias})
        std::ofstream(file)<<"#include \"logic.hlsli\"\nRWStructuredBuffer<uint> outputBuffer : register(u0);\n"
                              "[numthreads(1,1,1)] void main() { outputBuffer[0]=newValue(); }\n";
    std::ofstream(root/"logic.hlsli")<<"#include \"constant.hlsli\"\nuint newValue(){return VALUE;}\n";
    auto change=[&](unsigned n) {std::ofstream(root/"constant.hlsli")<<"#define VALUE "<<n<<"u\n";};
    auto run=[&](unsigned expected) {
        ef::Compute cs{};
        cs.groups={1,1,1};
        auto &output=cs.uav[0];
        output.data=std::make_shared<ef::Data>();
        output.data->stride=4;
        output.data->bytes=std::make_shared<ef::Bytes>(4);
        if (!kernels.execute(main,cs)) return false;
        auto bytes=output.read();
        return bytes.size()==4 && !std::memcmp(bytes.data(),&expected,4);
    };
    kernels.finish_prewarm();
    // Pin a previous recording while reloading its texture. A script-only
    // reload can reuse the allocation. Changed bytes must get a new image.
    const auto path=root/"Mods"/"glow.dds";
    ef::View image{std::make_shared<ef::Data>()};
    image.data->file=path;
    auto original=kernels.image(image);
    if (!original) return false;
    const bool journaled=bool(ef::file_version(path));
    kernels.take_stats();
    kernels.reload();
    auto stable=kernels.image(image);
    auto stats=kernels.take_stats();
    if (!stable || (journaled && (stable!=original || stats.decoded || !stats.reusedImages))) return false;
    const auto before=fs::last_write_time(path);
    auto edit=std::fstream(path,std::ios::binary|std::ios::in|std::ios::out);
    edit.seekp(-1,std::ios::end);
    edit.put('\x73');
    edit.close();
    if (!edit) return false;
    fs::last_write_time(path,before);
    kernels.reload();
    auto changed=kernels.image(image);
    stats=kernels.take_stats();
    if (!changed || changed==stable || stats.decoded!=1 || (journaled && stats.changedImages!=1)) return false;
    change(37);
    if (!run(37) || kernels.take_stats().compiled!=1) return false;
    kernels.reload();
    kernels.prewarm({alias,main});
    kernels.finish_prewarm();
    if (!run(37)) return false;
    auto reused=kernels.take_stats();
    if (reused.precompiled || reused.compiled || reused.reloadHits!=1) return false;
    // Same path and source length. Only a nested include changed.
    change(41);
    kernels.reload();
    if (!run(41) || kernels.take_stats().compiled!=1) return false;
    kernels.reload();
    if (!run(41) || kernels.take_stats().reloadHits!=1) return false;
    // The unused version has now aged out.
    change(37);
    kernels.reload();
    return run(37) && kernels.take_stats().compiled==1;
}
}
