#include "control/pipe.h"
#include "game/camera_settings.h"
#include "game/squad_shortcut.h"
#include "menu/controller.h"
#include "script/key_latch.h"
#include "script/mods_shortcut.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>

using namespace ef;
using namespace ef::control;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n";return 1;}} while (0)

namespace {
int protocol() {
    auto error=[](std::string_view text) {return parse(text).error;};
    {
        const auto p=parse("efmr/1 a-1.B_2 status");
        CHECK(p.error==Error::None && p.request.id=="a-1.B_2" && p.request.command==Command::Status);
    }
    CHECK(parse("efmr/1 r reload\n").request.command==Command::Reload && error("efmr/1 r reload\r\n")==Error::None);
    CHECK(parse("efmr/1 l list").request.command==Command::List);
    CHECK(parse("efmr/1 h hotkeys").request.command==Command::Hotkeys && command_name(Command::Hotkeys)=="hotkeys");
    CHECK(error("efmr/1 h hotkeys 0")==Error::Malformed);
    CHECK(parse("efmr/1 x diagnostics").request.command==Command::Diagnostics);
    CHECK(parse("efmr/1 x diagnostics hunting").request.diagnostics==DiagnosticPart::Hunting);
    CHECK(parse("efmr/1 x diagnostics probe").request.diagnostics==DiagnosticPart::Probe);
    CHECK(error("efmr/1 x diagnostics probe extra")==Error::Malformed);
    CHECK(error("efmr/1 x diagnostics unknown")==Error::Malformed);
    {
        const auto hide=parse("efmr/1 m mods hide"),show=parse("efmr/1 m mods show");
        CHECK(hide.error==Error::None && hide.request.alternate && show.error==Error::None && !show.request.alternate);
    }
    {
        const auto k=parse("efmr/1 k key 7 3"),b=parse("efmr/1 k key 4294967295 0 back");
        CHECK(k.error==Error::None && k.request.command==Command::Key && k.request.generation==7 && k.request.target==3 &&
              !k.request.alternate);
        CHECK(b.error==Error::None && b.request.generation==4294967295u && b.request.alternate);
    }
    {
        const auto b=parse("efmr/1 b button 2 1 5 secondary"),s=parse("efmr/1 s slider 2 0 3 -0.25e1");
        CHECK(b.error==Error::None && b.request.target==1 && b.request.control==5 && b.request.alternate);
        CHECK(s.error==Error::None && s.request.command==Command::Slider && s.request.value==-2.5f && s.request.control==3);
    }
    // Framing, characters and words.
    for (const char *bad:{"","efmr/1","efmr/1 a","efmr/1  a status","efmr/1 a status ","efmr/1 a\tstatus","efmr/1 a sta\x80tus",
                          "efmr/1 a status\n\n","EFMR/1 a status","efmr/x a status","efmr/01 a status","efmr/ a status",
                          "efmr/1 a mods","efmr/1 a mods toggle","efmr/1 a list 1","efmr/1 a key 1","efmr/1 a key 1 2 forward",
                          "efmr/1 a key 1 2 back back","efmr/1 a key 01 2","efmr/1 a key -1 2","efmr/1 a key 4294967296 2",
                          "efmr/1 a key 1 2 3 4 5 6","efmr/1 a button 1 2","efmr/1 a slider 1 2 3","efmr/1 a slider 1 2 3 nan",
                          "efmr/1 a slider 1 2 3 inf","efmr/1 a slider 1 2 3 1e40","efmr/1 a slider 1 2 3 0x10",
                          "efmr/1 a slider 1 2 3 1 2","efmr/1 a b c d e f g h i"})
        CHECK(error(bad)==Error::Malformed);
    CHECK(error(std::string_view("efmr/1 a status\0",16))==Error::Malformed);
    // The identifier is kept whenever it is valid.
    CHECK(parse("efmr/2 keep status").error==Error::Version && parse("efmr/2 keep status").request.id=="keep");
    CHECK(parse("efmr/1 keep jump").error==Error::UnknownCommand && parse("efmr/1 keep jump").request.id=="keep");
    CHECK(parse("efmr/1 keep key x 1").request.id=="keep");
    const std::string longId(MaxId+1,'i');
    CHECK(error("efmr/1 "+longId+" status")==Error::Malformed && parse("efmr/1 "+longId+" status").request.id.empty());
    CHECK(error("efmr/1 "+std::string(MaxId,'i')+" status")==Error::None);
    CHECK(error("efmr/1 a* status")==Error::Malformed && parse("efmr/1 a* status").request.id.empty());
    CHECK(error("efmr/1 a list"+std::string(MaxRequest,' '))==Error::TooLong);
    const std::string padded="efmr/1 a slider 1 2 3 1"+std::string(32,'0');
    CHECK(error(padded)==Error::Malformed);

    // Admission on the frame thread.
    Status status{true};
    status.generation=4;
    {
        const auto mods=fs::absolute("control-animation/Mods");
        fs::create_directories(mods/"Role"/"Dress");
        std::ofstream(mods/"Role"/"Dress"/"sway.ini")<<"[Present]\n$x=time\n";
        Scripts scripts;
        scripts.load(mods);
        auto send=[&](std::string_view line) {
            auto cmd=parse(line);
            if (cmd.error!=Error::None) return cmd.error;
            auto gate=admit(cmd.request,status);
            return gate==Error::None?animate(scripts,cmd.request):gate;
        };
        CHECK(send("efmr/1 a pause 3 0")==Error::Stale);
        CHECK(send("efmr/1 a speed 4 0 nan")==Error::Malformed);
        CHECK(send("efmr/1 a speed 4 0 4.01")==Error::Range);
        CHECK(send("efmr/1 a play 4 1")==Error::NotFound);
        CHECK(send("efmr/1 a pause 4 0")==Error::None);
        CHECK(send("efmr/1 a speed 4 0 1.5")==Error::None);
        Snapshot state;
        scripts.describe(state);
        auto json=list_reply("a",4,state);
        CHECK(json.find(R"("animations":[{"index":0,)")!=json.npos);
        CHECK(json.find(R"("paused":true,"speed":1.5)")!=json.npos);
        status.hidden=true;
        CHECK(send("efmr/1 a play 4 0")==Error::ModsHidden);
        status.hidden=false;
        CHECK(send("efmr/1 a play 4 0")==Error::None && !scripts.animations()[0].paused);
    }
    Request request;
    request.command=Command::Key;
    request.generation=4;
    CHECK(admit(request,status)==Error::None);
    request.generation=3;
    CHECK(admit(request,status)==Error::Stale);
    request.generation=4;
    status.hidden=true;
    CHECK(admit(request,status)==Error::ModsHidden);
    request.command=Command::Hotkeys;
    CHECK(admit(request,status)==Error::None);
    request.command=Command::Reload;
    CHECK(admit(request,status)==Error::None);
    request.command=Command::Mods;
    CHECK(admit(request,status)==Error::None);
    status.ready=false;
    CHECK(admit(request,status)==Error::NotReady);
    request.command=Command::Slider;
    request.target=2;request.control=5;request.value=0.5f;
    const auto a=action(request);
    CHECK(a.kind==ControlAction::Slider && a.target==2 && a.control==5 && a.value==0.5f && a.outcome==ControlAction::Pending);
    CHECK(outcome_error(ControlAction::Applied)==Error::None && outcome_error(ControlAction::Range)==Error::Range &&
          outcome_error(ControlAction::Pending)==Error::Failed && outcome_error(ControlAction::MenuDisabled)==Error::MenuDisabled);

    // Replies.
    CHECK(error_reply("a",Error::Stale)==R"({"protocol":1,"id":"a","ok":false,"error":"stale"})");
    CHECK(error_reply({},Error::TooLong)==R"({"protocol":1,"id":"","ok":false,"error":"too_long"})");
    CHECK(done_reply("x")==R"({"protocol":1,"id":"x","ok":true})");
    CHECK(mods_reply("m",true,false)==R"({"protocol":1,"id":"m","ok":true,"hidden":true,"changed":false})");
    status={true,false,true,false,9,12,3,1,2};
    CHECK(status_reply("s","1.1.0.1 abc",status)==
          R"({"protocol":1,"id":"s","ok":true,"version":"1.1.0.1 abc","ready":true,"generation":9,"hidden":false,)"
          R"("menuOnly":true,"reloading":false,"scripts":12,"nativeEntries":3,"fallbackPacks":1,"failures":2})");
    const Reload done{true,{},3,10,2,0,1,4,2,12.34};
    CHECK(reload_reply("r",done)==R"({"protocol":1,"id":"r","ok":true,"generation":3,"scripts":10,"nativeEntries":2,)"
          R"("fallbackPacks":0,"shaderConflicts":1,"failures":4,"unprovided":2,"ms":12.3})");
    CHECK(settled_line("r1,r2",done)==
          "Reload settled request=r1,r2 ok=1 generation=3 scripts=10 nativeEntries=2 fallbackPacks=0 shaderConflicts=1 failures=4 unprovided=2 ms=12.3");
    const Reload failed{false,"save",5};
    CHECK(reload_reply("r",failed)==R"({"protocol":1,"id":"r","ok":false,"error":"reload_failed","reason":"save","generation":5})");
    CHECK(settled_line("",failed)=="Reload settled request= ok=0 reason=save generation=5");
    Snapshot snapshot;
    auto &key=snapshot.keys.emplace_back();
    key.scope="a\"b\\c\x01\xff\xe4\xb8\xad";
    key.type="cycle";
    key.keys={"f8"};
    key.steps=3;
    key.variables={{"$x",1.5f},{"$y",NAN}};
    auto &menu=snapshot.menus.emplace_back();
    menu.section="nativemenumain";
    auto &slider=menu.controls.emplace_back();
    slider.id=2;slider.slider=true;slider.variable="$t";slider.value=0.5f;slider.min=0.25f;slider.max=0.75f;
    auto &button=menu.controls.emplace_back();
    button.id=1;button.page=1;button.image="resourceicon";button.enabled=true;
    button.primary=Action{{{Write::Cycle,"$o",3,1}},std::nullopt,false,true};
    const auto list=list_reply("l",6,snapshot);
    // Kept out of CHECK, whose stringified argument would re-read the escapes.
    const std::string scope=R"("scope":"a\"b\\c\u0001\ufffd)" "\xe4\xb8\xad" R"(")";
    CHECK(list.find(scope)!=std::string::npos);
    CHECK(list.find(R"("keys":["f8"],"back":[],"steps":3,"current":null,"on":false,)"
                    R"("variables":[{"name":"$x","value":1.5},{"name":"$y","value":null}])")!=std::string::npos);
    CHECK(list.find(R"({"id":2,"kind":"slider","page":null,"image":null,"enabled":false,"variable":"$t","value":0.5,"min":0.25,"max":0.75})")!=std::string::npos);
    CHECK(list.find(R"({"id":1,"kind":"button","page":1,"image":"resourceicon","enabled":true,)"
                    R"("primary":{"writes":[{"variable":"$o","kind":"cycle","operand":3,"value":1}],"page":null,"close":false,"run":true},)"
                    R"("secondary":null})")!=std::string::npos);
    CHECK(list.starts_with(R"({"protocol":1,"id":"l","ok":true,"generation":6,"keys":[{"index":0,)"));
    CHECK(list.find("truncated")==list.npos);
    // A reply exactly at the limit stays unchanged. An oversized first
    // item must not prevent a later usable control from being returned.
    snapshot.keys[0].section.assign(MaxReply-list.size(),'x');
    CHECK(list_reply("l",6,snapshot).size()==MaxReply);
    snapshot.menus[0].active=true;
    snapshot.keys[0].section.clear();
    snapshot.keys[0].keys.assign(70000,std::string(20,'k'));
    const auto partial=list_reply("l",6,snapshot);
    CHECK(partial.size()<=MaxReply && partial.ends_with("]}]}"));
    CHECK(partial.find(R"("truncated":true,"totalKeys":1,"totalMenus":1,"totalControls":2,"keys":[])")!=partial.npos);
    CHECK(partial.find(R"("controls":[{"id":1,"kind":"button")")!=partial.npos);
    Hotkeys oversized;
    oversized.keys.push_back({"scope","key","hold",snapshot.keys[0].keys});
    CHECK(hotkeys_reply("h",6,false,oversized)==error_reply("h",Error::TooLarge));
    return 0;
}

