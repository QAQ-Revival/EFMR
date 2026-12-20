#include "camera_settings.h"
#include "script/virtual_key.h"
#include <charconv>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <windows.h>

namespace ef::camera {
namespace {
std::string_view trim(std::string_view s) {
    const auto start=s.find_first_not_of(" \t\r");
    return start==s.npos?std::string_view{}:s.substr(start,s.find_last_not_of(" \t\r")-start+1);
}
constexpr const char *defaults[KeyCount]={"w","s","a","d","space","control","q","e","shift","home","f6","",
    "prior","next","subtract","add","insert","end","delete"};

struct Range {std::string_view name;float low,high;float Speeds::*field;};
constexpr Range ranges[]={
    {"move_speed",0,1000,&Speeds::move},{"turn_speed",0,720,&Speeds::turn},{"roll_speed",0,720,&Speeds::roll},
    {"wheel_zoom",1,10,&Speeds::wheel},{"mouse_turn",0,10,&Speeds::mouse}};
// Range of fov, in degrees, above the low end.
constexpr float minGlobalFov=10;

bool number(std::string_view text,float low,float high,float &out) {
    float value{};
    const auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),value);
    if (ec!=std::errc{} || end!=text.data()+text.size() || !std::isfinite(value) || value<=low || value>high) return false;
    out=value;
    return true;
}
bool flag(std::string_view value,bool &out) {
    if (value!="on" && value!="off") return false;
    out=value=="on";
    return true;
}
template<class T,size_t N>
bool choice(std::string_view text,const std::string_view (&names)[N],T &out) {
    if (text.empty()) return false;
    for (size_t i=0;i<N;++i) if (text==names[i]) {
        out=static_cast<T>(i);
        return true;
    }
    return false;
}
bool chord(std::string_view value,pad::Bindings &bindings) {
    const auto plus=value.find('+');
    auto &keys=bindings.chord;
    return plus!=value.npos && choice(value.substr(0,plus),pad::names,keys[0]) &&
        choice(value.substr(plus+1),pad::names,keys[1]) && keys[0] && keys[1] && keys[0]!=keys[1];
}
// A blur amount, 0 included.
bool blur(std::string_view value,float &out) {
    if (value!="0") return number(value,0,maxBlur,out);
    out=0;
    return true;
}
}

