#include "menu/controller.h"
#include <array>
#include <cmath>
#include <initializer_list>
#include <iostream>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << " " #x "\n"; return 1; } } while (0)

namespace {
using namespace ef::menu;
bool near(float a,float b) {return std::abs(a-b)<1e-6f;}

Definition panel() {
    Definition d;
    d.owner=7;
    d.canvas={{.25f,.1f,.5f,.8f},Unit::Normalized};
    d.design={400,360};
    d.padStart={60,90};d.padMin={40,75};d.padMax={100,130};
    d.bindings={
        {Event::OpenAt,Gate::Character,{"vk_lbutton"}},
        {Event::Toggle,Gate::Active,{"/","xb_guide"}},
        {Event::Shortcut,Gate::Active,{"ctrl no_alt no_shift b"},{},2},
        {Event::Primary,Gate::Open,{"vk_lbutton"}},
        {Event::Secondary,Gate::Open,{"vk_rbutton","vk_mbutton"}},
        {Event::Hold,Gate::Open,{"vk_lbutton"}},
        {Event::Move,Gate::Open,{"vk_right","xb_dpad_right"},{25,0}},
        {Event::Move,Gate::Open,{"vk_up","xb_dpad_up"},{0,-25}},
        {Event::Accept,Gate::Open,{"vk_return","xb_left_thumb"}},
        {Event::Alternate,Gate::Open,{"vk_back","xb_right_thumb"}},
        {Event::Close,Gate::Open,{"escape"}}
    };
    d.actions={{{{0,Cycle{3}}}},{{{0,0.f}}},{{{1,Cycle{4}}}},{{{1,0.f}}},{{},none,true},{{{2,-.4f}}}};
    d.opener=Control{9,{{50,80,35,20}},none,71};
    d.controls={
        {10,{{.1f,.2f,.3f,.2f},Unit::Normalized},1,72,0,1},
        {11,{{50,80,35,20}},1,73,2,3},
        {12,{{0,0,400,360}},1,74}, // Decorative layer does not consume hits.
        {13,{{50,160,300,20}},2,75,none,5,Slider{2,-1,2,.001f,3,.35f}},
        {14,{{365,0,35,35}},none,76,4}
    };
    return d;
}

struct Simulation {
    Controller menu{panel()};
    Focus focus;
    Input input;
    std::array<float,5> values{0,0,0,0,74};
    std::array<unsigned,5> reads{};
    Simulation() {
        input.active=true;
        input.viewport={1600,900};
        input.cursor={520,270};
        input.cursorUnit=Unit::Pixels;
    }
    Result frame(std::string_view key={},bool advance=true,std::string_view other={}) {
        if (advance) ++input.frame;
        input.pressed=[key,other](auto chord){return key==chord || other==chord;};
        reads.fill(0);
        auto result=menu.update(input,focus,{values.size(),[&](Id field){
            ++reads.at(field);
            return values.at(field);
        }});
        for (const auto &w:result.changes.writes) values.at(w.field)=w.value;
        return result;
    }
};

int live_layout() {
    Simulation s;
    auto d=panel();
    auto &top=d.controls[1];
    top.visibleIf=0;top.enabledIf=1;top.dx=2;top.dy=3;
    auto clipped=d.controls[3];
    clipped.page=1;clipped.clip=Area{{0,0,50,50}};
    d.controls.push_back(clipped);
    s.menu=Controller(std::move(d));
    std::array<float,4> state{1,0,0,0};
    std::array<unsigned,4> calls{};
    s.input.scalar=[&](Id id){++calls.at(id);return state.at(id);};
    auto r=s.frame("/");
    CHECK(r.hot==none && !r.items[0].highlighted && !r.items[1].highlighted);
    for (auto n:calls) CHECK(n==1);
    for (auto n:s.reads) CHECK(n==0); // No reads for buttons, other pages or clipped sliders.
    CHECK(s.frame("vk_lbutton").changes.writes.empty()); // Disabled top button blocks the one below.
    state[1]=1;
    r=s.frame();
    CHECK(r.hot==11 && !r.items[0].highlighted && r.items[1].highlighted);
    state[2]=100;
    CHECK(s.frame().hot==10);
    s.values[2]=.5f;
    r=s.frame("ctrl no_alt no_shift b");
    CHECK(r.page==2 && r.items[0].fraction && s.reads[2]==1);
    const auto previous=*r.items[0].fraction;
    s.values[2]=-.5f;
    r=s.frame();
    CHECK(r.items[0].fraction && *r.items[0].fraction<previous && s.reads[2]==1);
    s.input.cursor={800,430};
    s.input.commit=[&](const Changes &,std::span<const Id>){s.values[2]=.5f;return true;};
    r=s.frame("vk_lbutton");
    CHECK(r.items[0].fraction && near(*r.items[0].fraction,previous));
    return 0;
}

int controls() {
    auto pad=panel();
    pad.bindings[1].chords={"ns_plus","f6"};
    Controller controller{std::move(pad)};
    controller.release_toggle_alias("f6");
    CHECK(controller.bindings()[1].chords.size()==2);
    Simulation s;
    CHECK(s.frame("vk_lbutton").items.empty());
    s.input.character=true;
    CHECK(!s.frame("vk_lbutton").open); // Gate opened during a held click.
    auto icon=s.frame();
    CHECK(icon.items.size()==1 && icon.hot==9);
    auto opened=s.frame("vk_lbutton");
    CHECK(opened.open && s.focus.owner==7 && opened.changes.writes.empty());
    CHECK(opened.items.size()==4 && opened.hot==11 && opened.items[1].image==73);
    CHECK(near(opened.items[1].pixels.x,500) && near(opened.items[1].pixels.y,250));
    CHECK(near(opened.items[0].normalized.x,.3f) && near(opened.items[0].normalized.width,.15f));
    s.frame();
    s.input.cursor={.325f,.3f};
    s.input.cursorUnit=Unit::Normalized;
    CHECK(s.frame("vk_lbutton").changes.writes.size()==1 && s.values[1]==1 && s.values[0]==0);
    CHECK(s.frame("vk_lbutton").changes.writes.empty());
    CHECK(s.frame("vk_mbutton").changes.writes.size()==1 && s.values[1]==0);
    s.frame();
    CHECK(s.frame("xb_left_thumb").hot==11 && s.values[1]==1);
    CHECK(s.frame("xb_right_thumb").hot==11 && s.values[1]==0);
    auto edge=s.frame("xb_dpad_right");
    CHECK(edge.pad.x==85 && edge.hot==10); // The upper control ends at x=85.
    CHECK(s.frame("vk_right").pad.x==85); // Alternative chord, same edge.
    s.frame();
    CHECK(s.frame("vk_right").pad.x==100);
    CHECK(s.frame("vk_up").pad.y==75);
    CHECK(s.frame("vk_return").hot==10 && s.values[0]==1);
    CHECK(s.frame("vk_back").hot==10 && s.values[0]==0);
    s.input.viewport={3200,1800};
    s.input.cursor={.725f,.12f};
    CHECK(!s.frame("vk_lbutton").open && !s.focus.owner && s.values[4]==74);
    return 0;
}

int focus_and_drag() {
    Simulation s;
    CHECK(s.frame("/").open);
    s.frame({},false);
    CHECK(s.frame("xb_guide",false).open); // Second toggle in the same frame.
    s.frame();
    CHECK(!s.frame("xb_guide").open && !s.focus.owner);
    s.focus.owner=99;
    s.frame();
    CHECK(!s.frame("/").open && s.focus.owner==99);
    auto opened=s.frame("ctrl no_alt no_shift b");
    CHECK(opened.open && opened.page==2 && s.focus.owner==7 && opened.items.size()==2);
    s.input.cursor={800,430};
    auto grab=s.frame("vk_lbutton");
    CHECK(grab.hot==13 && grab.items[0].dragging && near(*grab.items[0].fraction,.5f));
    CHECK(near(s.values[2],0) && near(s.values[3],.35f));
    s.input.cursor={0,0};
    auto left=s.frame("vk_lbutton");
    CHECK(left.items[0].dragging && near(s.values[2],-.998f) && near(*left.items[0].fraction,0));
    s.input.cursor={1800,960};
    CHECK(s.frame("vk_lbutton").items[0].dragging && near(s.values[2],.998f));
    CHECK(!s.frame().items[0].dragging);
    s.input.cursor={800,430};
    CHECK(s.frame().changes.writes.empty() && near(s.values[2],.998f));
    CHECK(s.frame("vk_lbutton").items[0].dragging);
    auto reset=s.frame("vk_lbutton",true,"vk_rbutton");
    CHECK(!reset.items[0].dragging && s.values[2]==-.4f);
    CHECK(s.frame("vk_lbutton").changes.writes.empty() && s.values[2]==-.4f);
    s.frame();
    CHECK(s.frame("vk_lbutton").items[0].dragging);
    CHECK(!s.frame("vk_lbutton",true,"xb_dpad_right").items[0].dragging);
    s.frame();
    CHECK(s.frame("vk_lbutton").items[0].dragging);
    s.focus.owner=42;
    CHECK(s.frame("vk_lbutton").items.empty() && s.focus.owner==42);
    s.frame("ctrl no_alt no_shift b");
    s.input.active=false;
    CHECK(s.frame().items.empty() && !s.focus.owner);
    s.input.active=true;
    CHECK(s.frame("/").open);
    s.input.focused=false;
    CHECK(!s.frame().open && !s.focus.owner);
    s.input.focused=true;
    CHECK(s.frame("xb_guide").open);
    s.menu.hide(s.focus);
    CHECK(!s.focus.owner && !s.frame().open);
    return 0;
}

int gamepad_reload() {
    Simulation s;
    s.input.allowResume=true;
    s.input.cursor={0,0};
    auto result=s.frame("xb_guide");
    CHECK(result.padPointer && result.hot==11 && result.changes.writes.empty());
    s.input.cursor={1599,899};
    CHECK(s.frame().hot==11);
    s.input.active=false;
    CHECK(s.frame("xb_left_thumb").items.empty() && !s.focus.owner);
    s.input.active=true;
    result=s.frame("xb_left_thumb");
    CHECK(result.open && result.padPointer && result.changes.writes.empty());
    s.frame();
    CHECK(s.frame("xb_left_thumb").changes.writes.size()==1);
    s.input.active=false;
    s.frame();s.frame("escape");
    s.input.active=true;
    CHECK(!s.frame().open);
    s.frame("xb_guide");
    s.input.active=false;
    s.frame();s.frame("xb_guide");
    s.input.active=true;
    CHECK(!s.frame().open);
    s.frame("xb_guide");
    s.input.active=false;
    s.input.allowResume=false;
    s.frame();
    s.input.active=true;
    s.input.allowResume=true;
    CHECK(!s.frame().open);
    return 0;
}

int preset_button() {
    Simulation s;
    auto d=panel();
    d.actions[2]={{{0,Copy{4}},{1,Copy{0,.5f}}},2};
    d.actions[3]={{{0,8.f},{1,Copy{99}}},2,true};
    s.menu=Controller(d);
    CHECK(s.frame("/").open);
    auto failed=s.frame("vk_rbutton");
    CHECK(!failed.changes.valid && failed.changes.writes.empty() && s.values[0]==0);
    CHECK(failed.page==1 && failed.open && s.focus.owner==7);
    auto loaded=s.frame("vk_lbutton");
    CHECK(loaded.page==2 && loaded.items.size()==2 && loaded.items.front().id==13);
    CHECK(loaded.changes.writes.size()==2 && s.values[0]==74 && s.values[1]==37 && s.values[4]==74);
    return 0;
}

int assignments() {
    std::array<float,9> values{.25f,2,1,0,0,0,0,0,87};
    auto apply=[&](std::initializer_list<Assignment> program) {
        auto result=evaluate({program.begin(),program.size()},{values.size(),[&](Id id){return values.at(id);}},.5f);
        for (const auto &w:result.writes) values.at(w.field)=w.value;
        return result;
    };
    CHECK(apply({{3,Wheel{0,1,2}},{4,Copy{3}},{5,Copy{4,-1,1,0,1}},{6,Copy{4,1,-1,0}}}).valid);
    CHECK(values[3]==1.5f && values[4]==1.5f && values[5]==0 && values[6]==.5f);
    CHECK(apply({{7,Wheel{3,1,2,true}}}).valid && values[7]==.25f);
    CHECK(apply({{3,Aspect{.5f}},{4,0.f}}).valid && values[3]==.25f && values[8]==87);
    CHECK(apply({{0,2.f},{0,.25f}}).writes.empty()); // No net change.
    auto invalid=apply({{0,2.f},{1,0.f},{7,Wheel{3,1,2,true}}});
    CHECK(!invalid.valid && invalid.writes.empty() && values[0]==.25f && values[1]==2);
    CHECK(!apply({{99,4.f}}).valid && values[8]==87);
    CHECK(apply({{0,-0.f},{4,Copy{0}}}).writes.size()==2 && std::signbit(values[4]));
    return 0;
}
}

int main() {return controls() || live_layout() || focus_and_drag() || gamepad_reload() || preset_button() || assignments();}
