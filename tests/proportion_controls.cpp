#include "script/scripts.h"
#include <fstream>
#include <iostream>

using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}}while(0)
static std::string content(const fs::path &path) {
    std::ifstream in(path,std::ios::binary);
    return {std::istreambuf_iterator<char>{in},{}};
}

int main() {
    const auto root=fs::absolute("proportion-controls-case"),mods=root/"Mods",dir=mods/"Actor"/"Pack";
    fs::create_directories(dir/"Shared");
    const auto saved=root/"efmr-user.ini",older=root/"d3dx_user.ini";
    std::ofstream(older)<<"[Constants]\n$\\Body\\Scale=1.3\n$\\Body\\Head=0.82\n";
    std::ofstream(saved)<<"[Constants]\n$\\Body\\Scale=1.4\n$\\Menu\\Scale=0.71\n";
    const auto original=content(saved),legacy=content(older);
    std::ofstream(mods/"Controls.ini")<<R"ini(namespace=Body
[Constants]
global persist $scale=0.99995
global persist $head=0.95676
global persist $zero=0
)ini";
    std::ofstream(mods/"Menu.ini")<<"namespace=Menu\n[Constants]\nglobal persist $scale=1.1\n";
    std::ofstream(dir/"Shared"/"Renderer.ini")<<R"ini(namespace=Model
[Present]
$cache=$\Body\Scale
post $cached=$\Body\Scale
[CommandListModel]
$size=$\Body\Scale
$head=$\Body\Head
$ui=$\Menu\Scale
run=CommandListObserve
[CommandListObserve]
$memory=$\Body\Scale
)ini";
    std::ofstream(dir/"Body.ini")<<"[Constants]\nglobal $unchanged=1\n";
    std::ofstream(dir/"Body.efvk")<<R"ini(namespace=Outfit
[TextureOverrideTest]
hash=12345678
handling=skip
run=CommandList\Model\Model
$height=proportion($\Body\Scale)
$head=proportion($\Body\Head)-0.96
$current=$\Body\Scale
$tall=proportion($\Body\Scale)>1
$matches=$current==1.4 && $current!=0 && $current>1 && $current>=1.4 && $current<2 && $current<=1.4
$current=0
$changed=$current==0
$current=$\Body\Scale
$skipped=4
$nodefault=proportion($skipped)
$zero=proportion($\Body\Zero)
drawindexed=3,0,0
)ini";
    auto manifest=[&](std::string scopes,bool feature=true){
        std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures"<<(feature?",proportion-controls":"")
            <<"\nentry=Body.ini\n"<<scopes;
    };
    const std::string selectors=R"ini(proportion_read=shared/renderer.ini,Present,$\Body\Scale
proportion_read=Shared/Renderer.ini,CommandListModel,$\Body\Scale,$\Body\Head
)ini";
    Scripts vm;
    auto reload=[&](bool enabled) {
        std::ofstream(root/"efmr-options.ini")<<"[native]\nproportions="<<(enabled?"on":"off")<<"\n";
        vm.load(mods);
    };
    manifest(selectors);
    for (bool enabled:{true,false,true}) {
        reload(enabled);
        CHECK(vm.stats().features.proportionControls && vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks);
        const auto scale=enabled?1.4f:.99995f,head=enabled?.82f:.95676f;
        vm.present();
        CHECK(vm.value("$\\model\\cache")==scale && vm.value("$\\model\\cached")==scale);
        auto result=vm.execute({0x12345678,3});
        CHECK(result.skip && result.draws.size()==1 && !result.failed);
        CHECK(vm.value("$\\model\\size")==scale && vm.value("$\\model\\head")==head);
        CHECK(vm.value("$\\model\\ui")==.71f && vm.value("$\\model\\memory")==1.4f);
        CHECK(vm.value("$\\outfit\\height")==scale && vm.value("$\\outfit\\head")==head-.96f);
        CHECK(vm.value("$\\outfit\\current")==1.4f && vm.value("$\\outfit\\nodefault")==4);
        CHECK(vm.value("$\\outfit\\tall")==float(enabled) && vm.value("$\\outfit\\matches")==1);
        CHECK(vm.value("$\\outfit\\changed")==1);
        CHECK(vm.value("$\\body\\head")==.82f && vm.value("$\\body\\scale")==1.4f);
        CHECK(vm.persist(saved) && content(saved)==original && content(older)==legacy);
    }
    manifest("",false);
    reload(false);
    CHECK(vm.stats().fallbackPacks==1 && !vm.stats().features.proportionControls);
    for (auto bad:{"../Outside.ini,Present,$\\Body\\Scale","Body.ini,Present,$\\Body\\Scale",
                   "Shared/Renderer.ini,Present,$scale","Shared/Renderer.ini,CommandListOther,$\\Body\\Scale",
                   "Shared/Renderer.ini,Present,$\\Body\\Scale,$\\Body\\Scale"}) {
        manifest("proportion_read="+std::string(bad)+"\n");reload(false);
        CHECK(vm.stats().fallbackPacks==1 && !vm.stats().nativeEntries);
    }
    manifest(selectors);
    std::ofstream(dir/"Body.efvk",std::ios::app)<<"$unsafe=proportion($\\Body\\Head+1)\n";
    reload(false);
    CHECK(vm.stats().fallbackPacks==1 && !vm.stats().nativeEntries);
}
