#include "script/scripts.h"
#include <cmath>
#include <fstream>
#include <iostream>
using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(2)<<"\n";return 1;}} while(0)
int main() {
    const auto mods=fs::path("drag-case/Mods");
    fs::create_directories(mods);
    auto write=[&](const std::string &features) {
        std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-actions"<<features<<"\nentry=pad.ini\n";
    };
    std::ofstream(mods/"pad.efvk")<<R"(namespace=Wheel
[Constants]
global $x=0
global $y=0
global $held=0
global $called=0
global $sample=0
global $post=0
[NativeMenuWheel]
active=1
character=0
design=1000,500
cursor=0,0
cursor_bounds=150,100,250,200
opener=10,10,30,30,none
shortcut=1,f4
active_shortcut=2,f7
active_shortcut=1,f8
accept=xb_a
alternate=xb_x
move=500,500,xb_right
drag=2,100,50,200,200,none,$x,$y,$held,NativeActionMove,NativeActionReset
button=1,10,10,50,50,none,NativeActionReset
[NativeActionMove]
run=CommandListPublish
[NativeActionReset]
set=$sample,-1
[CommandListPublish]
if $held
    $called=$called+1
    $sample=$x*10+$y
endif
[Present]
post $post=$held
)";
    write("");
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().fallbackPacks==1);
    write(",menu-input");
    vm.load(mods);
    CHECK(!vm.stats().fallbackPacks && vm.stats().features.menuInput);
    Frame f;
    f.width=2000;f.height=1000;
    auto frame=[&](std::string_view key="",float x=.15f,float y=.3f,bool focused=true) {
        f.cursorX=x;f.cursorY=y;f.focused=focused;
        f.pressed=[key](auto k){return key==k;};
        vm.present(f);
    };
    auto val=[&](const char *s) {return vm.value(std::string("$\\wheel\\")+s);};
    frame("f4");frame();CHECK(vm.overlay().empty());
    frame("f7");frame();CHECK(vm.overlay().size()==1);
    frame("lbutton");CHECK(val("sample")==3 && val("post")==1 && val("called")==1);
    frame("lbutton",.15f,.4f);CHECK(val("sample")==3.25f && val("called")==2);
    frame("lbutton",.5f,.7f);CHECK(val("x")==2 && val("y")==1.5f && val("sample")==21.5f);
    frame();CHECK(val("held")==0 && val("post")==0 && val("called")==3);
    frame("rbutton");CHECK(val("sample")==-1 && val("post")==0);
    // The initial pad position is clamped to the lower bound (150,100).
    frame();frame("xb_a");CHECK(val("sample")==2.75f && val("called")==4 && val("held"));
    frame();frame("lbutton");CHECK(val("held")==1);
    frame("f8");CHECK(!val("held") && val("called")==5);
    frame();frame("f7");frame();frame("lbutton");CHECK(val("called")==6);
    frame("lbutton",.8f,.5f,false);
    CHECK(vm.overlay().empty() && val("post")==0 && val("called")==6);
    frame("lbutton");CHECK(val("called")==6 && !val("held"));
    frame();frame("f7");frame();frame("lbutton");frame("xb_right");frame("xb_x");
    CHECK(val("sample")==-1 && !val("held") && !vm.stats().errors);
    // The last movement clamped to (250,200). Accept captures that point
    // and holds it independently from the mouse until the next release.
    frame();frame("xb_a");
    CHECK(val("held")==1 && val("sample")==8.25f && val("post")==1);
    frame("xb_a");
    CHECK(val("held")==1 && val("sample")==8.25f);
    frame();CHECK(!val("held") && !val("post"));
}
