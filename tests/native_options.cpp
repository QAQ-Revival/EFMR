#include "script/scripts.h"
#include "script/mods_shortcut.h"
#include "script/key_latch.h"
#include "game/squad_shortcut.h"
#include <fstream>
#include <iostream>
#include <sstream>

using namespace ef;
namespace fs=std::filesystem;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed line "<<__LINE__<<": "<<#x<<" "<<vm.diagnostics(4)<<"\n";return 1;}}while(0)

int main() {
    const auto root=fs::absolute("native-options-case"),dir=root/"Mods";
    fs::create_directories(dir);
    std::ofstream(dir/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,glow,cutout,rain,translucent-draws,menu\nentry=a.ini\n";
    std::ofstream(dir/"a.efvk")<<R"ini([Constants]
global $flag=0
[NativeMenuOne]
active=1
design=1000,500
toggle=f8
button=1,50,50,90,80,none,NativeActionTest
[NativeActionTest]
cycle=$flag,2
[ResourceSample]
filename=material.dds
[TextureOverrideCombined]
hash=abc12345
handling=skip
material.diffuse=ResourceSample
material.rain=ResourceSample
material=textures
material.glow=ResourceSample
material.cutout=ResourceSample
material=effects
drawindexed.translucent=3,0,0,1,ResourceSample,3,0
drawindexed.translucent=3,3,0,0
[TextureOverrideGlow]
hash=abc12346
match_index_count=6
material.glow=ResourceSample
material=effects
[TextureOverrideWater]
hash=abc12347
match_index_count=6
material.rain=ResourceSample
material=textures
)ini";
    Scripts vm;
    Input in{0xabc12345,6};
    in.outputs=3;in.translucentLit=in.depth=true;in.pixelViews=8;in.rainSlot=6;in.materials[0]=3;
    const auto file=root/"efmr-options.ini";
    auto load=[&](const std::string &values) {
        std::ofstream(file,std::ios::binary)<<values;
        vm.load(dir);
    };
    Frame frame{0,0,0,1000,500};
    auto open=[&] {
        frame.pressed={};vm.present(frame);
        frame.pressed=[](std::string_view s){return s=="f8";};
        vm.present(frame);
        return !vm.overlay().empty();
    };
    for (unsigned mask=0;mask<16;++mask) {
        const bool glow=mask&1,rain=mask&2,transparent=mask&4,menu=mask&8;
        auto setting=[](bool on){return on?"on\n":"off\n";};
        load(std::string("\xef\xbb\xbf[native]\r\n; custom\nhud_key=f7\nmenu = ")+setting(menu)+
             "glow="+setting(glow)+"rain="+setting(rain)+"translucency="+setting(transparent));
        CHECK(vm.options().valid && vm.options().hudKey=="f7");
        CHECK(vm.stats().nativeEntries==1 && !vm.stats().fallbackPacks && open()==menu);
        for (bool single:{false,true}) {
            in.singleRainSample=single;
            auto out=vm.execute(in);
            CHECK(out.skip && out.draws.size()==1 && !out.failed);
            const auto &p=out.draws[0];
            CHECK(p.cutout.data && p.slots.get(DrawSlots::PixelViews,3).data);
            CHECK(bool(p.opacity)==transparent && bool(p.glow)==glow);
            CHECK(bool(p.rainSample.data)==(rain && single));
            CHECK(bool(p.slots.get(DrawSlots::PixelViews,6).data)==(rain && !single));
            auto implicit=in;
            implicit.hash=0xabc12346;CHECK(vm.execute(implicit).draws.size()==unsigned(glow));
            implicit.hash=0xabc12347;CHECK(vm.execute(implicit).draws.size()==unsigned(rain));
        }
    }
    load("[native]\nglow=off\n");
    CHECK(!vm.options().glow && vm.options().rain && vm.options().hudKey.empty() && vm.options().noFade);
    load("[native]\nno_fade=off\n");
    CHECK(vm.options().valid && !vm.options().noFade && vm.options().glow);
    CHECK(vm.options().radialBlur);
    load("[native]\nradial_blur=off\n");
    CHECK(vm.options().valid && !vm.options().radialBlur && vm.options().noFade && vm.options().lod0);
    load("[native]\nlod0=off\n");
    CHECK(vm.options().valid && !vm.options().lod0 && vm.options().radialBlur && vm.options().blockLogUpload);
    load("[native]\nblock_log_upload=off\n");
    CHECK(vm.options().valid && !vm.options().blockLogUpload && vm.options().lod0);
    load("[native]\nblock_log_upload=on\n");
    CHECK(vm.options().valid && vm.options().blockLogUpload);
    CHECK(!vm.options().textureMaxSize);
    load("[native]\ntexture_max_size=2048\n");
    CHECK(vm.options().valid && vm.options().textureMaxSize==2048 && vm.options().glow);
    load("[native]\ntexture_max_size=off\n");
    CHECK(vm.options().valid && !vm.options().textureMaxSize);
    CHECK(vm.options().modsKey=="f11" && read_options(root/"missing",vm.options()).modsKey=="f11");
    {
        FrameworkKeys keys;
        std::ostringstream log;
        keys.configure(vm,true,log);
        CHECK(keys.reload.code==input_code("f10") && keys.capture.code==input_code("f8") && keys.capture.ctrl &&
              keys.skip.code==input_code("f9") && keys.skip.ctrl);
        load("[native]\nreload_key=f24\ncapture_key=ctrl numpad_enter\nskip_key=prior\n"
             "hud_key=a\nmods_key=0\noutline=on\noutline_key=numpad9\n");
        CHECK(vm.options().valid);
        keys.configure(vm,true,log);
        CHECK(keys.reload.code==input_code("f24") && keys.capture.code==input::NumpadEnter && keys.capture.ctrl);
        CHECK(keys.skip.code==input_code("prior") && !keys.skip.ctrl);
        CHECK(keys.toggles[0]=='A' && keys.toggles[1]=='0' && keys.toggles[2]==input_code("numpad9"));
        for (const auto *bad:{"reload_key=off","reload_key=ctrl f8","reload_key=f25","reload_key=f01",
                             "capture_key=f10","skip_key=ctrl f10","capture_key=ctrl  f9","capture_key=ctrl shift f8",
                             "hud_key=escape","hud_key=ctrl","mods_key=vk_z","mods_key=shift","mods_key=tab",
                             "outline_key=return","capture_key=ps_cross","skip_key=numpad10","skip_key=F3",
                             "reload_key=home\nreload_key=end","skip_key=ctrl off","reload_key=lbutton"}) {
            load(std::string("[native]\n")+bad+"\n");
            CHECK(!vm.options().valid && vm.options().reloadKey=="f24" && vm.options().captureKey=="ctrl numpad_enter" &&
                  vm.options().skipKey=="prior" && vm.options().modsKey=="0");
        }
        load("[native]\nreload_key=home\ncapture_key=off\nskip_key=off\nhud_key=add\nmods_key=home\noutline_key=right\n");
        keys.configure(vm,true,log);
        ModsShortcut mods;
        mods.configure(vm,log);
        CHECK(vm.options().valid && !keys.capture.code && !keys.skip.code && !mods.enabled());
        load("[native]\nreload_key=x\ncapture_key=f8\nskip_key=ctrl f8\n");
        keys.configure(vm,true,log);
        CHECK(!keys.capture.code && keys.skip.code==input_code("f8") && keys.skip.ctrl);
        CHECK(log.str().find("Capture shortcut conflict key=f8")!=std::string::npos);
        keys.configure(vm,false,log);
        CHECK(!keys.capture.code && !keys.skip.code);
    }
    load("[native]\nmods_key=off\n");
    CHECK(vm.options().valid && vm.options().modsKey.empty() && vm.options().glow);
    {
        std::ostringstream log;
        ModsShortcut mods;
        bool down=false,shift=false;
        Frame input;
        input.pressed=[&](std::string_view key) {return key=="f9 no_modifiers"?down && !shift:key=="f9" && down;};
        auto press=[&](bool key) {down=key;mods.sample(input,log);return mods.hidden();};
        mods.configure(vm,log);
        CHECK(!mods.enabled() && !press(true));
        load("[native]\nmods_key=f9\n");
        mods.configure(vm,log);
        CHECK(mods.enabled() && log.str().find("Mods shortcut toggle key=f9")!=std::string::npos);
        // A key held through configuration needs a fresh press.
        CHECK(!press(true) && !press(false) && press(true) && press(true) && press(false));
        CHECK(!press(true) && !press(false));
        shift=true;
        CHECK(!press(true) && !press(false));
        shift=false;
        input.focused=false;
        CHECK(!press(false));
        input.focused=true;
        CHECK(!press(true) && !press(false) && press(true));
        mods.configure(vm,log);
        CHECK(!mods.hidden() && log.str().find("Mods shown after reload")!=std::string::npos);
        CHECK(log.str().find("Mods hidden")!=std::string::npos && log.str().find("Mods shown\n")!=std::string::npos);
        // Script bindings and the HUD shortcut take precedence.
        for (const auto &taken:{"[native]\nmods_key=f8\n","[native]\nmods_key=f9\nhud_key=f9\n"}) {
            load(taken);
            mods.configure(vm,log);
            CHECK(!mods.enabled() && log.str().find("Mods shortcut conflict key=")!=std::string::npos);
        }
        load("[native]\nmods_key=f8\nmenu=off\n");
        mods.configure(vm,log);
        CHECK(mods.enabled());
    }
    // The squad outline: off by default, white at the effect's own width.
    CHECK(!vm.options().outline && vm.options().outlineKey.empty() && vm.options().outlineColor==0xffffff &&
          vm.options().outlineWidth==0.06f);
    load("[native]\noutline=on\noutline_key=f9\noutline_color=40c8FF\noutline_width=0.1\n");
    CHECK(vm.options().valid && vm.options().outline && vm.options().outlineKey=="f9" &&
          vm.options().outlineColor==0x40c8ff && vm.options().outlineWidth==0.1f && vm.options().glow);
    load("[native]\noutline=off\noutline_key=off\noutline_width=1\n");
    CHECK(vm.options().valid && !vm.options().outline && vm.options().outlineKey.empty() && vm.options().outlineWidth==1);
    // Per-slot overrides inherit each property independently, including
    // when the global settings appear later in the file.
    load("[native]\noutline=on\noutline_color_1=000000\noutline_width_1=inherit\n"
         "outline_color_2=inherit\noutline_width_2=1\noutline_color_3=aaCC66\noutline_width_3=0.01\n"
         "outline_color=102030\noutline_width=0.12\n");
    const auto &styles=vm.options();
    CHECK(styles.valid && styles.outline && styles.outline_color(0)==0 && styles.outline_width(0)==0.12f);
    CHECK(styles.outline_color(1)==0x102030 && styles.outline_width(1)==1);
    CHECK(styles.outline_color(2)==0xaacc66 && styles.outline_width(2)==0.01f);
    CHECK(styles.outline_color(3)==0x102030 && styles.outline_width(3)==0.12f);
    for (const auto *bad:{"outline_color_0=FFFFFF","outline_width_5=1","outline_color_01=000000",
                         "outline_color_4=zzzzzz","outline_width_1=0","outline_width_2=1.1","outline_width=inherit",
                         "outline_width_3=inherit\noutline_width_3=1"}) {
        load(std::string("[native]\n")+bad+"\n");
        CHECK(!vm.options().valid && vm.options().outline_color(2)==0xaacc66 && vm.options().outline_width(1)==1);
    }
    load("[native]\noutline=off\noutline_color_4=ABCDEF\noutline_width_4=0.7\n");
    CHECK(vm.options().valid && !vm.options().outline && vm.options().outline_color(3)==0xabcdef &&
          vm.options().outline_width(3)==0.7f && vm.options().outline_color(2)==0xffffff && vm.options().outline_width(1)==0.06f);
    // Squad wetness: off by default, each strength on its own, apart from the rain maps.
    CHECK(vm.options().squadWet<0 && vm.options().squadRain<0 && vm.options().squadWetGlobal<0 && vm.options().squadSnow<0);
    load("[native]\nsquad_rain=1\nsquad_wet=off\nsquad_wet_global=0\nsquad_snow=0.5\n");
    CHECK(vm.options().valid && vm.options().squadRain==1 && vm.options().squadWet<0 &&
          vm.options().squadWetGlobal==0 && vm.options().squadSnow==0.5f);
    load("[native]\nsquad_wet_global=0.75\n");
    CHECK(vm.options().valid && vm.options().squadWetGlobal==0.75f && vm.options().squadWet<0);
    for (auto value:{"1.1","-1","nan","on","0.3\nsquad_wet_global=off"}) {
        load(std::string("[native]\nsquad_wet_global=")+value+"\n");
        CHECK(!vm.options().valid && vm.options().squadWetGlobal==0.75f);
    }
    load("[native]\nsquad_wet_global=off\n");
    CHECK(vm.options().valid && vm.options().squadWetGlobal<0);
    load("[native]\nsquad_wet=1\nsquad_snow=0\nrain=off\n");
    CHECK(vm.options().valid && vm.options().squadWet==1 && vm.options().squadRain<0 && vm.options().squadSnow==0 &&
          !vm.options().rain);
    load("[native]\nsquad_rain=0.35\nsquad_wet=off\n");
    CHECK(vm.options().valid && vm.options().squadRain==0.35f && vm.options().squadWet<0 && vm.options().rain);
    {
        std::ostringstream log;
        squad::Shortcut outline;
        bool down=false;
        Frame input;
        input.pressed=[&](std::string_view key) {return (key=="f9" || key=="f9 no_modifiers") && down;};
        auto press=[&](bool key) {down=key;return outline.sample(input);};
        // The key switches the outline on as well as off. A key held across
        // a reload needs a fresh press.
        load("[native]\noutline_key=f9\n");
        outline.configure(vm,log);
        CHECK(outline.enabled() && !outline.shown() && log.str().find("Outline shortcut toggle key=f9")!=std::string::npos);
        CHECK(!press(true) && !press(false) && press(true) && outline.shown() && !press(true));
        CHECK(!press(false) && press(true) && !outline.shown());
        // The saved switch survives a reload, and nothing else in the file changes.
        const auto file=root/"efmr-options.ini";
        auto text=[&] {
            std::ifstream in(file,std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in),{});
        };
        auto write=[&](std::string_view bytes) {std::ofstream(file,std::ios::binary)<<bytes;};
        write("; mine\r\n[native]\r\nglow=off\r\n  outline =\ton  \r\n;outline=on\r\noutline_key=f9");
        CHECK(save_option(root,"outline","off"));
        CHECK(text()=="; mine\r\n[native]\r\nglow=off\r\n  outline =\toff  \r\n;outline=on\r\noutline_key=f9");
        const auto saved=read_options(root,{});
        CHECK(saved.valid && !saved.outline && saved.outlineKey=="f9" && !saved.glow);
        write("[native]\noutline_key=f9");
        CHECK(save_option(root,"outline","on") && text()=="[native]\noutline_key=f9\noutline=on\n" && read_options(root,{}).outline);
        // A file the runtime does not accept is left alone.
        write("[native]\noutline=on\nunknown=1\n");
        CHECK(!save_option(root,"outline","off") && text()=="[native]\noutline=on\nunknown=1\n");
        // Script bindings, the HUD and the mods shortcut take precedence.
        for (const auto &taken:{"[native]\noutline=on\noutline_key=f8\n","[native]\noutline=on\noutline_key=f9\nhud_key=f9\n",
                                "[native]\noutline=on\noutline_key=f9\nmods_key=f9\n"}) {
            load(taken);
            outline.configure(vm,log);
            CHECK(!outline.enabled() && log.str().find("Outline shortcut conflict key=")!=std::string::npos);
        }
    }
    load("[native]\nglow=off\n");
    for (const auto &bad:{"[native]\nglow=on\nglow=off","[native]\nmenu=no","[native]\nhud_key=f10","[native]\nmods_key=f10",
                         "[native]\ntexture_max_size=512","[native]\ninvalid=on","[native]\nmenu=off\n;\xff",
                         "[native]\noutline=yes","[native]\noutline_key=f10","[native]\noutline_color=fff",
                         "[native]\noutline_color=GG0000","[native]\noutline_color=0x1234","[native]\noutline_width=0",
                         "[native]\noutline_width=1.5","[native]\noutline_width=wide","[native]\noutline=on\noutline=off",
                         "[native]\nsquad_wet=on","[native]\nsquad_rain=1.5","[native]\nsquad_snow=-0.5",
                         "[native]\nsquad_wet=wet","[native]\nsquad_snow=0.5\nsquad_snow=0.5"}) {
        load(bad);
        CHECK(!vm.options().valid && !vm.options().glow && vm.options().menu);
    }
    CHECK(read_options(root/"missing",vm.options()).glow);
}