int files() {
    const auto request=parse("efmr/1 f files 7 512");
    CHECK(request.error==Error::None && request.request.command==Command::Files && command_name(Command::Files)=="files");
    CHECK(request.request.generation==7 && request.request.target==512);
    for (const char *bad:{"files","files 7","files 7 00","files -1 0","files 7 4294967296","files 7 0 1"})
        CHECK(parse(std::string("efmr/1 f ")+bad).error==Error::Malformed);
    Status status{true,true,false,false,7};
    CHECK(admit(request.request,status)==Error::None);
    ++status.generation;
    CHECK(admit(request.request,status)==Error::Stale);
    CHECK(files_reply("f",7,0,{})==R"({"protocol":1,"id":"f","ok":true,"generation":7,"files":[],"next":null})");
    std::vector<std::string_view> paths(512,"Mods\\sample.ini");
    paths.push_back("Mods\\tail.efpart");
    auto first=files_reply("f",7,0,paths);
    CHECK(first.ends_with(R"(],"next":512})") && first.find("tail")==first.npos);
    CHECK(files_reply("f",7,512,paths)==R"({"protocol":1,"id":"f","ok":true,"generation":7,"files":["Mods\\tail.efpart"],"next":null})");
    CHECK(files_reply("f",7,513,paths)==error_reply("f",Error::Range));
    CHECK(files_reply("f",7,UINT32_MAX,paths)==error_reply("f",Error::Range));
    // Count bytes after JSON escaping. The second path must be retried whole.
    std::string escaped(300000,'\\');
    paths={escaped,escaped};
    first=files_reply("f",7,0,paths);
    CHECK(first.size()<=MaxReply && first.ends_with(R"("],"next":1})"));
    CHECK(files_reply("f",7,1,paths).ends_with(R"("],"next":null})"));

    const auto root=fs::absolute("files-case"),mods=root/"Mods";
    fs::create_directories(mods);
    std::ofstream(root/"d3dx.ini")<<"[Include]\ninclude=bridge.ini\ninclude=..\\outside.ini\ninclude_recursive=Mods\n";
    std::ofstream(root/"bridge.ini")<<"[Constants]\nglobal $bridge=1\n";
    std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,entry-parts\nentry=a.ini\npart=p.efpart\n";
    std::ofstream(mods/"a.ini")<<"[Constants]\nglobal $original=1\n";
    std::ofstream(mods/"a.vkini")<<"[Constants]\nglobal $fallback=1\n";
    std::ofstream(mods/"a.efvk")<<"[Constants]\nglobal $native=1\n";
    std::ofstream(mods/"p.efpart")<<"[Present]\n$native=2\n";
    std::ofstream(mods/"skip.ini")<<"condition=0\n[Constants]\nglobal $disabled=1\n";
    std::ofstream(mods/"unselected.efvk")<<"[Constants]\nglobal $other=1\n";
    Scripts vm;
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks);
    // Break the package on disk before the first query. The loaded VM
    // still owns the original entry and its part until the next activation.
    std::ofstream(mods/"p.efpart")<<"[NativeMenuInvalid]\nactive=1\n";
    const auto loaded=vm.loaded_files();
    CHECK(vm.loaded_files().data()==loaded.data());
    CHECK(files_reply("f",7,0,loaded)==
          R"({"protocol":1,"id":"f","ok":true,"generation":7,"files":["bridge.ini","Mods\\a.efvk","Mods\\p.efpart"],"next":null})");
    vm.load(mods);
    CHECK(vm.stats().nativeEntries==0 && vm.stats().fallbackPacks==1);
    CHECK(files_reply("f",8,0,vm.loaded_files())==
          R"({"protocol":1,"id":"f","ok":true,"generation":8,"files":["bridge.ini","Mods\\a.vkini"],"next":null})");
    return 0;
}

