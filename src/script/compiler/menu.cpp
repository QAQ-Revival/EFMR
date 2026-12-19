#include "compiler.h"
#include "script/key_latch.h"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace ef::script {
namespace {
float scalar(SV text) {
    float n{};
    const auto end=text.data()+text.size();
    auto result=std::from_chars(text.data(),end,n);
    if (result.ec!=std::errc{} || result.ptr!=end || !std::isfinite(n)) throw Fault{"invalid menu number"};
    return n;
}
u32 index(SV text) {
    const auto n=number(text);
    if (n<0) throw Fault{"invalid menu index"};
    return u32(n);
}
menu::Rect rectangle(const std::vector<string> &args,size_t i) {
    menu::Rect rect{scalar(args[i]),scalar(args[i+1]),scalar(args[i+2]),scalar(args[i+3])};
    if (rect.width<=0 || rect.height<=0) throw Fault{"invalid menu area"};
    return rect;
}
void binding(menu::Definition &menu,SV name,const std::vector<string> &args) {
    using enum ef::menu::Event;
    using Gate=ef::menu::Gate;
    auto &b=menu.bindings.emplace_back();
    b.gate=Gate::Open;
    size_t begin=0;
    if (name=="toggle") {b.event=Toggle;b.gate=Gate::Active;}
    else if (name=="primary") b.event=Primary;
    else if (name=="secondary") b.event=Secondary;
    else if (name=="hold") b.event=Hold;
    else if (name=="accept") b.event=Accept;
    else if (name=="alternate") b.event=Alternate;
    else if (name=="close") b.event=Close;
    else if ((name=="shortcut" || name=="active_shortcut") && args.size()>=2) {
        b.event=Shortcut;b.gate=name=="shortcut"?Gate::Character:Gate::Active;b.page=index(args[0]);begin=1;
    } else if (name=="move" && args.size()>=3) {
        b.event=Move;b.step={scalar(args[0]),scalar(args[1])};begin=2;
    } else throw Fault{"invalid menu binding"};
    b.chords.assign(args.begin()+begin,args.end());
    if (std::any_of(b.chords.begin(),b.chords.end(),[](const auto &s){return s.empty();})) throw Fault{"empty menu binding"};
    follow_pad_layout(b.chords);
}
}

