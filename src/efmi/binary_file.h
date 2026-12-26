#pragma once
#include <cstdio>
#include <filesystem>
#include <memory>

namespace ef {
// Large model buffers and DDS levels go straight to their final storage.
// MSVC's stream buffer splits these reads into many small requests.
struct CloseFile {
    void operator()(std::FILE *file) const {std::fclose(file);}
};
using BinaryFile=std::unique_ptr<std::FILE,CloseFile>;
inline BinaryFile open_binary(const std::filesystem::path &path) {
    std::FILE *file{};
    _wfopen_s(&file,path.c_str(),L"rb");
    return BinaryFile(file);
}
}