int large_library() {
    const auto root=fs::absolute("control-large-case"),mods=root/"Mods";
    fs::create_directories(mods);
    std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-visuals\nentry=large.ini\n";
    std::ofstream script(mods/"large.efvk");
    script<<"namespace=Large\n[Constants]\nglobal $option=0\n[NativeActionSet]\nset=$option,1\n"
          <<"[NativeActionPage]\npage=1\n";
    for (int k=0;k<65;++k) script<<"[Key"<<k<<"]\nkey=f6\ntype="<<(k?"toggle":"hold")<<"\n";
    // Same counts as the 26-pack library. Only the last menu is active.
    for (int i=0;i<26;++i) {
        script<<"[NativeMenu"<<i<<"]\nactive="<<(i==25)<<"\ntoggle=f7\n"
              <<"panel=*,0,0,1,1,none\nbutton=*,0,0,1,1,none,NativeActionPage\n"
              <<"button=*,0,0,1,1,none,NativeActionSet\nenabled_if=0\n";
        for (int n=2;n<(i==25?477:479);++n) script<<"button=*,0,0,1,1,none,NativeActionSet\n";
    }
    script.close();
    Scripts vm;
    vm.load(mods);
    CHECK(!vm.stats().fallbackPacks && vm.stats().keys==65);
    camera::Settings camera;
    Hotkeys h;
    vm.hotkeys(h,{false,true,false,camera});
    const auto keys=hotkeys_reply("h",9,false,h);
    CHECK(h.menus.size()==26 && keys.size()<65536 && keys.find("controls")==keys.npos);
    Snapshot s;
    vm.describe(s);
    CHECK(s.truncated && s.totalControls==12452 && s.menus.size()==26);
    CHECK(s.menus.front().controls.empty() && s.menus.back().controls.size()==475);
    const auto list=list_reply("l",9,s);
    CHECK(list.size()<=MaxReply && list.ends_with("]}]}"));
    CHECK(list.find(R"("truncated":true,"totalKeys":65,"totalMenus":26,"totalControls":12452)")!=list.npos);
    CHECK(list.find(R"("keys":[{"index":1,)")!=list.npos && list.find(R"("menus":[{"index":25,)")!=list.npos);
    CHECK(list.find(R"("controls":[{"id":4,)")!=list.npos && list.find(R"("id":478,)")!=list.npos);
    std::cout<<"65 keys, 26 menus, 12452 controls: hotkeys="<<keys.size()<<" list="<<list.size()<<" bytes\n";
    ControlAction choose{ControlAction::Button,25,478};
    Frame frame{0,0,0,1000,500};
    frame.actions={&choose,1};
    vm.present(frame);
    CHECK(choose.outcome==ControlAction::Applied && vm.value("$\\large\\option")==1);
    // Force the compact output itself past the limit. Only whole controls
    // survive, including when an image name grows through JSON escaping.
    for (auto &c:s.menus.back().controls) c.image.assign(1600,'"');
    const auto full=list_reply("l",9,s);
    CHECK(full.size()<=MaxReply && full.size()>MaxReply-4096 && full.ends_with("]}]}"));
    CHECK(full.find(R"("id":4,)")!=full.npos && full.find(R"("id":478,)")==full.npos);
    return 0;
}

