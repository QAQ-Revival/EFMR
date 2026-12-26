#include "controller.h"
#include "layout.h"
#include "script/key_latch.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace ef::menu {
namespace {
float unit(float value) {return std::clamp(value,0.f,1.f);}
bool interactive(const Control &c) {return c.slider || c.pad || c.primary!=none || c.secondary!=none;}
struct Invalid {};
}

Changes evaluate(std::span<const Assignment> program,const Fields &fields,float aspect) {
    Changes changes;
    if (program.empty()) return changes;
    // Reads see earlier assignments in this action, while the caller retains
    // the original values until the whole action succeeds.
    std::unordered_map<Id,size_t> pending;
    auto read=[&](Id field) {
        if (field>=fields.count) throw Invalid{};
        auto it=pending.find(field);
        return it==pending.end()?fields.read(field):changes.writes[it->second].value;
    };
    try {
        for (const auto &[field,expression]:program) {
            if (field>=fields.count) throw Invalid{};
            float next=std::visit([&](const auto &v)->float {
                using T=std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T,float>) return v;
                if constexpr (std::is_same_v<T,Aspect>) return v.coefficient*aspect;
                if constexpr (std::is_same_v<T,Copy>) {
                    if (v.high<v.low) throw Invalid{};
                    const float source=read(v.source);
                    // A plain assignment preserves the bit pattern of -0.f.
                    const float value=v.gain==1 && v.offset==0?source:source*v.gain+v.offset;
                    return std::clamp(value,v.low,v.high);
                }
                if constexpr (std::is_same_v<T,Cycle>) {
                    if (!v.count) throw Invalid{};
                    return std::fmod(read(field)+1.f,float(v.count));
                }
                if constexpr (std::is_same_v<T,Wheel>) {
                    const float source=read(v.source),radius=read(v.radius),center=read(v.center);
                    if (v.inverse && !radius) throw Invalid{};
                    return v.inverse?(source-center)/radius:source*radius+center;
                }
            },expression);
            if (!std::isfinite(next)) throw Invalid{};
            auto [it,added]=pending.try_emplace(field,changes.writes.size());
            if (added) changes.writes.push_back({field,next});
            else changes.writes[it->second].value=next;
        }
    } catch (Invalid) {return {false,{}};}
    std::erase_if(changes.writes,[&](const Change &c) {
        return std::bit_cast<Id>(fields.read(c.field))==std::bit_cast<Id>(c.value);
    });
    return changes;
}

Controller::Controller(Definition d):model(std::move(d)),held(model.bindings.size()),
    page(model.firstPage),pad(model.padStart) {}

void Controller::release_toggle_alias(std::string_view key) {
    if (key.empty()) return;
    for (auto &b:model.bindings) {
        // Preserve the author's primary shortcut and gamepad controls.
        if (b.event!=Event::Toggle || b.chords.size()<2) continue;
        const std::string_view first=b.chords.front();
        if (presses_pad(first)) continue;
        b.chords.erase(std::remove_if(b.chords.begin()+1,b.chords.end(),[&](std::string_view s) {
            if (s.starts_with("vk_")) s.remove_prefix(3);
            return s==key;
        }),b.chords.end());
    }
}

void Controller::hide(Focus &focus) noexcept {
    if (focus.owner==model.owner) {focus.owner=0;focus.pointer=Pointer::Mouse;}
    if (focus.resume && focus.resume->owner==model.owner) focus.resume.reset();
    open=false;
    hovered=none;
    drag=none;
}

Status Controller::status(const Focus &focus) const noexcept {
    if (!open || focus.owner!=model.owner) return {};
    return {true,drag!=none,focus.pointer!=Pointer::Mouse,page,pad};
}

