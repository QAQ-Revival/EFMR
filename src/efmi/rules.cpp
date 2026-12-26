#include "rules.h"
#include "script/compiler/compiler.h"
#include "script/compiler/recursive.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <immintrin.h>
#include <intrin.h>
#include <string>

namespace ef {
namespace fs = std::filesystem;
using std::string;
using std::string_view;
static bool wide_loads() {
    int id[4];
    __cpuid(id,1);
    constexpr int saved=(1<<27)|(1<<28); // OSXSAVE and AVX
    if ((id[2]&saved)!=saved || (_xgetbv(0)&6)!=6) return false;
    __cpuidex(id,7,0);
    return (id[1]&(1<<5))!=0; // AVX2
}
// DWORD-at-a-time reads of write-combined GPU apertures serialize PCIe
// transactions. Read aligned cache lines into ordinary RAM before hashing.
void copy_mapped(void *to,const void *from,size_t n) {
    auto *src=static_cast<const unsigned char *>(from);
    auto *dst=static_cast<unsigned char *>(to);
    const size_t head=std::min(n,(16-(uintptr_t(src)&15))&size_t(15));
    if (head) {std::memcpy(dst,src,head);src+=head;dst+=head;n-=head;}
    // Device-local mappings complete about twice as many lines per second
    // when each line needs two loads in place of four.
    static const bool wide=wide_loads();
    if (wide && n>=32+(uintptr_t(src)&16)) {
        if (uintptr_t(src)&16) {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst),_mm_stream_load_si128((__m128i *)src));
            src+=16;dst+=16;n-=16;
        }
        for (;n>=64;n-=64,src+=64,dst+=64) {
            const auto a=_mm256_stream_load_si256((__m256i *)src),b=_mm256_stream_load_si256((__m256i *)(src+32));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst),a);
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst+32),b);
        }
        if (n>=32) {
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst),_mm256_stream_load_si256((__m256i *)src));
            src+=32;dst+=32;n-=32;
        }
        _mm256_zeroupper();
    }
    for (;n>=64;n-=64,src+=64,dst+=64) {
        auto *in=(__m128i *)src;
        __m128i a=_mm_stream_load_si128(in),b=_mm_stream_load_si128(in+1);
        __m128i c=_mm_stream_load_si128(in+2),d=_mm_stream_load_si128(in+3);
        auto *out=reinterpret_cast<__m128i *>(dst);
        _mm_storeu_si128(out,a); _mm_storeu_si128(out+1,b);
        _mm_storeu_si128(out+2,c); _mm_storeu_si128(out+3,d);
    }
    // Remapping one bone reads three 16-byte rows. Keep complete rows
    // on the streaming path even when there is no 64-byte block.
    for (;n>=16;n-=16,src+=16,dst+=16)
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dst),_mm_stream_load_si128((__m128i *)src));
    if (n) std::memcpy(dst,src,n);
}
static size_t sample_offset(size_t length,size_t i) {
    return ((length-16)*i/3)&~size_t(15);
}
std::array<unsigned char,64> region_sample(const unsigned char *data,size_t length) {
    std::array<unsigned char,64> result{};
    if (length<=result.size()) {
        if (length) copy_mapped(result.data(),data,length);
        return result;
    }
    // Sample the same four 16-byte intervals on every memory type.
    // Ordinary loads from write-combined mappings can serialize on PCIe.
    const bool aligned=(uintptr_t(data)&15)==0;
    for (size_t i=0;i<4;++i) {
        const auto pos=sample_offset(length,i);
        auto *dst=result.data()+i*16;
        if (aligned) {
            const auto v=_mm_stream_load_si128((__m128i *)(data+pos));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst),v);
        } else std::memcpy(dst,data+pos,16);
    }
    return result;
}
u32 mapped_crc(const unsigned char *data,size_t length,u32 seed,std::array<unsigned char,64> *sample) {
    if (sample && length<=sample->size()) {
        *sample=region_sample(data,length);
        return crc32c(sample->data(),length,seed);
    }
    alignas(64) unsigned char local[16384];
    u32 hash=seed;
    size_t next=0;
    for (size_t start=0;start<length;start+=sizeof(local)) {
        const auto chunk=std::min(length-start,sizeof(local));
        copy_mapped(local,data+start,chunk);
        // Both the chunks and the four sample offsets are multiples of
        // 16, so each complete sample lies in just one chunk.
        if (sample) while (next<4) {
            const auto pos=sample_offset(length,next);
            if (pos>=start+chunk) break;
            std::memcpy(sample->data()+next*16,local+(pos-start),16);
            ++next;
        }
        hash=crc32c(local,chunk,hash);
    }
    return hash;
}

u32 crc32c(const void *data, size_t length, u32 seed) {
    const auto *src = static_cast<const unsigned char *>(data);
    u32 crc = ~seed;
    while (length >= 8) {
        uint64_t value;
        std::memcpy(&value, src, sizeof(value));
        crc = static_cast<u32>(_mm_crc32_u64(crc, value));
        length -= 8;
        src += 8;
    }
    while (length--) crc = _mm_crc32_u8(crc, *src++);
    return ~crc;
}

const Rule *Program::match(u32 hash, u32 count, u32 first) const {
    auto found = by_hash.find(hash);
    if (found == by_hash.end()) return nullptr;
    const Rule *matched = nullptr;
    for (auto &rule : found->second) {
        if ((rule.count && *rule.count != count) || (rule.first && *rule.first != first)) continue;
        if (matched) return nullptr; // conflicting overrides
        matched = &rule;
    }
    return matched;
}

