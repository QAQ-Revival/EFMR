#include "script/scripts.h"
#include <fstream>
#include <iostream>

namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed "<<__LINE__<<" "<<#x<<"\n"<<vm.diagnostics(4)<<vm.unprovided();return 1;}} while(0)

// Every way a $ variable can get a value, and two reads that nothing provides.
int main() {
    ef::Scripts vm;
    const fs::path base=fs::absolute("unprovided-case"),mods=base/"Mods";
    fs::remove_all(base);
    fs::create_directories(base/"qaqm/cache");
    fs::create_directories(mods/"Pack/Core");
    std::ofstream(base/"d3dx.ini")<<"[Include]\ninclude = qaqm\\root.ini\ninclude_recursive = Mods\n";
    std::ofstream(base/"qaqm/root.ini")<<"[IncludePersist]\ninclude=active.ini\n";
    std::ofstream(base/"qaqm/active.ini")<<"[IncludeOne]\ninclude=cache\\enabled.ini\n";
    // A bridge file declares the persistent value that a pack reads.
    std::ofstream(base/"qaqm/cache/enabled.ini")<<"namespace=QAQM\\Persist\\Bridge_Test\n[Constants]\n"
        "global persist $Head=1\n";
    // A saved value applies only to a declared persistent variable.
    std::ofstream(base/"efmr-user.ini")<<"$\\qaqm\\persist\\bridge_test\\head = 0.5\n"
        "$\\qaqm\\persist\\bridge_test\\saved = 0.5\n";
    std::ofstream(mods/"a.ini")<<R"(namespace=A
[Constants]
global $declared=1
[KeyCycle]
key = alt 1
type = cycle
$keyed = 0,1
[Present]
local $temporary = 1
$assigned = $temporary
$\B\fromA = 3
$sum = $declared+$assigned+$keyed+$\QAQM\Persist\Bridge_Test\Head
$sum = $sum+$\QAQM\Persist\Bridge_Test\Saved
$sum = $sum+$missing
)";
    std::ofstream(mods/"b.ini")<<"namespace=B\n[Present]\n$read = $fromA\n";
    std::ofstream(mods/"Pack/ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu-palette\nentry=Core/Color.ini\n";
    std::ofstream(mods/"Pack/Core/Color.efvk")<<R"(namespace=Test
[Present]
$\Own\Color\aspect = 1
palette.layout = Own\Color
$operation = $\Own\Color\action+$\Own\Color\hval
)";
    vm.load(mods);
    CHECK(!vm.stats().invalid && vm.stats().nativeEntries==1);
    CHECK(vm.stats().unprovided==2);
    CHECK(vm.unprovided()==
        "Unprovided variable $\\qaqm\\persist\\bridge_test\\saved first read Mods\\a.ini:13\n"
        "Unprovided variable $\\a\\missing first read Mods\\a.ini:14\n");
    std::cout<<"unprovided ok\n";
}
