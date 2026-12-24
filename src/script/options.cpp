#include "options.h"
#include "replace_file.h"
#include "efmi/rules.h"
#include "syntax.h"
#include "vulkan/slot.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iterator>
#include <set>
#include <windows.h>

namespace ef {
namespace {
// Canonical names only. The options, script claims and the control pipe
// compare names, so aliases for a physical key would defeat arbitration.
bool shortcut_key(std::string_view name,bool reload,bool hunting) {
    if (hunting && name.starts_with("ctrl ")) name.remove_prefix(5);
    if (name.size()==1) return (name[0]>='a' && name[0]<='z') || (name[0]>='0' && name[0]<='9');
    if (name.starts_with("f") && name[1]!='0') {
        const int f=vk::slot_of(name,"f");
        return f>=1 && f<=24 && (reload || f!=10);
    }
    if (name.size()==7 && name.starts_with("numpad") && name.back()>='0' && name.back()<='9') return true;
    constexpr std::string_view other[]={"left","right","up","down","home","end","insert","delete","prior","next",
                                        "add","subtract","multiply","divide","decimal","numpad_enter"};
    return std::find(std::begin(other),std::end(other),name)!=std::end(other);
}
}

NativeOptions read_options(const std::filesystem::path &base,const NativeOptions &previous) {
    const auto file=base/"efmr-options.ini";
    std::error_code ec;
    if (!std::filesystem::exists(file,ec) && !ec) return {};
    auto invalid=[&] {
        auto saved=previous;
        saved.valid=false;
        return saved;
    };
    std::array<char,4097> bytes;
    std::ifstream in(file,std::ios::binary);
    in.read(bytes.data(),bytes.size());
    if (!in.eof() || in.bad() || !in.gcount() ||
        !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),int(in.gcount()),nullptr,0)) return invalid();
    std::string_view text(bytes.data(),size_t(in.gcount()));
    if (text.find('\0')!=text.npos) return invalid();
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    NativeOptions selected;
    bool section=false;
    std::set<std::string> seen;
    while (!text.empty()) {
        const auto end=text.find('\n');
        auto line=script::trim(text.substr(0,end));
        text.remove_prefix(end==text.npos?text.size():end+1);
        if (line.empty() || line.front()==';' || line.front()=='#') continue;
        if (!section && line=="[native]") {section=true;continue;}
        const auto eq=line.find('=');
        if (!section || eq==line.npos) return invalid();
        const auto key=script::trim(line.substr(0,eq)),value=script::trim(line.substr(eq+1));
        if (!seen.insert(key).second) return invalid();
        auto *binding=key=="reload_key"?&selected.reloadKey:key=="capture_key"?&selected.captureKey:
                      key=="skip_key"?&selected.skipKey:key=="hud_key"?&selected.hudKey:
                      key=="mods_key"?&selected.modsKey:key=="outline_key"?&selected.outlineKey:nullptr;
        if (binding) {
            if (value=="off" && key!="reload_key") binding->clear();
            else if (shortcut_key(value,key=="reload_key",key=="capture_key" || key=="skip_key")) *binding=value;
            else return invalid();
            continue;
        }
        constexpr std::string_view colorKey="outline_color",widthKey="outline_width";
        const bool color=key.starts_with(colorKey);
        if (color || key.starts_with(widthKey)) {
            const auto suffix=std::string_view(key).substr((color?colorKey:widthKey).size());
            NativeOptions::Outline *slot=nullptr;
            if (!suffix.empty()) {
                if (suffix.size()!=2 || suffix[0]!='_' || suffix[1]<'1' || suffix[1]>'4') return invalid();
                slot=&selected.outlineSlots[suffix[1]-'1'];
                if (value=="inherit") continue;
            }
            if (color) {
                uint32_t rgb{};
                const auto [end,ec]=std::from_chars(value.data(),value.data()+value.size(),rgb,16);
                if (value.size()!=6 || ec!=std::errc{} || end!=value.data()+value.size()) return invalid();
                if (slot) slot->color=rgb;
                else selected.outlineColor=rgb;
            } else {
                float width{};
                const auto [end,ec]=std::from_chars(value.data(),value.data()+value.size(),width);
                if (ec!=std::errc{} || end!=value.data()+value.size() || !(width>0 && width<=1)) return invalid();
                if (slot) slot->width=width;
                else selected.outlineWidth=width;
            }
            continue;
        }
        if (key=="squad_rain" || key=="squad_wet" || key=="squad_wet_global" || key=="squad_snow") {
            float strength=-1;
            if (value!="off") {
                const auto [end,ec]=std::from_chars(value.data(),value.data()+value.size(),strength);
                if (ec!=std::errc{} || end!=value.data()+value.size() || !(strength>=0 && strength<=1)) return invalid();
            }
            (key=="squad_rain"?selected.squadRain:key=="squad_wet"?selected.squadWet:
             key=="squad_wet_global"?selected.squadWetGlobal:selected.squadSnow)=strength;
            continue;
        }
        if (key=="texture_max_size") {
            if (value=="off") selected.textureMaxSize=0;
            else if (value=="1024" || value=="2048" || value=="4096") selected.textureMaxSize=unsigned(std::stoul(std::string(value)));
            else return invalid();
            continue;
        }
        if (value!="on" && value!="off") return invalid();
        const bool enabled=value=="on";
        if (key=="glow") selected.glow=enabled;
        else if (key=="rain") selected.rain=enabled;
        else if (key=="translucency") selected.translucency=enabled;
        else if (key=="menu") selected.menu=enabled;
        else if (key=="proportions") selected.proportions=enabled;
        else if (key=="no_fade") selected.noFade=enabled;
        else if (key=="radial_blur") selected.radialBlur=enabled;
        else if (key=="lod0") selected.lod0=enabled;
        else if (key=="block_log_upload") selected.blockLogUpload=enabled;
        else if (key=="menu_only") selected.menuOnly=enabled;
        else if (key=="outline") selected.outline=enabled;
        else return invalid();
    }
    return seen.empty()?invalid():selected;
}

bool save_option(const std::filesystem::path &base,std::string_view key,std::string_view value) {
    const auto file=base/"efmr-options.ini";
    std::error_code ec;
    std::string text;
    if (std::filesystem::exists(file,ec)) {
        if (!read_options(base,{}).valid) return false;
        std::ifstream in(file,std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in),{});
        if (in.bad()) return false;
    } else if (ec) return false;
    else text="[native]\r\n";
    const std::string_view newline=text.find("\r\n")!=text.npos?"\r\n":"\n";
    constexpr std::string_view blank=" \t\r";
    bool found=false;
    for (size_t at=0;at<text.size() && !found;) {
        const auto end=std::min(text.find('\n',at),text.size());
        const std::string_view line(text.data()+at,end-at);
        const auto eq=line.find('=');
        if (eq!=line.npos && script::trim(line.substr(0,eq))==key) {
            // read_options accepted the line, so the value is not empty.
            const auto from=line.find_first_not_of(blank,eq+1),to=line.find_last_not_of(blank)+1;
            text.replace(at+from,to-from,value);
            found=true;
        }
        at=end+1;
    }
    if (!found) {
        if (!text.ends_with('\n')) text+=newline;
        text.append(key).append("=").append(value).append(newline);
    }
    return text.size()<=4096 && replace_file(file,text);
}
}