int reserved_keys() {
    const auto root=fs::absolute("reserved-keys-case"),mods=root/"Mods",pack=mods/"Role"/"Pack";
    fs::create_directories(pack);
    std::ofstream(pack/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-input\nentry=main.ini\n";
    std::ofstream(pack/"main.ini")<<"[Constants]\n";
    std::ofstream(pack/"main.efvk")<<R"(namespace=EFMIv1
[KeyToggleMods]
Key = no_modifiers VK_F11
[NativeMenuOne]
active=1
character=0
opener=10,10,30,30,none
toggle=/,f6,xb_guide
panel=*,0,0,10,10,none
)";
    std::ofstream(root/"efmr-options.ini")<<"[native]\nhud_key=f6\n";
    Scripts vm;
    vm.load(mods);
    CHECK(!vm.stats().fallbackPacks && vm.uses_single_key("/") && vm.uses_single_key("xb_guide"));
    CHECK(!vm.uses_single_key("f6") && !vm.uses_single_key("f11"));
    std::ofstream(root/"efmr-options.ini")<<"[native]\nmods_key=f9\n";
    vm.load(mods);
    CHECK(vm.uses_single_key("f6") && vm.uses_single_key("f11"));
    return 0;
}

int hotkeys() {
    const auto root=fs::absolute("hotkeys-case"),mods=root/"Mods",pack=mods/"Role"/"Pack";
    fs::create_directories(pack);
    std::ofstream(pack/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-input,entry-parts\nentry=main.ini\npart=panel.efpart\n";
    std::ofstream(pack/"main.ini")<<"[KeyReplaced]\nkey=f9\n";
    std::ofstream(pack/"main.efvk")<<R"(namespace=Shared
[KeyCycle]
type=cycle
key=ctrl f7
back=vk_f6 no_modifiers
$private=1,2,3
[KeyAction]
key=ps_cross
)";
    std::ofstream(pack/"panel.efpart")<<R"([NativeMenuOne]
active=1
character=0
opener=10,10,30,30,none
shortcut=0,f7
active_shortcut=2,f8,ps_circle
move=-1,2,ps_dpad_left
panel=*,0,0,10,10,none
)";
    std::ofstream(pack/"skip.ini")<<"condition=0\n[KeySkip]\nkey=f8\n";
    std::ofstream(pack/"unused.ini")<<"[Constants]\nglobal $extra=1\n";
    std::ofstream(pack/"other.vkini")<<"namespace=Shared\n[KeyOther]\nkey=y\n";
    std::ofstream(pack/"private.ini")<<"namespace=C:\\Users\\private\\bad.ini\n[KeyHidden]\nkey=z\n";
    std::ofstream(root/"efmr-options.ini")<<"[native]\nhud_key=f6\nmods_key=f7\noutline=on\noutline_key=f9\n";
    Scripts vm;
    vm.load(mods);
    Frame f{0,0,0,1000,500};
    vm.present(f);
    std::ostringstream log;
    ModsShortcut modsKey;
    squad::Shortcut outline;
    modsKey.configure(vm,log);
    outline.configure(vm,log);
    CHECK(!modsKey.enabled() && outline.enabled());
    auto cam=camera::parse_settings("[camera]\ntoggle=f9\nhold=f8\n");
    CHECK(cam.valid);
    // Published camera keys keep their names after losing a conflict.
    cam.keys[camera::Toggle]=cam.keys[camera::Hold]=0;
    Hotkeys h;
    vm.hotkeys(h,{false,modsKey.enabled(),outline.enabled(),cam});
    CHECK(h.files.size()==4 && h.keys.size()==4 && h.menus.size()==1 && h.outline);
    CHECK(h.keys[0].file==h.keys[1].file && h.keys[0].scope==h.keys[2].scope && h.keys[0].file!=h.keys[2].file);
    CHECK(h.files.at(*h.keys[0].file)==R"(Mods\Role\Pack\main.efvk)" && h.files.at(*h.keys[2].file).ends_with("other.vkini"));
    CHECK(h.files.at(*h.menus[0].file)==R"(Mods\Role\Pack\panel.efpart)" && h.keys[3].scope.empty());
    CHECK(h.menus[0].bindings.size()==7 && h.menus[0].active && !h.menus[0].open);
    const auto json=hotkeys_reply("h",7,false,h);
    auto has=[&](std::string_view s){return json.find(s)!=json.npos;};
    CHECK(has(R"("generation":7,"hidden":false,"menuOnly":false,"menu":true,"outline":true)"));
    CHECK(has(R"("keys":["ps_cross","xb_a","ns_b"])"));
    CHECK(has(R"("event":"shortcut","chords":["f7"],"page":0,"enabled":false)"));
    CHECK(has(R"("event":"active_shortcut","chords":["f8","ps_circle","xb_b","ns_a"],"page":2,"enabled":true)"));
    CHECK(has(R"("event":"move","chords":["ps_dpad_left","xb_dpad_left","ns_dpad_left"],"dx":-1,"dy":2)"));
    CHECK(has(R"("event":"open_at")") && has(R"("event":"close","chords":["escape"])"));
    CHECK(has(R"("id":"framework:hud_key","key":"f6","disabledBy":{"key":0})"));
    CHECK(has(R"("id":"framework:mods_key","key":"f7","disabledBy":{"menu":0,"binding":0})"));
    CHECK(has(R"("id":"framework:outline_key","key":"f9","disabledBy":null)"));
    CHECK(has(R"("hunting":false)") && has(R"("id":"framework:reload","key":"f10","disabledBy":null)"));
    CHECK(has(R"("id":"framework:capture","key":"ctrl f8","disabledBy":null)"));
    CHECK(has(R"("id":"framework:skip","key":"ctrl f9","disabledBy":null)"));
    CHECK(has(R"("id":"camera:toggle","key":"f9","disabledBy":{"row":"framework:outline_key"})"));
    CHECK(has(R"("id":"camera:hold","key":"f8","disabledBy":{"menu":0,"binding":1})"));
    CHECK(has(R"("pad":{"pad_chord":"l3+r3","pad_move":"left","pad_turn":"right","pad_rise":"rt","pad_sink":"lt",)"
              R"("pad_roll_left":"lb","pad_roll_right":"rb","pad_zoom_in":"up","pad_zoom_out":"down","pad_fast":"l3","pad_reset":"r3"})"));
    CHECK(!has("private\\") && !has("$private") && !has("skip.ini") && !has("unused.ini") && !has("keyreplaced"));
    CHECK(!has("controls") && !has("variables") && !has("writes") && !has("Users"));
    CHECK(hotkeys_reply("h",7,true,h).find(R"("page":2,"enabled":false)")!=std::string::npos);
    CHECK(!vm.stats().keyActivations && !vm.stats().errors);
    std::ofstream(root/"efmr-options.ini")<<"[native]\nreload_key=f6\nhud_key=f6\ncapture_key=f8\nskip_key=f11\n";
    cam=camera::parse_settings("[camera]\npad_toggle=off\npad_chord=y+a\npad_move=right\npad_turn=left\n"
        "pad_rise=lt\npad_sink=rt\npad_fast=off\npad_reset=a\n");
    CHECK(cam.valid);
    vm.load(mods);
    FrameworkKeys keys;
    auto snapshot=[&] {
        keys.configure(vm,true,log);
        modsKey.configure(vm,log);
        vm.hotkeys(h,{false,modsKey.enabled(),false,cam,true,keys.capture.code!=0,keys.skip.code!=0});
        return hotkeys_reply("h",8,false,h);
    };
    const auto changed=snapshot();
    CHECK(changed.find(R"("hunting":true)")!=changed.npos);
    CHECK(changed.find(R"("padToggle":false)")!=changed.npos);
    CHECK(changed.find(R"("pad":{"pad_chord":"y+a","pad_move":"right","pad_turn":"left","pad_rise":"lt","pad_sink":"rt",)"
                       R"("pad_roll_left":"lb","pad_roll_right":"rb","pad_zoom_in":"up","pad_zoom_out":"down","pad_fast":"off","pad_reset":"a"})")!=changed.npos);
    CHECK(changed.find(R"("id":"framework:reload","key":"f6","disabledBy":null)")!=changed.npos);
    CHECK(changed.find(R"("id":"framework:hud_key","key":"f6","disabledBy":{"row":"framework:reload"})")!=changed.npos);
    CHECK(changed.find(R"("id":"framework:capture","key":"f8","disabledBy":{"menu":0,"binding":1})")!=changed.npos);
    CHECK(changed.find(R"("id":"framework:skip","key":"f11","disabledBy":{"row":"framework:mods_key"})")!=changed.npos);
    std::ofstream(root/"efmr-options.ini")<<"[native]\ncapture_key=ctrl k\nskip_key=ctrl k\n";
    vm.load(mods);
    const auto same=snapshot();
    CHECK(same.find(R"("id":"framework:skip","key":"ctrl k","disabledBy":{"row":"framework:capture"})")!=same.npos);
    CHECK(keys.capture.code=='K' && !keys.skip.code);
    return 0;
}

