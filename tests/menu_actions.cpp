#include "script/scripts.h"
#include <fstream>
#include <iostream>

using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(3)<<"\n";return 1;}} while(0)

int main() {
    const auto root=fs::path("menu-actions-case"),mods=root/"Mods",pack=mods/"Costume";
    fs::create_directories(pack);
    const auto values=root/"efmr-user.ini";
    std::ofstream(values)<<"[Constants]\n$\\other\\unrelated=12\n";
    std::ofstream(mods/"conflict.ini").close();
    auto manifest=[&](const char *extra) {
        std::ofstream(pack/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu"<<extra
            <<"\nentry=controls.ini\nentry=commands.ini\n";
    };
    auto button=[&](const char *tail="") {
        std::ofstream(pack/"controls.efvk")<<R"(namespace=Panel
[Constants]
global persist $ear=0
global persist $hat=1
global $result=0
global $post=0
[NativeMenuMain]
active=1
design=1000,500
toggle=f7
button=1,50,50,100,80,none,NativeActionEar
[NativeActionEar]
cycle=$ear,2
run=CommandList\Logic\Choose
)"<<tail<<R"(
[Present]
post $post=$result
)";
    };
    auto commands=[&](const char *body) {
        std::ofstream(pack/"commands.efvk")<<R"(namespace=Logic
[CommandListChoose]
local $seed
local $which=$\Panel\ear
if $which && $seed==0
    $\Panel\hat=0
endif
run=CommandListPublish
[CommandListPublish]
)"<<body<<"\n";
    };
    constexpr auto success=R"($\Panel\result=saturate(clamp($\Panel\ear,0,1)))";
    button();commands(success);
    Scripts vm;
    manifest("");
    vm.load(mods);
    CHECK(vm.stats().fallbackPacks==1 && vm.stats().nativeEntries==0);
    manifest(",menu-actions");
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==2 && vm.stats().features.menuActions);
    Frame f;
    f.width=1000;f.height=500;f.cursorX=.10f;f.cursorY=.18f;
    auto press=[&](std::string key="") {
        f.pressed=[key](auto k){return k==key;};
        vm.present(f);
    };
    auto click=[&] {press("f7");press();press("lbutton");};
    auto val=[&](const char *name){return vm.value(std::string("$\\panel\\")+name);};
    click();
    CHECK(!vm.stats().errors && val("ear")==1 && val("hat")==0 && val("result")==1 && val("post")==1);
    press("lbutton");
    CHECK(val("ear")==1);
    CHECK(vm.persist(values));
    vm.load(mods);
    CHECK(val("ear")==1 && val("hat")==0);
    commands(R"($\Panel\result=9
$\Panel\hat=1/0)");
    vm.load(mods);
    click();
    CHECK(vm.stats().errors==1 && val("ear")==1 && val("hat")==0 && val("result")==0 && val("post")==0);
    CHECK(vm.persist(values));
    commands(success);
    vm.load(mods);
    click();
    CHECK(!vm.stats().errors && val("ear")==0 && val("result")==0 && val("post")==0);
    // An identically named command from an unrelated file must not be
    // appended to the approved target. Its attempted activation rolls back.
    std::ofstream(mods/"conflict.ini")<<"namespace=Logic\n[CommandListPublish]\n$injected=1\n";
    vm.load(mods);
    click();
    CHECK(vm.stats().errors==1 && val("ear")==1 && !vm.value("$\\logic\\injected"));
    std::ofstream(mods/"conflict.ini").close();
    for (auto invalid:{"drawindexed=3,0,0","ps-t0=ResourceImage","x9=4","$x=@ResourceImage",
                       "$x=vs-cb0->Size","run=CommandListChoose","run=CommandListMissing",
                       "CommandListA=ref CommandListB","dispatch=1,1,1","$x=random(1)","$x=unknown(1)"}) {
        commands(invalid);
        vm.load(mods);
        CHECK(vm.stats().fallbackPacks==1 && !vm.stats().nativeEntries);
    }
    commands(success);button("set=$ear,0\n");
    vm.load(mods);
    CHECK(vm.stats().fallbackPacks==1);
}
