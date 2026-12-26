#include "script/scripts.h"
#include <cmath>
#include <fstream>
#include <iostream>

using namespace ef;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": " #x " "<<vm.diagnostics(4)<<"\n";return 1;}} while(0)

int main() {
    namespace fs=std::filesystem;
    const fs::path dir="menu-state-case/Mods";
    fs::create_directories(dir);
    Scripts vm;
    auto load=[&](const char *extra="",bool enabled=true) {
        std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-input"
            <<(enabled?",menu-state":"")<<"\nentry=menu.ini\n";
        std::ofstream(dir/"menu.efvk")<<R"(namespace=Test
[Constants]
global $active=1
global persist $saved=3
global $open=0
global $page=0
global $down=0
global $pad=0
global $x=0
global $y=0
global $drag=0
global $other=0
global $pos_x=0
global $pos_y=0
global $mirror=0
[KeyMirror]
key=f7
type=hold
$mirror=1
[KeyDisable]
key=f5
type=hold
$active=0
[Present]
$before=$open
post $after=$open
post $afterPage=$page
[NativeMenuOne]
active=$active
design=1000,500
toggle=f7
active_shortcut=2,f2
move=30,40,xb_right
cursor=100,50
state_open=$open
state_page=$page
state_held=$down
state_pad=$pad
state_pad_x=$x
state_pad_y=$y
drag=1,50,50,200,100,none,$pos_x,$pos_y,$drag,NativeActionDrag,none
button=1,400,50,150,150,none,NativeActionNext
panel=2,10,10,10,10,none
[NativeActionDrag]
set=$marker,1
[NativeActionNext]
page=2
[NativeMenuTwo]
active=1
active_shortcut=1,f9
state_open=$other
panel=*,1,1,8,8,none
)"<<extra;
        vm.load(dir);
        return vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks;
    };
    CHECK(!load("",false));
    CHECK(!load("state_open=$again\n"));
    CHECK(!load("state_page=$saved\n"));
    CHECK(!load("state_page=$open\n"));
    CHECK(!load("state_page=$open+1\n"));
    CHECK(load() && vm.stats().features.menuState);
    Frame frame{};
    frame.width=1000;frame.height=500;
    unsigned samples=0;
    auto tick=[&](std::string key="",float x=.14f,float y=.2f) {
        frame.cursorX=x;frame.cursorY=y;
        samples=0;
        frame.pressed=[key,&samples](std::string_view k){
            if (k=="f7") ++samples;
            return key==k || (key=="f9" && k=="lbutton");
        };
        vm.present(frame);
    };
    auto get=[&](std::string name){return vm.value("$\\test\\"+name);};
    auto reset=[&] {
        return !get("open") && !get("page") && !get("down") && !get("drag") && !get("pad") && !get("x") && !get("y");
    };
    tick();
    CHECK(reset() && samples==1 && !get("mirror"));
    // A hold and a menu toggle read one sample and track independent edges.
    tick("f7");
    CHECK(samples==1 && get("mirror")==1 && get("open")==1 && get("page")==1 && get("before")==0 && get("after")==1);
    tick("f7");
    CHECK(samples==1 && get("mirror")==1 && get("open")==1);
    tick("xb_right");
    CHECK(samples==1 && !get("mirror") && get("before")==1 && get("pad")==1 && get("x")==130 && get("y")==90);
    const auto &pointer=vm.overlay().back().params;
    CHECK(pointer[12]==4 && std::abs(pointer[0]+pointer[2]*.5f-.13f)<1e-5f &&
          std::abs(pointer[1]+pointer[3]*.5f-.18f)<1e-5f);
    tick("lbutton",.15f,.2f);
    CHECK(get("down")==1 && get("drag")==1 && !get("pad"));
    tick("f9");
    CHECK(reset() && get("other")==1 && get("before")==1 && !get("after") && vm.overlay().size()==1);
    tick("escape");
    CHECK(reset() && !get("other"));
    tick("f7");
    tick("lbutton",.45f,.2f);
    CHECK(get("page")==2 && get("afterPage")==2);
    frame.focused=false;
    tick();
    CHECK(reset());
    frame.focused=true;
    tick("f2");
    CHECK(get("page")==2 && get("open")==1);
    tick("escape");
    CHECK(reset() && !vm.stats().errors && get("saved")==3);
    tick("f7");
    tick("f5");
    CHECK(!get("active") && reset() && get("before")==1 && get("after")==0);
    tick();
    CHECK(get("active")==1 && reset());
    std::cout<<"pre=previous post=current drag=cleared transfer=exclusive pad=tracked page=2\n";
}