Result Controller::update(const Input &input,Focus &focus,const Fields &fields) {
    const Geometry geometry(model,input);
    const bool ready=model.owner && input.focused && usable({0,0,input.viewport.x,input.viewport.y});
    const bool active=ready && input.active && usable(geometry.canvas);
    // The game can stop drawing the outfit while it rebuilds a page.
    // Drop capture and consume edges normally, but keep the page and pad.
    constexpr float resumeSeconds=.75f;
    if (focus.resume && focus.resume->owner==model.owner) {
        const float elapsed=input.time-focus.resume->since;
        if (!ready || !input.allowResume || focus.owner || elapsed<0 || elapsed>=resumeSeconds)
            focus.resume.reset();
        else if (active) {
            focus.resume.reset();
            focus.owner=model.owner;
            focus.pointer=Pointer::Gamepad;
            open=true;
        }
    }
    if (open && (!active || focus.owner!=model.owner)) {
        const bool pause=ready && input.allowResume && !input.active &&
            focus.owner==model.owner && focus.pointer==Pointer::Gamepad;
        hide(focus);
        if (pause) focus.resume=Focus::Pending{model.owner,input.time};
    }
    const bool wasOpen=open;
    Point cursor=input.cursor;
    if (input.cursorUnit==Unit::Normalized) {
        cursor.x*=input.viewport.x;cursor.y*=input.viewport.y;
    }
    const bool moved=cursor.x!=lastCursor.x || cursor.y!=lastCursor.y;
    if (open && focus.pointer!=Pointer::Mouse && (input.mouseActivity || (focus.pointer==Pointer::Keyboard && moved))) {
        focus.pointer=Pointer::Mouse;
        drag=none;
    }
    lastCursor=cursor;
    auto visible=[&](const Control &c){return geometry.visible(c,page);};
    auto hit=[&](Point p) {
        for (size_t i=model.controls.size();i>0;--i) {
            const auto &c=model.controls[i-1];
            if (!interactive(c) || !visible(c)) continue;
            if (contains(geometry.bounds(c),p)) return geometry.enabled(c)?Id(i-1):none;
        }
        return none;
    };
    std::vector<Assignment> edits;
    std::vector<Id> commands;
    Id nextPage=none;
    bool dismiss=false,valid=true,cancelDrag=false;
    auto slide=[&](const Control &c,Point pos) {
        const auto r=geometry.full(c);
        const auto &s=*c.slider;
        if (!usable(r) || !(s.inset>=0 && s.inset<.5f)) {valid=false;return;}
        const float t=unit((pos.x-r.x)/r.width);
        const float fraction=t*(1-2*s.inset)+s.inset;
        edits.push_back({s.field,s.origin+fraction*s.length});
        if (s.yField!=none) edits.push_back({s.yField,s.y});
    };
    auto apply=[&](Id action) {
        if (action==none) return;
        if (action>=model.actions.size()) {valid=false;return;}
        const auto &a=model.actions[action];
        edits.insert(edits.end(),a.fields.begin(),a.fields.end());
        if (a.command!=none) commands.push_back(a.command);
        if (a.page!=none) nextPage=a.page;
        dismiss|=a.close;
    };
    auto activate=[&](Pointer source,bool secondary,bool hold) {
        // A new device must not inherit the other pointer's captured control.
        if (focus.pointer!=source) drag=none;
        focus.pointer=source;
        if (secondary) cancelDrag=true;
        const Point point=source!=Pointer::Mouse?geometry.pointer(pad):cursor;
        const auto index=hit(point);
        if (index==none) return;
        const auto &c=model.controls[index];
        if (c.pad && !secondary) {
            drag=index;
            return;
        }
        if (c.slider && !secondary) drag=index;
        if (hold) return;
        apply(secondary?c.secondary:c.primary);
    };
    const auto launcher=[&] {
        return active && !open && input.character && model.opener && model.opener->visible && usable(geometry.opener) &&
               (!focus.owner || focus.owner==model.owner);
    };
    bool down=false,padDown=false;
    for (size_t i=0;i<held.size();++i) {
        const auto &b=model.bindings[i];
        const auto match=input.focused && input.pressed ?
            std::find_if(b.chords.begin(),b.chords.end(),std::ref(input.pressed)):b.chords.end();
        const bool pressed=match!=b.chords.end();
        const bool edge=pressed && !held[i];
        held[i]=pressed;
        if (edge && focus.resume && focus.resume->owner==model.owner &&
            (b.event==Event::Toggle || b.event==Event::Close)) focus.resume.reset();
        // Consume inactive edges too. An opening click never reaches a
        // newly exposed button or starts a drag underneath the launcher.
        if (!pressed || !b.enabled(active,wasOpen && open,input.character)) continue;
        if (b.event==Event::Hold || b.event==Event::Primary) down=true;
        if (b.event==Event::Accept) padDown=true;
        if (!edge) continue;
        const bool gamepad=presses_pad(*match);
        const auto pointer=gamepad?Pointer::Gamepad:Pointer::Keyboard;
        switch (b.event) {
        case Event::OpenAt:
            if (!launcher() || !model.opener->enabled || !contains(geometry.opener,cursor)) break;
            [[fallthrough]];
        case Event::Toggle:
            if (focus.toggled==input.frame || (focus.owner && focus.owner!=model.owner)) break;
            focus.toggled=input.frame;
            if (open) hide(focus);
            else {
                open=true;focus.owner=model.owner;
                focus.pointer=gamepad?Pointer::Gamepad:Pointer::Mouse;
            }
            break;
        case Event::Shortcut:
            if (gamepad || !open) focus.pointer=gamepad?Pointer::Gamepad:Pointer::Mouse;
            focus.owner=model.owner;open=true;drag=none;
            if (b.page!=none) page=b.page;
            break;
        case Event::Close: hide(focus);break;
        case Event::Move:
            if (!open) break;
            if (focus.pointer==Pointer::Mouse) drag=none;
            focus.pointer=pointer;
            pad.x=std::clamp(pad.x+b.step.x,model.padMin.x,std::max(model.padMin.x,model.padMax.x));
            pad.y=std::clamp(pad.y+b.step.y,model.padMin.y,std::max(model.padMin.y,model.padMax.y));
            break;
        default:
            if (open && wasOpen) activate(b.event==Event::Accept || b.event==Event::Alternate?pointer:Pointer::Mouse,
                b.event==Event::Secondary || b.event==Event::Alternate,b.event==Event::Hold);
            break;
        }
    }
    // A remote control joins this frame's edit group, so it commits,
    // runs callbacks and changes page exactly as a click would.
    auto remote=RemoteResult::None;
    if (input.remote) {
        const auto &r=*input.remote;
        remote=RemoteResult::Applied;
        if (!r.control || r.control>model.controls.size()) remote=RemoteResult::Missing;
        else {
            const auto &c=model.controls[r.control-1];
            const bool slider=r.value.has_value();
            if (slider?!c.slider:(c.slider || c.pad || (r.secondary?c.secondary:c.primary)==none))
                remote=RemoteResult::Unsupported;
            else if (!c.visible || !geometry.condition(c.visibleIf) || !geometry.enabled(c))
                remote=RemoteResult::Unavailable;
            else if (slider) {
                const auto &s=*c.slider;
                const float a=s.origin+s.inset*s.length,b=s.origin+(1-s.inset)*s.length,x=*r.value;
                if (!std::isfinite(x) || x<std::min(a,b) || x>std::max(a,b)) remote=RemoteResult::Range;
                else {
                    edits.push_back({s.field,x});
                    if (s.yField!=none) edits.push_back({s.yField,s.y});
                }
            } else apply(r.secondary?c.secondary:c.primary);
        }
    }
    Result result;
    const bool usingPad=focus.pointer!=Pointer::Mouse;
    if (!open || !(usingPad?padDown:down) || cancelDrag || dismiss || (nextPage!=none && nextPage!=page)) drag=none;
    if (drag!=none && (!visible(model.controls[drag]) || !geometry.enabled(model.controls[drag]) ||
        !usable(geometry.bounds(model.controls[drag])))) drag=none;
    if (drag!=none) {
        const auto &c=model.controls[drag];
        const auto point=usingPad?geometry.pointer(pad):cursor;
        if (!c.pad) slide(c,point);
        else {
            const auto r=geometry.full(c);
            if (!usable(r)) valid=false;
            else {
                // Do not clamp axes independently. A wheel needs the original
                // direction even when the pointer is outside the rectangle.
                edits.push_back({c.pad->x,(point.x-r.x)/r.width});
                edits.push_back({c.pad->y,(point.y-r.y)/r.height});
                edits.push_back({c.pad->held,1.f});
                result.heldField=c.pad->held;
                apply(c.primary);
            }
        }
    }
    result.changes=valid?evaluate(edits,fields,model.aspect):Changes{false,{}};
    if (result.changes.valid && (!commands.empty() || (input.commit && !result.changes.writes.empty()))) {
        result.changes.valid=input.commit && input.commit(result.changes,commands);
        result.changes.writes.clear();
    }
    if (!result.changes.valid) drag=none;
    else {
        if (nextPage!=none && nextPage!=page) {page=nextPage;drag=none;}
        if (dismiss) hide(focus);
    }
    result.remote=remote==RemoteResult::Applied && !result.changes.valid?RemoteResult::Failed:remote;
    result.open=open;result.page=page;result.pad=pad;
    result.inputActive=active;
    Id hot=none;
    size_t hotItem{};
    const auto render=[&](const Control &c,Id index,Point point,bool opener=false) {
        Rect uv{0,0,1,1};
        const auto r=opener?geometry.opener:geometry.bounds(c,&uv);
        if (!usable(r)) return;
        Item item{c.id,c.image,r,scaled(r,{1/input.viewport.x,1/input.viewport.y}),
                  geometry.enabled(c),false,!opener && index==drag,{},uv};
        if (c.slider && c.slider->field<fields.count && c.slider->length) {
            const auto &s=*c.slider;
            float x=fields.read(s.field);
            for (const auto &v:result.changes.writes) if (v.field==s.field) x=v.value;
            if (s.inset<.5f) item.fraction=unit(((x-s.origin)/s.length-s.inset)/(1-2*s.inset));
        }
        // Reuse the final layout for hover. A disabled control covers
        // earlier hits, while a decorative panel leaves them alone.
        if ((opener || interactive(c)) && contains(r,point)) {
            hot=item.enabled?index:none;
            hotItem=result.items.size();
        }
        result.items.push_back(item);
    };
    if (open) {
        const auto point=usingPad?geometry.pointer(pad):cursor;
        if (usingPad) result.padPointer=Point{point.x/input.viewport.x,point.y/input.viewport.y};
        for (size_t i=0;i<model.controls.size();++i)
            if (visible(model.controls[i])) render(model.controls[i],Id(i),point);
        const auto hover=(drag==none && !down)?hot:none;
        if (hover!=hovered || input.time<hoverSince) {
            hovered=hover;
            hoverSince=input.time;
        }
        auto tip=model.defaultTip;
        if (hovered!=none) {
            const auto &hint=model.controls[hovered].tooltip;
            if (hint && input.time-hoverSince>=hint->delay) tip=hint;
        }
        if (tip) {
            const auto area=geometry.pixels(tip->area);
            if (usable(area)) result.items.push_back({none,tip->image,area,
                scaled(area,{1/input.viewport.x,1/input.viewport.y}),true,false,false,{}});
        }
    } else if (launcher()) {
        render(*model.opener,0,cursor,true);
    }
    if (hot!=none) {
        auto &item=result.items[hotItem];
        item.highlighted=true;
        result.hot=item.id;
    }
    return result;
}
}
