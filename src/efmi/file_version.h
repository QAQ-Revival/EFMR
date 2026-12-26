#pragma once
#include <compare>
#include <cstdint>
#include <filesystem>

namespace ef {
// A replacement can preserve both length and last-write time. Use a
// stable file identity and change number for cached file contents.
struct FileVersion {
    uint64_t volume{},index{},size{},created{},written{},changed{},usn{};
    auto operator<=>(const FileVersion &) const = default;
    explicit operator bool() const {return index && usn;}
};
FileVersion file_version(const std::filesystem::path &file);
}