int scripts() {
    const auto root=fs::absolute("control-case"),mods=root/"Mods";
    fs::remove_all(root);
    fs::create_directories(mods/"Keys");
    fs::create_directories(mods/"Pack");
    std::ofstream(mods/"Keys"/"keys.ini")<<R"(namespace=Test
[Constants]
global $cyc=0
global $act=0
global $up=0
global $hold=0
global $tog=0
[KeyCycle]
key=f8
back=f6
type=cycle
$cyc=0,1,2
[KeyAct]
key=j
$act=5
post run=CommandListUp
[CommandListUp]
$up=$up+1
[KeyHold]
key=h
type=hold
$hold=1
[KeyToggle]
key=t
type=toggle
$tog=1
[KeyOff]
key=o
$\panel\active=0
)";
    std::ofstream(mods/"Pack"/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-visuals\nentry=menu.ini\n";
    std::ofstream(mods/"Pack"/"menu.efvk")<<R"(namespace=Panel
[Constants]
global $active=1
global persist $outfit=0
global persist $tint=0.5
global $unlocked=0
global $flag=0
[NativeMenuMain]
active=$active
design=1000,500
toggle=f7
button=1,50,50,100,80,none,NativeActionNext,NativeActionReset
slider=1,50,200,300,30,none,$tint,0,1,0.25
button=2,50,300,100,80,none,NativeActionLocked
enabled_if=$unlocked
panel=*,0,0,10,10,none
[NativeActionNext]
cycle=$outfit,3
[NativeActionReset]
set=$outfit,0
page=2
[NativeActionLocked]
set=$flag,1
)";
    Scripts vm;
    vm.load(mods);
