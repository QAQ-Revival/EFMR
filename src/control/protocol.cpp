#include "protocol.h"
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
constexpr std::array<std::string_view,7> commandNames{"status","reload","mods","list","key","button","slider"};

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
        for (size_t i=0;i<s.size();) {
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

void action_json(Writer &w,const std::optional<Action> &action) {
    if (!action) {w.null();return;}
    static constexpr std::array<std::string_view,4> kinds{"set","cycle","copy","other"};
    w.open('{').key("writes").open('[');
    for (const auto &write:action->writes) {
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
    } else if (name=="mods") {
        r.command=Command::Mods;
        valid=args.size()==1 && (args[0]=="show" || args[0]=="hide");
        r.alternate=valid && args[0]=="hide";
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
    if (request.command!=Command::Key && request.command!=Command::Button && request.command!=Command::Slider)
        return Error::None;
    if (request.generation!=status.generation) return Error::Stale;
    if (status.hidden) return Error::ModsHidden;
    return Error::None;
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

std::string list_reply(std::string_view id,uint32_t generation,const Snapshot &snapshot) {
    auto w=head(id,true);
    w.field("generation",generation).key("keys").open('[');
    for (size_t i=0;i<snapshot.keys.size() && w.size()<=MaxReply;++i) {
        const auto &k=snapshot.keys[i];
        w.open('{').field("index",i).field("scope",std::string_view(k.scope)).field("section",std::string_view(k.section))
         .field("type",std::string_view(k.type)).key("keys").open('[');
        for (const auto &chord:k.keys) w.text(chord);
        w.close(']').key("back").open('[');
        for (const auto &chord:k.back) w.text(chord);
        w.close(']').field("steps",k.steps).key("current");
        if (k.current>=0) w.integer(k.current);
        else w.null();
        w.field("on",k.on).key("variables").open('[');
        for (const auto &v:k.variables) w.open('{').field("name",std::string_view(v.name)).field("value",v.value).close('}');
        w.close(']').close('}');
    }
    w.close(']').key("menus").open('[');
    for (size_t i=0;i<snapshot.menus.size() && w.size()<=MaxReply;++i) {
        const auto &m=snapshot.menus[i];
        w.open('{').field("index",i).field("scope",std::string_view(m.scope)).field("section",std::string_view(m.section))
         .field("active",m.active).field("open",m.open).field("page",m.page).key("controls").open('[');
        for (const auto &c:m.controls) {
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
        }
        w.close(']').close('}');
    }
    w.close(']').close('}');
    if (w.size()>MaxReply) return error_reply(id,Error::TooLarge);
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
