#include "hdr_settings.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <windows.h>

namespace ef::hdr {
namespace {
std::string_view trim(std::string_view s) {
    const auto start=s.find_first_not_of(" \t\r");
    return start==s.npos?std::string_view{}:s.substr(start,s.find_last_not_of(" \t\r")-start+1);
}

bool number(std::string_view text,float low,float high,float &out) {
    float value{};
    const auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),value);
    if (ec!=std::errc{} || end!=text.data()+text.size() || !std::isfinite(value) || value<low || value>high) return false;
    out=value;
    return true;
}
}

Settings parse_settings(std::string_view text) {
    Settings invalid;
    invalid.valid=false;
    if (text.empty() || text.size()>4096 || text.find('\0')!=text.npos ||
        !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0))
        return invalid;
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    Settings s;
    s.present=true;
    bool section=false;
    unsigned seen{};
    while (!text.empty()) {
        const auto end=text.find('\n');
        auto line=trim(text.substr(0,end));
        text.remove_prefix(end==text.npos?text.size():end+1);
        if (line.empty() || line.front()==';' || line.front()=='#') continue;
        if (!section && line=="[hdr]") {section=true;continue;}
        const auto eq=line.find('=');
        if (!section || eq==line.npos) return invalid;
        const auto key=trim(line.substr(0,eq)),value=trim(line.substr(eq+1));
        constexpr std::string_view keys[]={"enabled","paper_white","peak","highlights","curve","ui_white"};
        const auto k=unsigned(std::find(std::begin(keys),std::end(keys),key)-keys);
        if (k==std::size(keys) || (seen&1u<<k)) return invalid;
        seen|=1u<<k;
        bool ok=true;
        switch (k) {
        case 0: ok=value=="on" || value=="off"; s.enabled=value=="on"; break;
        case 1: ok=value=="auto" || number(value,80,500,s.paperWhite); break;
        case 5: ok=value=="auto" || number(value,80,500,s.uiWhite); break;
        case 2: if (value=="auto") s.peak=0; else ok=number(value,400,10000,s.peak); break;
        case 3: ok=number(value,0,2,s.highlights); break;
        default: ok=value=="gamma22" || value=="srgb"; s.curve=value=="srgb"?Curve::Srgb:Curve::Gamma22; break;
        }
        if (!ok) return invalid;
    }
    return section?s:invalid;
}

Settings read_settings(const std::filesystem::path &base,const Settings &previous) noexcept {
    auto invalid=[&] {
        auto kept=previous;
        kept.valid=false;
        return kept;
    };
    try {
        const auto path=base/"efmr-hdr.ini";
        std::error_code ec;
        if (!std::filesystem::exists(path,ec)) return ec?invalid():Settings{};
        std::ifstream in(path,std::ios::binary);
        std::array<char,4097> bytes;
        in.read(bytes.data(),bytes.size());
        if (!in.eof() || in.bad()) return invalid();
        auto parsed=parse_settings({bytes.data(),size_t(in.gcount())});
        return parsed.valid?parsed:invalid();
    } catch (...) {return invalid();}
}
}
