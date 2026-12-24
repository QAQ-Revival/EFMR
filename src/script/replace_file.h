#pragma once
#include <filesystem>
#include <string_view>

namespace ef {
// Replaces a settings file as a whole. The new contents reach the disk
// before they take its name: a crash at any point leaves either the previous
// file or the complete new one.
bool replace_file(const std::filesystem::path &path,std::string_view bytes);
}
