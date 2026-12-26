#include "machine.h"
#include <algorithm>

namespace ef::script {
void Machine::palette_command(Id id,bool draw,unsigned depth) {
    if (input || out || drawing || menuTransaction) throw Fault{"palette outside Present"};
    if (!options.menu) return;
    auto &p=program.palettes.at(id);
    if (p.editing) throw Fault{"recursive palette"};
    using enum PaletteBindings::Field;
    auto number=[&](auto key){return read(p.ids[key]);};
    auto put=[&](auto key,float value){set(p.ids[key],value);};
    auto rect=[&](auto x,auto y,auto w,auto h) {
        return menu::Rect{number(x),number(y),number(w),number(h)};
    };
    if (!draw) {
        if (number(Context)!=number(Previous)) {
            put(Drag,0);put(Mode,0);put(Previous,number(Context));
        }
        put(Active,2);
        const auto r=menu::palette_layout(rect(MainX,MainY,MainW,MainH),number(Aspect));
        put(X,r.x);put(Y,r.y);put(W,r.width);put(H,r.height);
        return;
    }

    if (p.lastFrame==frameNo) return;
    if (!frame.focused || p.lastFrame+1!=frameNo) put(Drag,0);
    p.lastFrame=frameNo;
    auto state=[&] {
        menu::Palette s;
        s.area=rect(X,Y,W,H);s.aspect=number(Aspect);
        s.hue=number(Hue);s.saturation=number(Saturation);s.value=number(Value);s.glow=number(Glow);
        s.hasS=number(HasS)!=0;s.hasV=number(HasV)!=0;s.hasG=number(HasG)!=0;
        s.count=integer(number(Count));s.selected=integer(number(Selected));
        s.showTargets=number(ShowTargets)!=0;s.mode=number(Mode)!=0;s.drag=integer(number(Drag));
        if (!s.valid()) throw Fault{"invalid palette layout"};
        return s;
    };
    auto s=state();
    const auto action=s.edit(menuPad.value_or(menu::Point{frame.cursorX,frame.cursorY}),frame.focused && number(Clicked)!=0,
                            frame.focused && number(Held)!=0);
    put(Mode,float(s.mode));put(Drag,float(s.drag));put(Selected,float(s.selected));
    put(Changed,action==0?1.f:0.f);put(Action,float(action<0 || action==3?0:action));
    if (action>=0) {
        if (action==0) {
            put(Hue,s.hue);put(Saturation,s.saturation);put(Value,s.value);put(Glow,s.glow);
        }
        struct Edit { bool &active; ~Edit(){active=false;} } edit{p.editing};
        p.editing=true;
        run(action==3?p.choose:p.apply,depth+1);
        if (aborted) return;
        s=state();
    }
    const auto marker=s.marker();
    put(TargetX,marker.x);put(TargetY,marker.y);
    const auto items=s.items();
    if (menu.size()+items.size()>4096) throw Fault{"palette draw limit"};
    for (const auto &[icon,r]:items) {
        const auto kind=unsigned(icon);
        const auto first=unsigned(menu::PaletteIcon::Target0);
        const auto image=kind>=first?view(p.targets.at(kind-first)):p.icons.at(kind-1);
        auto &item=menu.emplace_back();
        item.widget=true;item.count=4;
        if (image.data && image.data->image) item.image=image.record();
        auto &params=item.params;
        params[0]=r.x;params[1]=r.y;params[2]=r.width;params[3]=r.height;
        params[4]=item.image.data?1.f:0.f;params[6]=1;params[7]=-1;
        params[12]=float(kind);
    }
}
} // namespace ef::script