#undef CHECK
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}} while (0)
    CHECK(vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks && !vm.options().menuOnly);
    float tick=0;
    auto run=[&](std::vector<ControlAction> actions,std::set<std::string> keys={}) {
        Frame f;
        f.time=tick+=0.01f;
        f.width=1000;f.height=500;
        f.pressed=[keys](std::string_view k){return keys.contains(std::string(k));};
        f.actions=actions;
        vm.present(f);
        return actions;
    };
    auto value=[&](std::string name){return vm.value(name);};
    auto key=[](u32 index,bool back=false){return ControlAction{ControlAction::Key,index,0,back};};
    auto button=[](u32 control,bool secondary=false,u32 menu=0){return ControlAction{ControlAction::Button,menu,control,secondary};};
    auto slider=[](u32 control,float x,u32 menu=0){return ControlAction{ControlAction::Slider,menu,control,false,x};};
    run({});

    Snapshot snapshot;
    vm.describe(snapshot);
    CHECK(snapshot.keys.size()==5 && snapshot.menus.size()==1);
    CHECK(snapshot.keys[0].type=="cycle" && snapshot.keys[0].section=="keycycle" && snapshot.keys[0].keys==std::vector<std::string>{"f8"});
    CHECK(snapshot.keys[0].back==std::vector<std::string>{"f6"} && snapshot.keys[0].steps==3 && snapshot.keys[0].scope=="test");
    CHECK(snapshot.keys[0].variables.size()==1 && snapshot.keys[0].variables[0].name=="$\\test\\cyc");
    CHECK(snapshot.keys[1].type=="activate" && snapshot.keys[2].type=="hold" && snapshot.keys[3].type=="toggle");
    const auto &panel=snapshot.menus[0];
    CHECK(panel.section=="nativemenumain" && panel.scope=="panel" && panel.active && !panel.open && panel.page==1);
    CHECK(panel.controls.size()==3);
    const auto &next=panel.controls[0],&tint=panel.controls[1],&locked=panel.controls[2];
    CHECK(next.id==1 && !next.slider && next.enabled && next.page==1u && next.primary && next.secondary);
    CHECK(next.primary->writes.size()==1 && next.primary->writes[0].kind==Write::Cycle && next.primary->writes[0].operand==3);
    CHECK(next.primary->writes[0].variable=="$\\panel\\outfit" && !next.primary->page);
    CHECK(next.secondary->writes[0].kind==Write::Set && next.secondary->page==2u);
    CHECK(tint.id==2 && tint.slider && tint.variable=="$\\panel\\tint" && tint.value==0.5f && tint.min==0.25f && tint.max==0.75f);
    CHECK(locked.id==3 && !locked.enabled && locked.page==2u);

    // Keys act as a short tap of the bound key.
    CHECK(run({key(0)})[0].outcome==ControlAction::Applied && value("$\\test\\cyc")==1);
    CHECK(run({key(0,true)})[0].outcome==ControlAction::Applied && value("$\\test\\cyc")==0);
    CHECK(run({key(1)})[0].outcome==ControlAction::Applied && value("$\\test\\act")==5 && value("$\\test\\up")==0);
    run({});
    CHECK(value("$\\test\\up")==1);
    CHECK(run({key(2)})[0].outcome==ControlAction::Unsupported && run({key(1,true)})[0].outcome==ControlAction::Unsupported);
    CHECK(run({key(9)})[0].outcome==ControlAction::NotFound);
    CHECK(run({key(3)})[0].outcome==ControlAction::Applied && value("$\\test\\tog")==1);
    run({});
    CHECK(value("$\\test\\tog")==1);
    CHECK(run({key(3)})[0].outcome==ControlAction::Applied && value("$\\test\\tog")==0);
    run({},{"f8"});run({});
    CHECK(value("$\\test\\cyc")==1);

    // Menu controls go through the controller's own edit group.
    CHECK(run({button(1)})[0].outcome==ControlAction::Applied && value("$\\panel\\outfit")==1);
    CHECK(run({button(1,true)})[0].outcome==ControlAction::Applied && value("$\\panel\\outfit")==0);
    vm.describe(snapshot);
    CHECK(snapshot.menus[0].page==2);
    CHECK(run({slider(2,0.6f)})[0].outcome==ControlAction::Applied && value("$\\panel\\tint")==0.6f);
    for (float outside:{0.8f,0.2f,NAN}) CHECK(run({slider(2,outside)})[0].outcome==ControlAction::Range);
    CHECK(value("$\\panel\\tint")==0.6f);
    CHECK(run({slider(1,0.5f)})[0].outcome==ControlAction::Unsupported);
    CHECK(run({button(2)})[0].outcome==ControlAction::Unsupported);
    CHECK(run({button(4)})[0].outcome==ControlAction::Unsupported);
    CHECK(run({button(3)})[0].outcome==ControlAction::Unavailable && !value("$\\panel\\flag"));
    CHECK(run({button(9)})[0].outcome==ControlAction::NotFound && run({button(0)})[0].outcome==ControlAction::NotFound);
    CHECK(run({button(1,false,1)})[0].outcome==ControlAction::NotFound);
    {
        // One action per menu and frame. The rest wait.
        auto both=run({button(1),slider(2,0.3f)});
        CHECK(both[0].outcome==ControlAction::Applied && both[1].outcome==ControlAction::Pending);
        CHECK(run({both[1]})[0].outcome==ControlAction::Applied && value("$\\panel\\tint")==0.3f);
        auto mixed=run({key(0),button(1)});
        CHECK(mixed[0].outcome==ControlAction::Applied && mixed[1].outcome==ControlAction::Applied);
        CHECK(value("$\\panel\\outfit")==2 && value("$\\test\\cyc")==2);
    }
    CHECK(vm.persist(root/"efmr-user.ini"));
    {
        std::ifstream in(root/"efmr-user.ini");
        std::stringstream text;
        text<<in.rdbuf();
        CHECK(text.str().find("$\\panel\\outfit = 2")!=std::string::npos && text.str().find("$\\panel\\tint")!=std::string::npos);
    }
    CHECK(run({key(4)})[0].outcome==ControlAction::Applied);
    CHECK(run({button(1)})[0].outcome==ControlAction::Inactive);
    vm.describe(snapshot);
    CHECK(!snapshot.menus[0].active);
    CHECK(!vm.stats().errors);

    // Menu-only mode silences script keys but not menus, actions or runtime keys.
    std::ostringstream log;
    ModsShortcut shortcut;
    std::ofstream(root/"efmr-options.ini")<<"[native]\nmods_key=f8\n";
    vm.load(mods);
    shortcut.configure(vm,log);
    CHECK(!vm.options().menuOnly && vm.uses_single_key("f8") && !shortcut.enabled());
    Hotkeys h;
    camera::Settings camera;
    vm.hotkeys(h,{false,shortcut.enabled(),false,camera});
    CHECK(h.shortcuts.size()==6 && h.shortcuts[1].index==0 && !h.shortcuts[1].binding);
    // A marker covers children, including backward bindings. A sibling
    // with the same path prefix keeps its own bindings.
    fs::create_directories(mods/"Keys"/"Child");
    fs::create_directories(mods/"KeysOther");
    std::ofstream(mods/"Keys"/"efmr-menu-only.txt");
    std::ofstream(mods/"Keys"/"Child"/"extra.ini")<<"[KeyExtra]\nkey=f5\n$test=1\n";
    std::ofstream(mods/"KeysOther"/"other.ini")<<"namespace=Other\n[KeyOther]\nkey=j\n$x=7\n";
    vm.load(mods);
    shortcut.configure(vm,log);
    CHECK(!vm.options().menuOnly && !vm.uses_single_key("f8") && shortcut.enabled());
    CHECK(!vm.uses_single_key("f6") && !vm.uses_single_key("f5") && vm.uses_single_key("j"));
    run({});run({},{"j","f8"});run({});
    CHECK(value("$\\other\\x")==7 && !value("$\\test\\act") && !value("$\\test\\cyc"));
    vm.hotkeys(h,{false,shortcut.enabled(),false,camera});
    const auto cycle=std::find_if(h.keys.begin(),h.keys.end(),[](const auto &k){return k.section=="keycycle";});
    CHECK(cycle!=h.keys.end() && cycle->keys.empty() && cycle->back.empty());
    CHECK(run({key(u32(cycle-h.keys.begin()))})[0].outcome==ControlAction::Applied && value("$\\test\\cyc")==1);
    fs::remove(mods/"Keys"/"efmr-menu-only.txt");
    fs::remove(mods/"Keys"/"Child"/"extra.ini");
    fs::remove(mods/"KeysOther"/"other.ini");
    vm.load(mods);
    CHECK(vm.uses_single_key("f8") && vm.uses_single_key("f6"));
    std::ofstream(root/"efmr-options.ini")<<"[native]\nmods_key=f8\nmenu_only=on\n";
    vm.load(mods);
    shortcut.configure(vm,log);
    CHECK(vm.options().valid && vm.options().menuOnly && !vm.uses_single_key("f8") && shortcut.enabled());
    CHECK(vm.uses_single_key("f7"));
    vm.hotkeys(h,{false,shortcut.enabled(),false,camera});
    CHECK(h.menuOnly && !h.shortcuts[1].index && h.shortcuts[1].row.empty());
    run({});
    for (const char *pressed:{"f8","f6","j","t","h"}) {run({},{pressed});run({});}
    CHECK(!value("$\\test\\cyc") && !value("$\\test\\act") && !value("$\\test\\tog") && !value("$\\test\\hold"));
    CHECK(run({key(0)})[0].outcome==ControlAction::Applied && value("$\\test\\cyc")==1);
    run({},{"f7"});
    CHECK(!vm.overlay().empty());
    run({});run({},{"f7"});
    CHECK(vm.overlay().empty());
    CHECK(run({slider(2,0.7f)})[0].outcome==ControlAction::Applied && value("$\\panel\\tint")==0.7f);
    std::ofstream(root/"efmr-options.ini")<<"[native]\nmenu=off\n";
    vm.load(mods);
    CHECK(run({button(1)})[0].outcome==ControlAction::MenuDisabled);
    vm.hotkeys(h,{false,true,false,camera});
    CHECK(!h.menu && !h.menus[0].active && !vm.uses_single_key("f7"));
    for (const char *bad:{"[native]\nmenu_only=yes\n","[native]\nmenu_only=on\nmenu_only=off\n"}) {
        std::ofstream(root/"efmr-options.ini")<<bad;
        vm.load(mods);
        CHECK(!vm.options().valid && !vm.options().menu && !vm.options().menuOnly);
    }
    CHECK(!vm.stats().errors);