Settings::Settings() {
    for (unsigned k=0;k<KeyCount;++k) {
        keys[k]=virtual_key(defaults[k]);
        names[k]=defaults[k];
    }
    hold=defaults[Hold];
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
    // One bit per key, then enabled, pad_toggle, the speeds, follow, fov, the
    // depth of field and the keyframes.
    constexpr uint64_t enabledBit=1ull<<KeyCount,padBit=enabledBit<<1,speedBit=padBit<<1;
    constexpr uint64_t followBit=speedBit<<std::size(ranges),fovBit=followBit<<1,dofBit=fovBit<<1;
    constexpr uint64_t focusBit=dofBit<<1,nearBit=focusBit<<1,farBit=nearBit<<1,bandBit=farBit<<1;
    constexpr uint64_t pathBit=bandBit<<1,segmentBit=pathBit<<1,loopBit=segmentBit<<1,easeBit=loopBit<<1;
    constexpr uint64_t chordBit=easeBit<<1,moveBit=chordBit<<1,turnBit=moveBit<<1,actionBit=turnBit<<1;
    constexpr uint64_t modeBit=actionBit<<pad::Count,subjectBit=modeBit<<1,targetBit=subjectBit<<1;
    static_assert(targetBit);
    uint64_t seen{};
    while (!text.empty()) {
        const auto end=text.find('\n');
        auto line=trim(text.substr(0,end));
        text.remove_prefix(end==text.npos?text.size():end+1);
        if (line.empty() || line.front()==';' || line.front()=='#') continue;
        if (!section && line=="[camera]") {section=true;continue;}
        const auto eq=line.find('=');
        if (!section || eq==line.npos) return invalid;
        const auto key=trim(line.substr(0,eq)),value=trim(line.substr(eq+1));
        uint64_t bit{};
        bool ok=true;
        if (key=="enabled") {bit=enabledBit;ok=flag(value,s.enabled);}
        else if (key=="pad_toggle") {bit=padBit;ok=flag(value,s.padToggle);}
        else if (key=="pad_chord") {bit=chordBit;ok=chord(value,s.pad);}
        else if (key=="pad_move") {bit=moveBit;ok=choice(value,pad::sticks,s.pad.move);}
        else if (key=="pad_turn") {bit=turnBit;ok=choice(value,pad::sticks,s.pad.turn);}
        else if (key.starts_with("pad_")) {
            const auto i=std::find(std::begin(pad::fields),std::end(pad::fields),key)-pad::fields;
            if (i==pad::Count) return invalid;
            bit=actionBit<<i;
            ok=choice(value,pad::names,s.pad.buttons[i]);
        }
        else if (key=="follow") {bit=followBit;ok=flag(value,s.follow);}
        else if (key=="fov") {
            bit=fovBit;
            if (value=="off") s.fov=0;
            else ok=number(value,minGlobalFov,maxFov,s.fov);
        }
        else if (key=="dof") {bit=dofBit;ok=flag(value,s.dof);}
        else if (key=="dof_focus") {
            bit=focusBit;
            if (value=="auto") s.dofFocus=0;
            else ok=number(value,0,maxFocus,s.dofFocus) && s.dofFocus>=minFocus;
        }
        else if (key=="dof_near") {bit=nearBit;ok=blur(value,s.dofNear);}
        else if (key=="dof_far") {bit=farBit;ok=blur(value,s.dofFar);}
        else if (key=="dof_band") {bit=bandBit;ok=number(value,0,1,s.dofBand);}
        else if (key=="path") {bit=pathBit;ok=flag(value,s.path);}
        else if (key=="path_mode") {
            bit=modeBit;
            s.dollyZoom=value=="dolly_zoom";
            ok=s.dollyZoom || value=="normal";
        }
        else if (key=="path_subject_distance") {
            bit=subjectBit;
            ok=number(value,0,maxFocus,s.pathSubjectDistance) && s.pathSubjectDistance>=minFocus;
        }
        else if (key=="path_target_fov") {
            bit=targetBit;
            ok=number(value,0,maxFov,s.pathTargetFov) && s.pathTargetFov>=minFov;
        }
        else if (key=="path_segment") {
            bit=segmentBit;
            ok=number(value,0,maxSegment,s.pathSegment) && s.pathSegment>=minSegment;
        }
        else if (key=="path_loop") {bit=loopBit;ok=flag(value,s.pathLoop);}
        else if (key=="path_ease") {bit=easeBit;ok=flag(value,s.pathEase);}
        else if (const auto r=std::find_if(std::begin(ranges),std::end(ranges),[&](const Range &x) {return x.name==key;});
                 r!=std::end(ranges)) {
            bit=speedBit<<(r-ranges);
            ok=number(value,r->low,r->high,s.speeds.*r->field);
        } else {
            const auto k=unsigned(std::find(std::begin(actionNames),std::end(actionNames),key)-actionNames);
            if (k==KeyCount) return invalid;
            bit=1ull<<k;
            if (value=="off") s.keys[k]=0;
            else {
                // F10 reloads the runtime. 255 is a character with no key on this layout.
                const int code=virtual_key(value);
                ok=code && code!=255 && code!=VK_F10;
                s.keys[k]=code;
            }
            const auto name=value.starts_with("vk_")?value.substr(3):value;
            s.names[k]=s.keys[k]?name:"";
            if (k==Toggle) s.toggle=s.names[k];
            if (k==Hold) {s.hold=s.names[k];s.holdExplicit=true;}
        }
        if (!ok || (seen&bit)) return invalid;
        seen|=bit;
    }
    if (!section) return invalid;
    if (s.pad.move!=pad::Stick::Off && s.pad.move==s.pad.turn) return invalid;
    uint32_t assigned{};
    for (auto button:s.pad.buttons) if (button!=pad::Off) {
        if (assigned&(1u<<button)) return invalid;
        assigned|=1u<<button;
    }
    // Without the depth of field or the keyframes their keys stay free for
    // other actions.
    auto unbind=[&](const auto &keys) {
        for (const auto k:keys) {
            s.keys[k]=0;
            s.names[k].clear();
        }
    };
    if (!s.dof) unbind(dofKeys);
    if (!s.path) unbind(pathKeys);
    for (unsigned a=0;a<KeyCount;++a)
        for (unsigned b=a+1;b<KeyCount;++b) if (s.keys[a] && s.keys[a]==s.keys[b]) return invalid;
    return s;
}

Settings read_settings(const std::filesystem::path &base,const Settings &previous) noexcept {
    auto invalid=[&] {
        auto kept=previous;
        kept.valid=false;
        return kept;
    };
    try {
        const auto path=base/"efmr-camera.ini";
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