const Candidate *Program::pending_match(u32 hash, u32 count, u32 first) const {
    const auto it = pending.find(hash);
    if (it == pending.end()) return nullptr;
    const Candidate *candidate = nullptr;
    for (const auto &test : it->second) {
        if (test.count != count || (test.first && *test.first != first)) continue;
        if (test.callback) return &test;
        candidate = &test;
    }
    return candidate;
}

static string lower(string value) {
    for (auto &c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}

static string trim(string_view text) {
    auto first = text.find_first_not_of(" \t\r");
    return first == string::npos ? string{} : string(text.substr(first, text.find_last_not_of(" \t\r") + 1 - first));
}

template<class T>
static bool parse(string_view str, T &out, int base = 10) {
    auto end = str.data() + str.size();
    auto result = std::from_chars(str.data(), end, out, base);
    return result.ec == std::errc{} && result.ptr == end;
}

struct Section {
    string name;
    std::unordered_map<string, string> values;
    bool valid = true;
    string get(const string &key) const {
        auto it = values.find(key);
        return it == values.end() ? string{} : it->second;
    }
};

static std::vector<Section> static_sections(const script::File &file) {
    std::vector<Section> sections;
    for (const auto &source:file.sections) {
        if (!source.name.starts_with("textureoverride") && !source.name.starts_with("resource")) continue;
        auto &section=sections.emplace_back(Section{source.name});
        for (const auto &line:source.lines) {
            const auto eq = line.find('=');
            if (eq == string::npos ||
                !section.values.emplace(lower(trim(line.substr(0, eq))), trim(line.substr(eq + 1))).second)
                section.valid = false;
        }
    }
    return sections;
}

static bool resolve(const fs::path &root, const std::vector<Section> &sections,
                    string name, u32 slot, Binding &out) {
    if (name.starts_with("ref ")) name = trim(name.substr(4));
    if (!name.starts_with("resource")) return false;
    const Section *resource = nullptr;
    for (auto &s : sections) if (s.name == name) {
        if (resource || !s.valid) return false;
        resource = &s;
    }
    if (!resource) return false;
    for (auto &[key, value] : resource->values)
        if (key != "filename" && key != "type" && key != "format" && key != "stride") return false;
    auto type = lower(resource->get("type"));
    if (!type.empty() && type != "buffer") return false;
    const auto path = fs::u8path(resource->get("filename"));
    if (path.empty() || path.has_root_path() || path.native().find(L':') != std::wstring::npos) return false;
    std::error_code ec;
    const auto file = fs::canonical(root / path, ec);
    if (ec || !fs::is_regular_file(file, ec)) return false;
    auto relative = file.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..") return false;
    out = {slot, file, 0};
    if (slot == Binding::index) {
        auto format = lower(resource->get("format"));
        if (format.starts_with("dxgi_format_")) format.erase(0, 12);
        out.stride = format == "r16_uint" ? 2 : format == "r32_uint" ? 4 : 0;
        return out.stride != 0;
    }
    return parse(resource->get("stride"), out.stride) && out.stride > 0;
}

static bool compile(const fs::path &dir, const std::vector<Section> &sections, const Section &s, Rule &r) {
    if (!s.valid || s.get("hash").size() != 8 || !parse(s.get("hash"), r.hash, 16)) return false;
    for (auto &[key, raw] : s.values) {
        string v = lower(raw);
        u32 n;
        if (key == "hash") continue;
        if (key == "match_index_count" && parse(v, n) && n) r.count = n;
        else if (key == "match_first_index" && parse(v, n)) r.first = n;
        else if (key == "handling" && v == "skip") r.skip = true;
        else if (key == "drawindexed") {
            const auto a = v.find(','), b = v.rfind(',');
            Draw d{};
            if (a == b || !parse(trim(v.substr(0, a)), d.count) || !d.count ||
                !parse(trim(v.substr(a + 1, b - a - 1)), d.first) || !parse(trim(v.substr(b + 1)), d.base)) return false;
            r.replacement = d;
        } else if (key == "ib" || (key.starts_with("vb") && parse(key.substr(2), n) && n < 16)) {
            Binding binding{};
            if (!resolve(dir, sections, v, key == "ib" ? Binding::index : n, binding)) return false;
            r.bindings.push_back(std::move(binding));
        } else return false;
    }
    if (r.bindings.empty()) return r.skip && !r.replacement;
    if (!r.skip || !r.replacement) return false;
    return std::any_of(r.bindings.begin(), r.bindings.end(), [](auto &b) { return b.slot == Binding::index; });
}

Program load(const fs::path &mods) {
    Program result;
    script::RecursiveIncludes search(fs::absolute(mods));
    search.walk([&](const script::File &file) {
        auto sections=static_sections(file);
        if (sections.empty()) return;
        auto dir=fs::canonical(file.dir);
        for (auto &s : sections) if (s.name.starts_with("textureoverride")) {
            Rule r;
            if (!compile(dir, sections, s, r)) {
                ++result.ignored;
                // Index only literal IB selectors. In particular, an unknown
                // texture section must not turn on hashing for every draw.
                u32 hash, count, first;
                if (s.get("hash").size() != 8 || !parse(s.get("hash"), hash, 16) ||
                    !parse(s.get("match_index_count"), count) || !count) continue;
                Candidate test{count, {}, s.values.contains("commandlist\\efmiv1\\callback_component_drawcustom")};
                if (s.values.contains("match_first_index")) {
                    if (!parse(s.get("match_first_index"), first)) continue;
                    test.first = first;
                }
                result.pending[hash].push_back(test);
                result.counts.insert(count);
                continue;
            }
            if (r.count) result.counts.insert(*r.count);
            else result.any_count = true;
            result.by_hash[r.hash].push_back(std::move(r));
        }
    });
    return result;
}
}
