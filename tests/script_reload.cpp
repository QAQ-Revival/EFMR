#include "script/reload.h"
#include <fstream>
#include <iostream>
#include <thread>

using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failure line "<<__LINE__<<": " #x "\n";return 1;}}while(0)

int main() {
    using Status=ScriptReload::Status;
    using namespace std::chrono_literals;
    const auto root=fs::absolute("reload-case"),mods=root/"Mods",values=root/"efmr-user.ini";
    fs::create_directories(mods);
    std::ofstream(root/"d3dx.ini")<<"[Include]\ninclude_recursive=Mods\n";
    fs::create_directories(root/"Core"/"EFMI");
    std::ofstream(root/"Core"/"EFMI"/"clock.ini")<<"namespace=Framework\n[Present]\n$wall=time\n";
    std::ofstream(values)<<"[Constants]\n";
    auto rule=[&](int n) {
        std::ofstream(mods/"rule.ini")<<"[ShaderRegexTest]\nshader_model=ps_5_0\n"
            "[ShaderRegexTest.SpirvPatternA]\n^@zz_globals$\n[ShaderRegexTest.SpirvPatternA.Replace]\n"
            "%value = OpConstant %zz_int "<<n<<"\n@zz_globals\n";
    };
    rule(1);
    std::ofstream(root/"d3dx_user.ini")<<"[Constants]\n$\\case\\fallback=8\n$\\case\\fallback=9\n";
    auto write=[&](int version) {
        std::ofstream(mods/"version.ini")<<"namespace=Case\n[Constants]\nglobal $version="<<version<<R"(
global persist $choice=2
global persist $fallback=1
[Present]
$seconds=time
$frames=frame_number
[TextureOverrideDraw]
hash=12345678
handling=skip
$choice=$choice+1
drawindexed=3,$version,0
[CustomShaderPrewarm]
cs=sample.hlsl
dispatch=1,1,1
)";
    };
    Scripts vm;
    ScriptReload reload;
    ScriptReload::Build build;
    auto wait=[&](fs::path folder) {
        auto end=std::chrono::steady_clock::now()+5s;
        while (std::chrono::steady_clock::now()<end) {
            auto status=reload.poll(folder,false);
            if (status!=Status::Working) return status;
            std::this_thread::sleep_for(1ms);
        }
        return Status::Working;
    };
    auto draw=[&] {
        auto result=vm.execute(Input{0x12345678,3});
        return result.skip && !result.failed && result.draws.size()==1?result.draws[0].draw.first:0u;
    };
    write(10);
    vm.load(mods);
    CHECK(vm.animations().size()==1 && vm.animations()[0].source=="Mods\\version.ini");
    vm.present(Frame{2});
    CHECK(vm.value("$\\case\\seconds")==2 && vm.value("$\\case\\frames")==2);
    CHECK(!reload.active() && reload.poll(mods,false)==Status::Idle);
    CHECK(!reload.activate(vm,build));
    write(20);
    CHECK(reload.poll(mods,true)==Status::Working);
    CHECK(draw()==10 && wait(mods)==Status::Ready);
    // A new key press supersedes even a fully prepared but unpublished build.
    write(30);
    CHECK(reload.poll(mods,true)==Status::Working);
    CHECK(wait(mods)==Status::Ready && draw()==10);
    // A change after preparation still belongs to the new script generation.
    CHECK(vm.speed_animation(0,2));
    vm.present(Frame{3});
    CHECK(vm.value("$\\case\\seconds")==4 && vm.value("$\\case\\frames")==4);
    CHECK(vm.pause_animation(0,true));
    CHECK(vm.value("$\\case\\choice")==4 && vm.persist(values));
    CHECK(reload.activate(vm,build));
    vm.present(Frame{9});
    CHECK(vm.animations().size()==1 && vm.animations()[0].paused && vm.animations()[0].speed==2);
    CHECK(vm.value("$\\case\\seconds")==4 && vm.value("$\\case\\frames")==4);
    CHECK(vm.value("$\\framework\\wall")==9 && vm.play_animation(0));
    vm.present(Frame{9.5f});
    CHECK(vm.value("$\\case\\seconds")==5 && vm.value("$\\case\\frames")==6);
    CHECK(!build.rulesChanged && vm.shader_rules().size()==1);
    CHECK(build.shaders.size()==1 && build.shaders.front().filename()=="sample.hlsl");
    CHECK(vm.value("$\\case\\choice")==4 && draw()==30);
    CHECK(vm.value("$\\case\\fallback")==9);
    CHECK(wait(mods)==Status::Idle);
    rule(2);
    CHECK(reload.poll(mods,true)==Status::Working && wait(mods)==Status::Ready);
    std::ofstream(root/"d3dx_user.ini")<<"[Constants]\n$\\case\\fallback=11\n";
    CHECK(reload.activate(vm,build) && vm.value("$\\case\\fallback")==11);
    CHECK(build.rulesChanged);
    CHECK(wait(mods)==Status::Idle);

    // The main INI can redirect the legacy baseline. A same-length change
    // during preparation must be visible even with a restored write time.
    fs::create_directories(root/"settings");
    const auto custom=root/"settings"/"choice.ini";
    std::ofstream(root/"d3dx.ini")<<"[Include]\nuser_config=settings/choice.ini\ninclude_recursive=Mods\n";
    std::ofstream(custom)<<"[Constants]\n$\\case\\fallback=31\n";
    const auto savedTime=fs::last_write_time(custom);
    CHECK(reload.poll(mods,true)==Status::Working && wait(mods)==Status::Ready);
    std::ofstream(custom)<<"[Constants]\n$\\case\\fallback=42\n";
    fs::last_write_time(custom,savedTime);
    CHECK(reload.activate(vm,build) && vm.value("$\\case\\fallback")==42);
    CHECK(wait(mods)==Status::Idle);
    CHECK(draw()==30 && vm.persist(values) && fs::last_write_time(custom)==savedTime);

    // A failed scan and a failed save both leave the live VM untouched.
    auto missing=root/"missing";
    CHECK(reload.poll(missing,true)==Status::Working);
    CHECK(wait(missing)==Status::Failed && !reload.activate(vm,build));
    CHECK(draw()==30);
    write(40);
    CHECK(reload.poll(mods,true)==Status::Working);
    CHECK(wait(mods)==Status::Ready && !vm.persist(missing/"no.ini"));
    reload.discard();
    CHECK(!reload.activate(vm,build) && draw()==30);
    CHECK(reload.poll(mods,true)==Status::Working);
    reload.close();
    CHECK(!reload.active() && draw()==30);
    // Shutdown also wakes a worker waiting for the frame boundary.
    CHECK(reload.poll(mods,true)==Status::Working && wait(mods)==Status::Ready);
    reload.close();
    CHECK(!reload.active() && draw()==30);
}