void Compiler::load_menu(const File &file,const Section &section) {
    menu::Definition model;
    model.owner=Id(program.menus.size()+1);
    model.design={1920,1080};
    Id enabled{},character{};
    constexpr std::array<SV,6> outputKeys{"state_open","state_page","state_held","state_pad","state_pad_x","state_pad_y"};
    std::array<Id,outputKeys.size()> outputs{};
    bool hasBounds=false,hasCanvas=false;
    std::vector<Id> variables;
    std::unordered_map<Id,Id> fields;
    std::unordered_map<string,Id> actions;
    auto field=[&](const string &n) {
        if (!n.starts_with('$') || n.size()==1) throw Fault{"expected menu variable"};
        const auto id=resolve(n);
        auto [it,added]=fields.try_emplace(id,Id(variables.size()));
        if (added) variables.push_back(id);
        return it->second;
    };
    auto action=[&](const string &name) {
        if (name=="none") return menu::none;
        if (!name.starts_with("nativeaction")) throw Fault{"invalid menu action"};
        auto [it,added]=actions.try_emplace(name,Id(model.actions.size()));
        if (!added) return it->second;
        auto found=std::find_if(file.sections.begin(),file.sections.end(),[&](auto &s){return s.name==name;});
        if (found==file.sections.end()) throw Fault{"unknown menu action"};
        auto &a=model.actions.emplace_back();
        for (auto &line:found->lines) {
            if (a.command!=menu::none) throw Fault{"menu run must be last"};
            auto [key,value]=pair_of(lower(line));
            auto args=split(value);
            if (key=="run" && value.starts_with("commandlist") && args.size()==1) {
                a.command=resolve(value);
                program.menuCommands.push_back(a.command);
                program.stats.features.menuActions=true;
            } else if (key=="page") a.page=index(value);
            else if (key=="close" && value=="1") a.close=true;
            else if (key=="set" && args.size()==2) a.fields.push_back({field(args[0]),scalar(args[1])});
            else if (key=="cycle" && args.size()==2 && index(args[1])>0)
                a.fields.push_back({field(args[0]),menu::Cycle{index(args[1])}});
            else if (key=="copy" && (args.size()==2 || args.size()==4 || args.size()==6)) {
                menu::Copy copy{field(args[1])};
                if (args.size()>=4) {copy.gain=scalar(args[2]);copy.offset=scalar(args[3]);}
                if (args.size()==6) {copy.low=scalar(args[4]);copy.high=scalar(args[5]);}
                if (copy.low>copy.high) throw Fault{"menu clamp range"};
                a.fields.push_back({field(args[0]),copy});
            } else if (key=="aspect" && args.size()==2)
                a.fields.push_back({field(args[0]),menu::Aspect{scalar(args[1])}});
            else if ((key=="wheel" || key=="unwheel") && args.size()==4)
                a.fields.push_back({field(args[0]),menu::Wheel{field(args[1]),field(args[2]),field(args[3]),key=="unwheel"}});
            else throw Fault{"unsupported menu action"};
        }
        return it->second;
    };
    auto coordinates=[&](const std::vector<string> &args) {
        std::array<Id,4> out;
        for (size_t i=0;i<out.size();++i) {
            if (args[i].empty()) throw Fault{"missing rectangle expression"};
            out[i]=expression(args[i]);
        }
        return out;
    };
    menu::Control *last=nullptr;
    for (const auto &line:section.lines) {
        auto [key,value]=pair_of(lower(line));
        const auto args=split(value);
        if (key=="visible_if" || key=="enabled_if" || key=="offset" || key=="clip" || key=="tooltip") {
            if (!last || value.empty()) throw Fault{"menu style without a control"};
            program.stats.features.menuVisuals=true;
            if (key=="visible_if" && last->visibleIf==menu::none) last->visibleIf=expression(value);
            else if (key=="enabled_if" && last->enabledIf==menu::none) last->enabledIf=expression(value);
            else if (key=="offset" && last->dx==menu::none && args.size()==2 && !args[0].empty() && !args[1].empty()) {
                last->dx=expression(args[0]);last->dy=expression(args[1]);
            } else if (key=="clip" && !last->clip && args.size()==4)
                last->clip=menu::Area{rectangle(args,0),menu::Unit::Pixels};
            else if (key=="tooltip" && !last->tooltip && args.size()==6 && args[0].starts_with("resource")) {
                const auto delay=scalar(args[5]);
                if (delay<0 || (last->primary==menu::none && last->secondary==menu::none && !last->pad && !last->slider))
                    throw Fault{"invalid menu tooltip"};
                last->tooltip=menu::Tooltip{resolve(args[0]),{rectangle(args,1),menu::Unit::Pixels},delay};
            } else throw Fault{"invalid or duplicate menu style"};
            continue;
        }
        last=nullptr;
        if (key.starts_with("state_")) {
            const auto found=std::find(outputKeys.begin(),outputKeys.end(),key);
            if (found==outputKeys.end() || args.size()!=1 || value.size()<2 || value.front()!='$' ||
                value.find_first_of(" \t,[]()+*/=<>!")!=string::npos) throw Fault{"invalid menu state output"};
            auto &id=outputs[found-outputKeys.begin()];
            if (id) throw Fault{"duplicate menu state output"};
            id=resolve(value);
            program.stats.features.menuState=true;
            continue;
        }
        if (key=="active_shortcut" || key=="cursor_bounds" || key=="drag") program.stats.features.menuInput=true;
        if (key=="active") enabled=expression(value);
        else if (key=="character") character=expression(value);
        else if (key=="page") model.firstPage=index(value);
        else if (key=="design" && args.size()==2) model.design={scalar(args[0]),scalar(args[1])};
        else if (key=="canvas" && args.size()==4 && !hasCanvas) {
            hasCanvas=true;
            const bool literal=std::all_of(args.begin(),args.end(),[](const auto &part) {
                float n{};
                const auto end=part.data()+part.size();
                return !part.empty() && std::from_chars(part.data(),end,n).ptr==end;
            });
            if (literal) model.canvas={rectangle(args,0),menu::Unit::Normalized};
            else {
                program.stats.features.menuVisuals=true;
                model.canvasExpressions=coordinates(args);
            }
        } else if (key=="tooltip_default" && args.size()==5 && !model.defaultTip && args[0].starts_with("resource")) {
            program.stats.features.menuVisuals=true;
            model.defaultTip=menu::Tooltip{resolve(args[0]),{rectangle(args,1),menu::Unit::Pixels},0};
        }
        else if (key=="aspect") model.aspect=scalar(value);
        else if (key=="cursor" && args.size()==2) model.padStart={scalar(args[0]),scalar(args[1])};
        else if (key=="cursor_bounds" && args.size()==4 && !hasBounds) {
            model.padMin={scalar(args[0]),scalar(args[1])};model.padMax={scalar(args[2]),scalar(args[3])};
            if (model.padMin.x>model.padMax.x || model.padMin.y>model.padMax.y)
                throw Fault{"invalid menu cursor bounds"};
            hasBounds=true;
        } else if (key=="panel" || key=="button" || key=="slider" || key=="opener" || key=="screen_opener" || key=="drag") {
            const bool opener=key=="opener" || key=="screen_opener";
            const size_t off=opener?0:1;
            if ((opener && args.size()!=5) || (key=="panel" && args.size()!=6) ||
                (key=="button" && args.size()!=7 && args.size()!=8) ||
                (key=="drag" && args.size()!=10 && args.size()!=11) ||
                (key=="slider" && args.size()!=9 && args.size()!=10)) throw Fault{"invalid menu control"};
            menu::Control c;
            c.id=Id(model.controls.size()+1);
            if (key=="screen_opener") {
                model.screenOpener=coordinates(args);
                program.stats.features.screenOpener=true;
            } else c.area={rectangle(args,off),menu::Unit::Pixels};
            if (!opener && args[0]!="*") c.page=index(args[0]);
            if (args[off+4]!="none") {
                if (!args[off+4].starts_with("resource")) throw Fault{"expected menu image"};
                c.image=resolve(args[off+4]);
            }
            if (key=="button") {
                c.primary=action(args[6]);
                if (args.size()==8) c.secondary=action(args[7]);
            } else if (key=="drag") {
                c.pad=menu::DragPad{field(args[6]),field(args[7]),field(args[8])};
                if (c.pad->x==c.pad->y || c.pad->held==c.pad->x || c.pad->held==c.pad->y)
                    throw Fault{"duplicate menu drag variable"};
                c.primary=action(args[9]);
                if (args.size()==11) c.secondary=action(args[10]);
            } else if (key=="slider") {
                const auto origin=scalar(args[7]),length=scalar(args[8])-origin;
                const auto inset=args.size()==10?scalar(args[9]):0.f;
                if (!std::isfinite(length) || !length || inset<0 || inset>=.5f) throw Fault{"invalid menu slider"};
                c.slider=menu::Slider{field(args[6]),origin,length,inset};
            }
            if (opener) {
                if (model.opener) throw Fault{"duplicate menu opener"};
                c.id=0;model.opener=c;
            } else {
                model.controls.push_back(c);
                last=&model.controls.back();
            }
        } else binding(model,key,args);
    }
    if (!enabled || model.controls.empty() || model.design.x<=0 || model.design.y<=0)
        throw Fault{"incomplete native menu"};
    if (!hasBounds) model.padMax=model.design;
    model.padStart.x=std::clamp(model.padStart.x,model.padMin.x,model.padMax.x);
    model.padStart.y=std::clamp(model.padStart.y,model.padMin.y,model.padMax.y);
    auto ensure=[&](menu::Event type,menu::Gate gate,string key) {
        if (std::none_of(model.bindings.begin(),model.bindings.end(),[&](auto &b){return b.event==type;}))
            model.bindings.push_back({type,gate,{std::move(key)}});
    };
    if (model.opener) ensure(menu::Event::OpenAt,menu::Gate::Character,"lbutton");
    ensure(menu::Event::Primary,menu::Gate::Open,"lbutton");
    ensure(menu::Event::Secondary,menu::Gate::Open,"rbutton");
    ensure(menu::Event::Close,menu::Gate::Open,"escape");
    if (!model.opener && std::none_of(model.bindings.begin(),model.bindings.end(),[](auto &b) {
        return b.event==menu::Event::Toggle || b.event==menu::Event::Shortcut;
    })) throw Fault{"menu has no open binding"};
    program.stats.features.menu=true;
    program.menus.push_back({menu::Controller(std::move(model)),std::move(variables),enabled,character});
    program.menus.back().outputs=outputs;
    program.menus.back().scope=file.ns;
    program.menus.back().section=section.name;
    program.menus.back().source={sourceFile,section.header};
}
} // namespace ef::script
