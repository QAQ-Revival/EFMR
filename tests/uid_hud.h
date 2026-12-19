#pragma once
bool hud_visibility() {
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    CHECK(s.methods.addUiMask==&w.classes[9].methods[0]);
    auto &list=w.manager.configs;
    HudVisibility hud;
    w.manager.alive=false;
    CHECK(hud.update(s,true,1)==HudStatus::Unavailable && !hud.owned());
    CHECK(hud.update(s,true,2)==HudStatus::Unavailable && w.manager.calls==1);
    w.manager.alive=true;
    list={"Cutscene"};
    CHECK(hud.update(s,true,501)==HudStatus::Hidden && hud.owned());
    CHECK((list==std::vector<std::string>{"Cutscene","EFMR.HideHUD"}));
    // A later entry from the game takes precedence and stays in place.
    list.push_back("Gacha");
    CHECK(hud.update(s,true,1001)==HudStatus::Hidden && list.size()==3);
    // A new session starts with an empty list.
    list.clear();
    CHECK(hud.update(s,true,1200)==HudStatus::Hidden && list.empty());
    CHECK(hud.update(s,true,1501)==HudStatus::Hidden && list.size()==1);
    list.insert(list.begin(),"Cutscene");
    w.fault=s.methods.removeUiMask;
    CHECK(hud.update(s,false,1502)==HudStatus::Pending && hud.owned());
    w.fault=nullptr;
    CHECK(hud.update(s,false,1600)==HudStatus::Pending && list.size()==2);
    CHECK(hud.update(s,false,2002)==HudStatus::Restored && !hud.owned());
    CHECK((list==std::vector<std::string>{"Cutscene"}));
    CHECK(!w.badCall);
    w.classes[9].methods[0].arg2=Float;
    CHECK(s.discover(&w) && !s.methods.addUiMask);
    CHECK(hud.update(s,true,2003)==HudStatus::Unavailable && !hud.owned());
    return true;
}

bool hud_input() {
    namespace fs=std::filesystem;
    const auto dir=fs::absolute("hud-input-case"),mods=dir/"Mods";
    fs::create_directories(mods);
    const auto path=dir/"efmr-options.ini";
    std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu\nentry=controls.ini\n";
    std::ofstream(mods/"controls.efvk")<<R"ini([Constants]
global $a=0
[NativeMenuMain]
active=1
design=1000,500
toggle=f7
button=1,50,50,100,80,none,NativeActionSet
[NativeActionSet]
cycle=$a,2
[KeyTest]
key=no_modifiers vk_f6
$a=1
)ini";
    ef::Scripts scripts;
    scripts.load(mods);
    CHECK(scripts.stats().nativeEntries && !scripts.stats().invalid);
    std::ostringstream log;
    HudShortcut hud;
    for (auto key:{"f6","f7","f10","f8\nhud_key=f8","off"}) {
        std::ofstream(path)<<"[native]\nhud_key="<<key<<"\n";
        scripts.load(mods);
        hud.configure(scripts,log);
        CHECK(!hud.enabled());
    }
    CHECK(log.str().find("conflict key=f6")!=std::string::npos);
    CHECK(log.str().find("conflict key=f7")!=std::string::npos);
    std::ofstream(path)<<"[native]\nhud_key=f7\nmenu=off\n";
    scripts.load(mods);
    hud.configure(scripts,log);
    CHECK(hud.enabled());
    std::ofstream(path)<<"[native]\nhud_key=f8\n";
    scripts.load(mods);
    hud.configure(scripts,log);
    CHECK(hud.enabled() && log.str().find("toggle key=f8")!=std::string::npos);
    World w;
    auto &s=w.scene;
    CHECK(s.discover(&w));
    auto &list=w.manager.configs;
    ef::Frame frame;
    bool down=false,cancel=false,modifier=false;
    frame.pressed=[&](std::string_view key) {
        return key=="f8"?down:key=="escape"?cancel:key=="f8 no_modifiers"?down && !modifier:false;
    };
    auto step=[&](unsigned t,bool press) {
        down=press;
        hud.sample(frame);
        hud.canvas(s,t);
        return hud.hiding() && list.size()==1;
    };
    // Each press toggles once. Holding the key does not repeat.
    CHECK(!step(1,false) && step(2,true) && step(3,true) && step(4,false));
    CHECK(!step(5,true) && list.empty() && !step(6,false) && step(7,true));
    // Focus loss keeps the selection and requires a fresh press afterwards.
    frame.focused=false;
    CHECK(step(8,false) && step(9,true));
    frame.focused=true;
    CHECK(step(10,true) && step(11,false) && !step(12,true));
    CHECK(!step(13,false) && step(14,true));
    // Escape restores the interface and never toggles it.
    cancel=true;
    CHECK(!step(15,false) && list.empty() && !step(16,true));
    cancel=false;
    CHECK(!step(17,false) && step(18,true));
    modifier=true;
    CHECK(step(19,false) && step(20,true));
    modifier=false;
    hud.configure(scripts,log);
    CHECK(!step(21,true) && list.empty() && !w.badCall);
    return true;
}
