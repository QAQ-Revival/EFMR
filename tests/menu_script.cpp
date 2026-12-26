#include "script/scripts.h"
#include "shader/shader.h"
#include "vulkan/frame/menu_shader.h"
#include <cmath>
#include <fstream>
#include <iostream>
using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}} while(0)
int main() {
    auto root=fs::path("menu-script-case"),dir=root/"Mods"/"Outfit";
    fs::create_directories(dir);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu\nentry=wardrobe.ini\n";
    std::ofstream(dir/"wardrobe.efvk")<<R"(namespace=Wardrobe
[Constants]
global $enabled = 1
global persist $color = 0
global persist $preset = 0
global persist $size = 0
global persist $other = 47
[NativeMenuWardrobe]
active=$enabled
design=1000,500
toggle=f7,xb_start
panel=*,0,0,500,380,none
button=1,20,20,80,80,none,NativeActionColor
slider=1,100,150,200,30,none,$size,0,2
button=1,200,20,90,80,none,NativeActionSave,NativeActionLoad
button=1,310,20,90,80,none,NativeActionChangePage
button=2,310,20,90,80,none,NativeActionClose
[NativeActionColor]
cycle=$color,3
[NativeActionSave]
copy=$preset,$color
[NativeActionLoad]
copy=$color,$preset
[NativeActionChangePage]
page=2
[NativeActionClose]
close=1
)";
    std::ofstream(root/"efmr-user.ini")<<"$\\wardrobe\\size=0.75\n";
    const auto saved=root/"efmr-user.ini";
    Scripts vm;
    vm.load(root/"Mods");
    CHECK(vm.stats().nativeEntries==1 && vm.stats().features.menu && vm.stats().files==1);
    Frame f;
    f.width=2000;f.height=1000;
    auto frame=[&](std::string key="",float x=0,float y=0) {
        f.cursorX=x;f.cursorY=y;
        f.pressed=[key](std::string_view s) {return s==key;};
        vm.present(f);
    };
    frame();
    CHECK(vm.overlay().empty());
    frame("f7");
    CHECK(vm.overlay().size()==5 && vm.overlay()[0].widget && vm.overlay()[0].params[2]==.5f);
    CHECK(std::abs(vm.overlay()[2].params[7]-.375f)<.001f);
    frame("f7");
    CHECK(vm.overlay().size()==5);
    frame("lbutton",.05f,.1f);
    frame();
    CHECK(vm.value("$\\wardrobe\\color")==1);
    frame("lbutton",.25f,.1f);
    frame();
    frame("lbutton",.05f,.1f);
    frame();
    CHECK(vm.value("$\\wardrobe\\color")==2 && vm.value("$\\wardrobe\\preset")==1);
    frame("rbutton",.25f,.1f);
    frame();
    CHECK(vm.value("$\\wardrobe\\color")==1 && vm.value("$\\wardrobe\\other")==47);
    frame("lbutton",.15f,.32f);
    frame("lbutton",.25f,.32f);
    CHECK(std::abs(vm.value("$\\wardrobe\\size")-1.5f)<.001f);
    f.focused=false;
    frame("lbutton",.28f,.32f);
    CHECK(vm.overlay().empty() && std::abs(vm.value("$\\wardrobe\\size")-1.5f)<.001f);
    f.focused=true;
    frame("xb_start");
    CHECK(vm.gamepad_menu() && vm.overlay().size()==6 && vm.overlay().back().params[12]==4);
    frame("lbutton",.35f,.1f);
    CHECK(!vm.gamepad_menu() && vm.overlay().size()==2);
    frame();
    frame("lbutton",.35f,.1f);
    CHECK(vm.overlay().empty() && vm.persist(saved));
    vm.load(root/"Mods");
    CHECK(vm.value("$\\wardrobe\\color")==1 && std::abs(vm.value("$\\wardrobe\\size")-1.5f)<.001f);
    CHECK(!vm.stats().errors);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures\nentry=wardrobe.ini\n";
    vm.load(root/"Mods");
    CHECK(vm.stats().fallbackPacks==1 && !vm.stats().nativeEntries);
    std::string error;
    for (auto stage:{VK_SHADER_STAGE_VERTEX_BIT,VK_SHADER_STAGE_FRAGMENT_BIT}) {
        const auto words=compile_hlsl(menuShader,stage,error);
        if (words.empty()) std::cerr<<error;
        CHECK(!words.empty());
    }
    return 0;
}
