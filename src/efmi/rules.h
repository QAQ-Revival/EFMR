#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ef {
using u32 = std::uint32_t;
struct Binding {
    static constexpr u32 index = UINT32_MAX;
    u32 slot;
    std::filesystem::path file;
    u32 stride;
};
struct Draw {
    u32 count;
    u32 first;
    int base;
};
struct Rule {
    u32 hash{};
    std::optional<u32> count, first;
    std::vector<Binding> bindings;
    std::optional<Draw> replacement;
    bool skip{};
};

// A candidate is a draw filter, not permission to run any of the section.
struct Candidate {
    u32 count;
    std::optional<u32> first;
    bool callback;
};

// Only represent fully understood actions. Never extract a skip from a
// conditional, a command list or a replacement we cannot draw.
struct Program {
    std::unordered_map<u32, std::vector<Rule>> by_hash;
    std::unordered_map<u32, std::vector<Candidate>> pending;
    std::unordered_set<u32> counts;
    bool any_count{};
    size_t ignored{};
    bool interested(u32 count) const { return any_count || counts.contains(count); }
    const Rule *match(u32 hash, u32 count, u32 first) const;
    const Candidate *pending_match(u32 hash, u32 count, u32 first) const;
};

u32 crc32c(const void *data, size_t length, u32 seed=0);
void copy_mapped(void *to,const void *from,size_t length);
std::array<unsigned char,64> region_sample(const unsigned char *data,size_t length);
u32 mapped_crc(const unsigned char *data,size_t length,u32 seed=0,std::array<unsigned char,64> *sample=nullptr);
Program load(const std::filesystem::path &mods);
}