#undef CHECK
#define CHECK(x) do {if (!(x)) {std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n";return 1;}} while (0)
    return 0;
}

HANDLE open_client(const std::wstring &name) {
    for (int attempt=0;attempt<100;++attempt) {
        const HANDLE pipe=CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
        if (pipe!=INVALID_HANDLE_VALUE) {
            DWORD mode=PIPE_READMODE_MESSAGE;
            SetNamedPipeHandleState(pipe,&mode,nullptr,nullptr);
            return pipe;
        }
        if (GetLastError()!=ERROR_PIPE_BUSY && GetLastError()!=ERROR_FILE_NOT_FOUND) break;
        WaitNamedPipeW(name.c_str(),50);
        Sleep(10);
    }
    return INVALID_HANDLE_VALUE;
}

std::string transact(HANDLE pipe,std::string_view request) {
    DWORD bytes=0;
    if (!WriteFile(pipe,request.data(),DWORD(request.size()),&bytes,nullptr)) return "<write>";
    std::string reply(1<<16,'\0');
    if (!ReadFile(pipe,reply.data(),DWORD(reply.size()),&bytes,nullptr)) return "<read>";
    reply.resize(bytes);
    return reply;
}

int pipe_pair() {
    const auto name=L"\\\\.\\pipe\\EFMR.Control.test."+std::to_wstring(GetCurrentProcessId());
    Server server;
    CHECK(server.start(name,"1.1.0.0 test",{1500,300,300,1000})==0);
    {
        // The first instance owns the name. A single-instance pipe reports busy.
        Server squatter;
        const DWORD refused=squatter.start(name,"other");
        CHECK(refused==ERROR_PIPE_BUSY || refused==ERROR_ACCESS_DENIED);
    }
    // The pipe thread answers status and refuses other commands before frames run.
    auto client=open_client(name);
    CHECK(client!=INVALID_HANDLE_VALUE);
    CHECK(transact(client,"efmr/1 s status")==status_reply("s","1.1.0.0 test",Status{}));
    CHECK(transact(client,"efmr/1 l list")==error_reply("l",Error::NotReady));
    CHECK(transact(client,"efmr/1 h hotkeys")==error_reply("h",Error::NotReady));
    CHECK(transact(client,"efmr/1 f files 0 0")==error_reply("f",Error::NotReady));
    CHECK(transact(client,"hello")==error_reply({},Error::Malformed));
    CHECK(transact(client,"efmr/9 v status")==error_reply("v",Error::Version));
    CHECK(transact(client,std::string(5000,'x'))==error_reply({},Error::TooLong));
    CHECK(transact(client,"efmr/1 a status\n").find(R"("ok":true)")!=std::string::npos);
    {
        // A second client waits while the first is connected.
        const HANDLE other=CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
        CHECK(other==INVALID_HANDLE_VALUE && GetLastError()==ERROR_PIPE_BUSY);
    }
    Status ready{true};
    ready.generation=3;
    server.publish(ready);
    CHECK(transact(client,"efmr/1 s status").find(R"("ready":true,"generation":3)")!=std::string::npos);
    // The frame thread answers queued requests.
    auto frame=[&](auto respond) {
        for (int i=0;i<400 && !server.waiting();++i) Sleep(5);
        size_t served=0;
        for (const auto &exchange:server.take())
            if (server.begin(*exchange)) {
                server.complete(*exchange,respond(exchange->request));
                ++served;
            }
        return served;
    };
    {
        std::string reply;
        std::thread asking([&]{reply=transact(client,"efmr/1 k1 key 3 2 back");});
        const auto served=frame([](const Request &r) {
            return r.command==Command::Key && r.generation==3 && r.target==2 && r.alternate?done_reply(r.id):error_reply(r.id,Error::Failed);
        });
        asking.join();
        CHECK(served==1 && reply==done_reply("k1"));
    }
    // Nobody answers: the request times out and never reaches a frame.
    CHECK(transact(client,"efmr/1 late key 3 0")==error_reply("late",Error::Timeout));
    CHECK(!server.waiting() && server.take().empty());
    // A request taken but answered too late is dropped.
    {
        std::string reply;
        std::thread asking([&]{reply=transact(client,"efmr/1 slow list");});
        for (int i=0;i<400 && !server.waiting();++i) Sleep(5);
        auto taken=server.take();
        CHECK(taken.size()==1 && server.begin(*taken[0]));
        asking.join();
        CHECK(reply==error_reply("slow",Error::Timeout));
        server.complete(*taken[0],"ignored");
        CHECK(taken[0]->state==Exchange::State::Abandoned && taken[0]->reply.empty());
    }
    CloseHandle(client);
    // A client that connects and sends nothing is dropped after the idle time.
    client=open_client(name);
    CHECK(client!=INVALID_HANDLE_VALUE);
    Sleep(2500);
    CHECK(transact(client,"efmr/1 s status").starts_with("<"));
    CloseHandle(client);
    client=open_client(name);
    CHECK(client!=INVALID_HANDLE_VALUE);
    CHECK(transact(client,"efmr/1 s status").find(R"("ok":true)")!=std::string::npos);
    // Stopping releases a waiting client.
    {
        std::string reply;
        std::thread asking([&]{reply=transact(client,"efmr/1 r reload");});
        for (int i=0;i<400 && !server.waiting();++i) Sleep(5);
        server.stop();
        asking.join();
        CHECK(reply==error_reply("r",Error::Closing) || reply.starts_with("<"));
    }
    CloseHandle(client);
    return 0;
}
}

int main() {
    if (const int failed=protocol()) return failed;
    if (const int failed=files()) return failed;
    if (const int failed=hotkeys()) return failed;
    if (const int failed=reserved_keys()) return failed;
    if (const int failed=large_library()) return failed;
    if (const int failed=scripts()) return failed;
    if (const int failed=pipe_pair()) return failed;
    std::cout<<"control ok\n";
    return 0;
}
