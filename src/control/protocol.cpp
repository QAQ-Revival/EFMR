#include "protocol.h"
#include "menu/controller.h"
#include <array>
#include <charconv>
#include <cmath>
#include <span>
#include <type_traits>

namespace ef::control {
namespace {
constexpr std::array<std::string_view,19> errorNames{
    "", "malformed", "version", "too_long", "unknown_command", "not_ready", "stale", "not_found", "unsupported",
    "inactive", "unavailable", "range", "menu_disabled", "mods_hidden", "failed", "reload_failed", "too_large",
    "timeout", "closing"};
constexpr std::array<std::string_view,13> commandNames{
    "status","reload","mods","list","key","button","slider","hotkeys","files","play","pause","speed","diagnostics"};

bool valid_id(std::string_view id) {
    if (id.empty() || id.size()>MaxId) return false;
    for (char c:id)
        if (!((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='.' || c=='_' || c=='-')) return false;
    return true;
}
// Decimal without sign or leading zeros.
bool whole(std::string_view text,uint32_t &out) {
    if (text.empty() || text.size()>10 || (text.size()>1 && text.front()=='0')) return false;
    uint64_t n=0;
    for (char c:text) {
        if (c<'0' || c>'9') return false;
        n=n*10+uint64_t(c-'0');
    }
    if (n>UINT32_MAX) return false;
    out=uint32_t(n);
    return true;
}
bool real(std::string_view text,float &out) {
    if (text.empty() || text.size()>32) return false;
    const auto end=text.data()+text.size();
    const auto result=std::from_chars(text.data(),end,out,std::chars_format::general);
    return result.ec==std::errc{} && result.ptr==end && std::isfinite(out);
}

// One JSON value at a time. Invalid UTF-8 becomes U+FFFD.
class Writer {
    std::string out;
    bool comma{};
    void separate() {
        if (comma) out+=',';
        comma=true;
    }
    void quote(std::string_view s) {
        constexpr std::string_view hex="0123456789abcdef";
        out+='"';
        for (size_t i=0;i<s.size() && out.size()<=MaxReply;) {
            const auto c=uint8_t(s[i]);
            if (c<0x80) {
                if (c=='"' || c=='\\') {out+='\\';out+=char(c);}
                else if (c<0x20) {out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
                else out+=char(c);
                ++i;
                continue;
            }
            const size_t n=c>=0xf5?0:c>=0xf0?4:c>=0xe0?3:c>=0xc2?2:0;
            bool valid=n && i+n<=s.size();
            for (size_t k=1;valid && k<n;++k) valid=(uint8_t(s[i+k])&0xc0)==0x80;
            if (valid && n>2) {
                const auto d=uint8_t(s[i+1]);
                valid=!(c==0xe0 && d<0xa0) && !(c==0xed && d>=0xa0) && !(c==0xf0 && d<0x90) && !(c==0xf4 && d>=0x90);
            }
            if (!valid) {out+="\\ufffd";++i;continue;}
            out.append(s.substr(i,n));
            i+=n;
        }
        out+='"';
    }
public:
    struct Mark {size_t size;bool comma;};
    Mark mark() const {return {out.size(),comma};}
    void rewind(Mark m) {out.resize(m.size);comma=m.comma;}
    Writer &open(char brace) {separate();out+=brace;comma=false;return *this;}
    Writer &close(char brace) {out+=brace;comma=true;return *this;}
    Writer &key(std::string_view name) {separate();quote(name);out+=':';comma=false;return *this;}
    Writer &text(std::string_view value) {separate();quote(value);return *this;}
    Writer &null() {separate();out+="null";return *this;}
    Writer &boolean(bool value) {separate();out+=value?"true":"false";return *this;}
    Writer &integer(int64_t value) {
        separate();
        char buffer[24];
        out.append(buffer,std::to_chars(buffer,buffer+sizeof buffer,value).ptr);
        return *this;
    }
    Writer &number(float value) {
        if (!std::isfinite(value)) return null();
        separate();
        char buffer[32];
        out.append(buffer,std::to_chars(buffer,buffer+sizeof buffer,value).ptr);
        return *this;
    }
    Writer &number(double value,int precision) {
        if (!std::isfinite(value)) return null();
        separate();
        char buffer[48];
        out.append(buffer,std::to_chars(buffer,buffer+sizeof buffer,value,std::chars_format::fixed,precision).ptr);
        return *this;
    }
    template<class T> Writer &field(std::string_view name,T value) {
        key(name);
        if constexpr (std::is_same_v<T,bool>) return boolean(value);
        else if constexpr (std::is_same_v<T,float>) return number(value);
        else if constexpr (std::is_convertible_v<T,std::string_view>) return text(value);
        else return integer(int64_t(value));
    }
    size_t size() const {return out.size();}
    std::string take() {return std::move(out);}
};

Writer head(std::string_view id,bool ok) {
    Writer w;
    w.open('{').field("protocol",Protocol).field("id",id).field("ok",ok);
    return w;
}

void strings(Writer &w,std::span<const std::string> values) {
    w.open('[');
    for (const auto &value:values) {
        w.text(value);
        if (w.size()>MaxReply) break;
    }
    w.close(']');
}

void key_fields(Writer &w,size_t index,const auto &k) {
    w.open('{').field("index",index).field("scope",std::string_view(k.scope)).field("section",std::string_view(k.section))
     .field("type",std::string_view(k.type)).key("keys");
    strings(w,k.keys);
    w.key("back");
    strings(w,k.back);
    w.field("steps",k.steps).key("current");
    if (k.current>=0) w.integer(k.current);
    else w.null();
    w.field("on",k.on);
}

std::string_view event_name(const menu::Binding &b) {
    using enum menu::Event;
    switch (b.event) {
    case Toggle:return "toggle";
    case OpenAt:return "open_at";
    case Shortcut:return b.gate==menu::Gate::Active?"active_shortcut":"shortcut";
    case Primary:return "primary";
    case Secondary:return "secondary";
    case Hold:return "hold";
    case Move:return "move";
    case Accept:return "accept";
    case Alternate:return "alternate";
    case Close:return "close";
    }
    return {};
}

void action_json(Writer &w,const std::optional<Action> &action) {
    if (!action) {w.null();return;}
    static constexpr std::array<std::string_view,4> kinds{"set","cycle","copy","other"};
    w.open('{').key("writes").open('[');
    for (const auto &write:action->writes) {
        if (w.size()>MaxReply) break;
        w.open('{').field("variable",std::string_view(write.variable)).field("kind",kinds[write.kind]);
        if (write.kind==Write::Set || write.kind==Write::Cycle) w.field("operand",write.operand);
        w.field("value",write.value).close('}');
    }
    w.close(']').key("page");
    if (action->page) w.integer(*action->page);
    else w.null();
    w.field("close",action->close).field("run",action->run).close('}');
}
}

std::string_view error_name(Error error) {return errorNames[size_t(error)];}
std::string_view command_name(Command command) {return commandNames[size_t(command)];}

Parsed parse(std::string_view message) {
    Parsed out;
    auto &r=out.request;
    auto fail=[&](Error error) {out.error=error;return out;};
    if (message.size()>MaxRequest) return fail(Error::TooLong);
    if (message.ends_with("\r\n")) message.remove_suffix(2);
    else if (message.ends_with('\n')) message.remove_suffix(1);
    // Printable ASCII words separated by single spaces.
    std::array<std::string_view,8> words;
    size_t count=0,start=0;
    for (size_t i=0;i<=message.size();++i) {
        if (i<message.size()) {
            const auto c=uint8_t(message[i]);
            if (c!=' ' && (c<0x21 || c>0x7e)) return fail(Error::Malformed);
            if (c!=' ') continue;
        }
        if (i==start || count==words.size()) return fail(Error::Malformed);
        words[count++]=message.substr(start,i-start);
        start=i+1;
    }
    if (count>=2 && valid_id(words[1])) r.id=words[1];
    if (!words[0].starts_with("efmr/")) return fail(Error::Malformed);
    uint32_t version{};
    if (!whole(words[0].substr(5),version)) return fail(Error::Malformed);
    if (version!=Protocol) return fail(Error::Version);
    if (r.id.empty() || count<3) return fail(Error::Malformed);
    const auto name=words[2];
    const std::span<const std::string_view> args(words.data()+3,count-3);
    auto option=[&](size_t at,std::string_view flag) {
        if (args.size()==at) return true;
        if (args.size()!=at+1 || args[at]!=flag) return false;
        r.alternate=true;
        return true;
    };
    bool valid=false;
    if (name=="status" || name=="reload" || name=="list") {
        r.command=name=="status"?Command::Status:name=="reload"?Command::Reload:Command::List;
        valid=args.empty();
    } else if (name=="diagnostics") {
        r.command=Command::Diagnostics;
        valid=args.empty() || (args.size()==1 && (args[0]=="hunting" || args[0]=="probe"));
        if (args.size()==1) r.diagnostics=args[0]=="hunting"?DiagnosticPart::Hunting:DiagnosticPart::Probe;
    } else if (name=="hotkeys") {
        r.command=Command::Hotkeys;
        valid=args.empty();
    } else if (name=="files") {
        r.command=Command::Files;
        valid=args.size()==2 && whole(args[0],r.generation) && whole(args[1],r.target);
    } else if (name=="mods") {
        r.command=Command::Mods;
        valid=args.size()==1 && (args[0]=="show" || args[0]=="hide");
        r.alternate=valid && args[0]=="hide";
    } else if (name=="play" || name=="pause" || name=="speed") {
        r.command=name=="play"?Command::Play:name=="pause"?Command::Pause:Command::Speed;
        valid=args.size()==(name=="speed"?3:2) && whole(args[0],r.generation) && whole(args[1],r.target) &&
              (name!="speed" || real(args[2],r.value));
    } else if (name=="key") {
        r.command=Command::Key;
        valid=args.size()>=2 && whole(args[0],r.generation) && whole(args[1],r.target) && option(2,"back");
    } else if (name=="button") {
        r.command=Command::Button;
        valid=args.size()>=3 && whole(args[0],r.generation) && whole(args[1],r.target) &&
              whole(args[2],r.control) && option(3,"secondary");
    } else if (name=="slider") {
        r.command=Command::Slider;
        valid=args.size()==4 && whole(args[0],r.generation) && whole(args[1],r.target) &&
              whole(args[2],r.control) && real(args[3],r.value);
    } else return fail(Error::UnknownCommand);
    return valid?out:fail(Error::Malformed);
}

Error admit(const Request &request,const Status &status) {
    if (!status.ready) return Error::NotReady;
    if (request.command==Command::Files) return request.generation==status.generation?Error::None:Error::Stale;
    if (request.command!=Command::Key && request.command!=Command::Button && request.command!=Command::Slider &&
        request.command!=Command::Play && request.command!=Command::Pause && request.command!=Command::Speed)
        return Error::None;
    if (request.generation!=status.generation) return Error::Stale;
    if (status.hidden) return Error::ModsHidden;
    return Error::None;
}

Error animate(Scripts &scripts,const Request &request) {
    const auto index=request.target;
    if (index>=scripts.animations().size()) return Error::NotFound;
    switch (request.command) {
    case Command::Play:return scripts.play_animation(index)?Error::None:Error::Unavailable;
    case Command::Pause:return scripts.pause_animation(index,true)?Error::None:Error::Inactive;
    case Command::Speed:return scripts.speed_animation(index,request.value)?Error::None:Error::Range;
    default:return Error::Unsupported;
    }
}

ControlAction action(const Request &request) {
    ControlAction out;
    out.kind=request.command==Command::Key?ControlAction::Key:
             request.command==Command::Button?ControlAction::Button:ControlAction::Slider;
    out.target=request.target;
    out.control=request.control;
    out.alternate=request.alternate;
    out.value=request.value;
    return out;
}

Error outcome_error(ControlAction::Outcome outcome) {
    switch (outcome) {
    case ControlAction::Applied:return Error::None;
    case ControlAction::NotFound:return Error::NotFound;
    case ControlAction::Unsupported:return Error::Unsupported;
    case ControlAction::Inactive:return Error::Inactive;
    case ControlAction::Unavailable:return Error::Unavailable;
    case ControlAction::Range:return Error::Range;
    case ControlAction::MenuDisabled:return Error::MenuDisabled;
    default:return Error::Failed;
    }
}

std::string error_reply(std::string_view id,Error error) {
    return head(id,false).field("error",error_name(error)).close('}').take();
}

std::string done_reply(std::string_view id) {return head(id,true).close('}').take();}

std::string status_reply(std::string_view id,std::string_view version,const Status &s) {
    return head(id,true).field("version",version).field("ready",s.ready).field("generation",s.generation)
        .field("hidden",s.hidden).field("menuOnly",s.menuOnly).field("reloading",s.reloading)
        .field("scripts",s.scripts).field("nativeEntries",s.nativeEntries).field("fallbackPacks",s.fallbackPacks)
        .field("failures",s.failures).close('}').take();
}

std::string mods_reply(std::string_view id,bool hidden,bool changed) {
    return head(id,true).field("hidden",hidden).field("changed",changed).close('}').take();
}

std::string reload_reply(std::string_view id,const Reload &r) {
    if (!r.ok) return head(id,false).field("error",error_name(Error::ReloadFailed)).field("reason",r.reason)
        .field("generation",r.generation).close('}').take();
    auto w=head(id,true);
    w.field("generation",r.generation).field("scripts",r.scripts).field("nativeEntries",r.nativeEntries)
     .field("fallbackPacks",r.fallbackPacks).field("shaderConflicts",r.shaderConflicts)
     .field("failures",r.failures).field("unprovided",r.unprovided).key("ms").number(r.ms,1);
    return w.close('}').take();
}

std::string files_reply(std::string_view id,uint32_t generation,uint32_t offset,std::span<const std::string_view> files) {
    if (offset && offset>=files.size()) return error_reply(id,Error::Range);
    auto w=head(id,true);
    w.field("generation",generation).key("files").open('[');
    size_t next=offset;
    constexpr size_t tail=std::string_view("],\"next\":4294967295}").size();
    while (next<files.size() && next-offset<512) {
        const auto before=w.mark();
        w.text(files[next]);
        if (w.size()+tail>MaxReply) {
            if (next==offset) return error_reply(id,Error::TooLarge);
            w.rewind(before);
            break;
        }
        ++next;
    }
    w.close(']').key("next");
    if (next==files.size()) w.null();
    else w.integer(next);
    return w.close('}').take();
}

std::string hotkeys_reply(std::string_view id,uint32_t generation,bool hidden,const Hotkeys &s) {
    auto w=head(id,true);
    const auto &cam=s.camera;
    w.field("generation",generation).field("hidden",hidden).field("menuOnly",s.menuOnly).field("menu",s.menu)
     .field("outline",s.outline).field("hunting",s.hunting)
     .key("camera").open('{').field("present",cam.present).field("enabled",cam.enabled)
     .field("padToggle",cam.padToggle).field("dof",cam.dof).field("path",cam.path).key("pad").open('{');
    for (const auto &[name,value]:cam.pad) w.field(name,std::string_view(value));
    w.close('}').close('}').key("files").open('[');
    for (auto path:s.files) {
        w.text(path);
        if (w.size()>MaxReply) return error_reply(id,Error::TooLarge);
    }
    auto file=[&](std::optional<uint32_t> index) {
        w.key("file");
        if (index) w.integer(*index);
        else w.null();
    };
    w.close(']').key("keys").open('[');
    for (size_t i=0;i<s.keys.size();++i) {
        key_fields(w,i,s.keys[i]);
        file(s.keys[i].file);
        w.close('}');
        if (w.size()>MaxReply) return error_reply(id,Error::TooLarge);
    }
    w.close(']').key("menus").open('[');
    for (size_t i=0;i<s.menus.size();++i) {
        const auto &m=s.menus[i];
        w.open('{').field("index",i).field("scope",m.scope).field("section",m.section)
         .field("active",m.active).field("open",m.open).field("page",m.page);
        file(m.file);
        w.key("bindings").open('[');
        for (const auto &b:m.bindings) {
            w.open('{').field("event",event_name(b)).key("chords");
            strings(w,b.chords);
            if (b.event==menu::Event::Shortcut) w.field("page",b.page);
            if (b.event==menu::Event::Move) w.field("dx",b.step.x).field("dy",b.step.y);
            w.field("enabled",!hidden && b.enabled(m.active,m.open,m.character)).close('}');
            if (w.size()>MaxReply) return error_reply(id,Error::TooLarge);
        }
        w.close(']').close('}');
    }
    w.close(']').key("shortcuts").open('[');
    for (const auto &item:s.shortcuts) {
        w.open('{').field("id",std::string_view(item.id)).field("key",item.key).key("disabledBy");
        if (item.binding) w.open('{').field("menu",*item.index).field("binding",*item.binding).close('}');
        else if (item.index) w.open('{').field("key",*item.index).close('}');
        else if (!item.row.empty()) w.open('{').field("row",item.row).close('}');
        else w.null();
        w.close('}');
    }
    w.close(']').close('}');
    return w.size()>MaxReply?error_reply(id,Error::TooLarge):w.take();
}

namespace {
bool useful(const std::optional<Action> &action) {
    return action && (action->run || !action->writes.empty());
}

// Roll back complete items only. The compact pass reserves the closing
// brackets before accepting an item, including the empty menus array.
bool write_list(Writer &w,const Snapshot &snapshot,bool compact) {
    if (compact) {
        size_t total=snapshot.totalControls;
        if (!snapshot.truncated) {
            total=0;
            for (const auto &m:snapshot.menus) total+=m.controls.size();
        }
        w.field("truncated",true).field("totalKeys",snapshot.keys.size())
         .field("totalMenus",snapshot.menus.size()).field("totalControls",total);
    }
    if (!snapshot.animations.empty()) {
        w.key("animations").open('[');
        for (size_t i=0;i<snapshot.animations.size();++i) {
            const auto &track=snapshot.animations[i];
            const auto before=w.mark();
            w.open('{').field("index",i).field("source",std::string_view(track.source))
             .field("name",std::string_view(track.name)).field("group",std::string_view(track.group))
             .field("active",track.active).field("paused",track.paused).field("speed",track.speed).close('}');
            if (w.size()>(compact?MaxReply/4:MaxReply)) {
                if (!compact) return false;
                w.rewind(before);
                break;
            }
        }
        w.close(']');
    }
    w.key("keys").open('[');
    for (size_t i=0;i<snapshot.keys.size();++i) {
        const auto &k=snapshot.keys[i];
        if (compact && (k.type=="hold" || k.keys.empty())) continue;
        const auto before=w.mark();
        key_fields(w,i,k);
        w.key("variables").open('[');
        for (const auto &v:k.variables) {
            if (w.size()>MaxReply) break;
            w.open('{').field("name",std::string_view(v.name)).field("value",v.value).close('}');
        }
        w.close(']').close('}');
        if (w.size()+std::string_view("],\"menus\":[]}").size()>MaxReply) {
            if (!compact) return false;
            w.rewind(before);
        }
    }
    w.close(']').key("menus").open('[');
    for (size_t i=0;i<snapshot.menus.size();++i) {
        const auto &m=snapshot.menus[i];
        if (compact && !m.active) continue;
        const auto menuStart=w.mark();
        w.open('{').field("index",i).field("scope",std::string_view(m.scope)).field("section",std::string_view(m.section))
         .field("active",m.active).field("open",m.open).field("page",m.page).key("controls").open('[');
        const auto empty=w.size();
        for (const auto &c:m.controls) {
            if (compact && (!c.enabled || (!c.slider && !useful(c.primary) && !useful(c.secondary)))) continue;
            const auto before=w.mark();
            w.open('{').field("id",c.id).field("kind",c.slider?"slider":"button").key("page");
            if (c.page) w.integer(*c.page);
            else w.null();
            w.key("image");
            if (c.image.empty()) w.null();
            else w.text(c.image);
            w.field("enabled",c.enabled);
            if (c.slider) {
                w.field("variable",std::string_view(c.variable)).field("value",c.value)
                 .field("min",c.min).field("max",c.max);
            } else {
                w.key("primary");
                action_json(w,c.primary);
                w.key("secondary");
                action_json(w,c.secondary);
            }
            w.close('}');
            if (w.size()+4>MaxReply) {
                if (!compact) return false;
                w.rewind(before);
                // No control can fit in less than 90 bytes.
                if (w.size()+90>MaxReply) break;
            }
        }
        if (compact && w.size()==empty) {w.rewind(menuStart);continue;}
        w.close(']').close('}');
        if (w.size()+2>MaxReply) return false;
    }
    w.close(']').close('}');
    return true;
}
}

std::string list_reply(std::string_view id,uint32_t generation,const Snapshot &snapshot) {
    auto w=head(id,true);
    w.field("generation",generation);
    const auto start=w.mark();
    if (!snapshot.truncated && write_list(w,snapshot,false)) return w.take();
    // Reuse the same allocation when escaped strings or action details
    // put an otherwise small list over the limit.
    w.rewind(start);
    if (!write_list(w,snapshot,true)) return error_reply(id,Error::TooLarge);
    return w.take();
}

std::string settled_line(std::string_view requests,const Reload &r) {
    std::string line="Reload settled request=";
    line.append(requests);
    auto add=[&](std::string_view name,uint64_t value) {
        line+=' ';
        line.append(name);
        line+='=';
        line+=std::to_string(value);
    };
    add("ok",r.ok);
    if (!r.ok) {
        line+=" reason=";
        line.append(r.reason);
        add("generation",r.generation);
        return line;
    }
    add("generation",r.generation);
    add("scripts",r.scripts);
    add("nativeEntries",r.nativeEntries);
    add("fallbackPacks",r.fallbackPacks);
    add("shaderConflicts",r.shaderConflicts);
    add("failures",r.failures);
    add("unprovided",r.unprovided);
    char buffer[48];
    line+=" ms=";
    line.append(buffer,std::to_chars(buffer,buffer+sizeof buffer,std::isfinite(r.ms)?r.ms:0.0,
                                      std::chars_format::fixed,1).ptr);
    return line;
}
}
