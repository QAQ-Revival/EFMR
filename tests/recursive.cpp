#include "script/compiler/entries.h"
#include "script/scripts.h"
#include <algorithm>
#include <fstream>
#include <iostream>

#define CHECK(x) do { if (!(x)) { std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n";return 1; } } while (0)
namespace fs=std::filesystem;

int main() {
    const auto root=fs::absolute("recursive-case"),mods=root/"Mods",pack=mods/"Pack";
    auto write=[](const fs::path &path,const char *text) {
        fs::create_directories(path.parent_path());
        std::ofstream(path)<<text;
    };
    auto rule=[](const fs::path &path,unsigned hash) {
        fs::create_directories(path.parent_path());
        std::ofstream(path)<<"[TextureOverrideTest]\nhash="<<std::hex<<hash<<"\nmatch_index_count=3\nhandling=skip\n";
    };
    // A late exclusion applies to the whole recursive request. Explicit
    // include is still honoured when the basename is excluded from scans.
    write(root/"d3dx.ini",R"([Include]
include_recursive=Mods\Pack
include_recursive=Mods\Pack\child
include=Mods\Pack\pinned.ini
exclude_recursive=PINNED.ini
exclude_recursive=sKiP*
exclude_recursive=archive[12].ini
exclude_recursive=temp?.ini
exclude_recursive=old.vkini
exclude_recursive=blocked.ini
include_recursive=..\outside
)");
    rule(pack/"Skip-other"/"a.ini",0x11000000);
    rule(pack/"ARCHIVE2.ini",0x11000001);
    rule(pack/"tempA.ini",0x11000002);
    rule(pack/"old.vkini",0x11000003);
    rule(mods/"other.ini",0x11000004);
    rule(pack/"DISABLED-clothes"/"part.ini",0x11000005);
    rule(pack/"blocked.ini",0x11000006);
    rule(pack/"old.ini",0x22000001);
    rule(pack/"pinned.ini",0x22000002);
    rule(pack/"Zoo.ini",0x22000003);
    rule(pack/"alpha.ini",0x22000004);
    rule(pack/"child"/"a.ini",0x22000005);
    rule(pack/"child"/"nested"/"Z.ini",0x22000006);
    rule(pack/"Child-two"/"A.ini",0x22000007);
    const auto entries=ef::script::scan_entries(mods);
    const std::vector<fs::path> expected{pack/"alpha.ini",pack/"old.ini",pack/"Zoo.ini",
        pack/"child/a.ini",pack/"child/nested/Z.ini",pack/"Child-two/A.ini"};
    CHECK(entries.files==expected);
    ef::Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().files==7 && !vm.stats().fallbackPacks);
    for (unsigned i=0;i<=6;++i) CHECK(!vm.interested(0x11000000+i,3,0));
    for (unsigned i=1;i<=7;++i) CHECK(vm.interested(0x22000000+i,3,0));
    const auto audit=ef::load(mods);
    CHECK(audit.by_hash.size()==7 && audit.by_hash.contains(0x22000001) && audit.by_hash.contains(0x22000002));
    // A package cannot revive an excluded logical file through its .efvk.
    const auto manifest=pack/"ef-vulkan.mod";
    write(manifest,"version=1\nrequires=base-textures\nentry=blocked.ini\nentry=old.ini\n");
    rule(pack/"blocked.efvk",0x33000001);
    rule(pack/"old.efvk",0x33000002);
    vm.load(mods);
    CHECK(!vm.stats().nativeEntries && vm.stats().fallbackPacks==1);
    CHECK(vm.interested(0x22000001,3,0) && !vm.interested(0x33000001,3,0) && !vm.interested(0x33000002,3,0));
    write(manifest,"version=1\nrequires=base-textures\nentry=old.ini\n");
    write(pack/"alpha.ini","[IncludeMore]\ninclude_recursive=..\\..\\extra\n");
    write(root/"extra"/"loop.ini","[IncludeLoop]\ninclude_recursive=..\\Mods\\Pack\n");
    rule(root/"extra"/"extra.ini",0x44000001);
    rule(root/"extra"/"Skip.ini",0x44000002);
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks);
    CHECK(vm.interested(0x33000002,3,0) && !vm.interested(0x22000001,3,0));
    CHECK(vm.interested(0x44000001,3,0) && !vm.interested(0x44000002,3,0));
    const auto nested=ef::load(mods);
    CHECK(nested.by_hash.at(0x44000001).size()==1 && !nested.by_hash.contains(0x44000002));
    CHECK(nested.by_hash.at(0x33000002).size()==1 && !nested.by_hash.contains(0x22000001));
    fs::remove(manifest);
    write(root/"d3dx.ini","[Include]\ninclude_recursive=Mods/Pack/child\ninclude_recursive=Mods/Pack\n");
    const auto reverse=ef::script::scan_entries(mods);
    CHECK(std::count(reverse.files.begin(),reverse.files.end(),pack/"child/a.ini")==1);
    write(root/"d3dx.ini","[Include]\ninclude_recursive=selection\n");
    write(root/"selection"/"off.ini","condition=0\n[Include]\ninclude=../other/included.ini\n"
        "[TextureOverrideHidden]\nhash=55000001\nhandling=skip\n");
    rule(root/"other"/"included.ini",0x55000002);
    write(root/"selection"/"on.ini","\xef\xbb\xbfnamespace=Test\r\nCoNdItIoN=1+2*3==7 && !dx12\r\n"
        "[TextureOverrideEnabled]\r\nhash=55000003\r\nhandling=skip\r\n");
    write(root/"selection"/"dynamic.ini","condition=1 || frame_number\n"
        "[TextureOverrideDynamic]\nhash=55000004\nhandling=skip\n");
    write(root/"selection"/"random.ini","condition=1 || random(1)\n"
        "[TextureOverrideRandom]\nhash=55000005\nhandling=skip\n");
    vm.load(mods);
    CHECK(!vm.interested(0x55000001,3,0) && !vm.interested(0x55000002,3,0));
    CHECK(vm.interested(0x55000003,3,0) && !vm.interested(0x55000004,3,0));
    CHECK(!vm.interested(0x55000005,3,0));
    CHECK(vm.diagnostics(3).find("invalid include condition")!=std::string::npos);
    const auto selected=ef::load(mods);
    CHECK(selected.by_hash.size()==1 && selected.by_hash.contains(0x55000003));
    return 0;
}
