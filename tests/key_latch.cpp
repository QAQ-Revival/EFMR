#include "script/key_latch.h"
#include "vulkan/frame/gamepads.h"
#include <algorithm>
#include <iostream>
#include <windows.h>
#define CHECK(x) do { if (!(x)) { std::cerr << "Check failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)

namespace {
// Consumes one frame and returns the reported state.
bool frame(ef::KeyLatch &key,bool *fresh=nullptr) {
    bool edge=false;
    const bool down=key.consume(edge);
    if (fresh) *fresh=edge;
    return down;
}
}

int main() {
    using namespace ef;
    {
        // The render thread reads snapshots. Only a completed poll can
        // change a button, and a late driver result cannot undo a reset.
        vk::PadCache pads;
        pads.configure({true,true});
        const int xb=input_code("xb_a"),ps=input_code("ps_cross"),ns=input_code("ns_dpad_left");
        const vk::PadButtons held{1u<<12,1u<<1,1u<<input::DpadLeft};
        CHECK(pads.publish(pads.generation,held,10));
        CHECK(pads.current(14).down(xb) && pads.current(14).down(ps) && pads.current(14).down(ns));
        CHECK(!pads.current(14).down(input_code("ps_circle")) && !pads.current(14).down(input_code("ns_a")));
        const auto inFlight=pads.generation;
        pads.reset();
        CHECK(!pads.publish(inFlight,held,15) && !pads.current(16).down(ps));
        CHECK(pads.publish(pads.generation,held,20));
        CHECK(pads.current(24).down(ps) && !pads.current(300).down(ps));
        const auto both=pads.generation;
        CHECK(pads.publish(both,held,310));
        pads.configure({true,false});
        CHECK(!pads.publish(both,held,312) && !pads.current(313).down(ps) && pads.current(313).down(xb));
        pads.configure({true,true});
        CHECK(!pads.current(314).down(ps));

        // A controller tap and release (or disconnect) between two frames
        // reaches the latch with the modifiers from the original press.
        KeyLatches latches;
        KeyFrame keys;
        keys.focused=true;
        keys.chord("ctrl ps_cross");
        latches.watch(keys,315);
        auto poll=[&](uint64_t now,vk::PadButtons buttons,uint8_t mods) {
            pads.publish(pads.generation,buttons,now);
            latches.next();
            latches.sample(ps,pads.current(now).down(ps),mods);
        };
        poll(316,held,ModControl);
        poll(320,{},0);
        latches.consume(keys);
        CHECK(keys.fresh[ps] && keys.chord("ctrl ps_cross"));
        latches.consume(keys);
        CHECK(!keys.chord("ps_cross"));
    }
    {
        FrameworkKeys hot;
        hot.reload={VK_F10};
        hot.capture={VK_F8,true};
        hot.skip={VK_F9,true};
        KeyLatches latches;
        KeyFrame keys;
        keys.focused=true;
        auto sample=[&](int key,bool down,uint8_t mods=0) {
            hot.watch(keys);
            latches.watch(keys,1);
            latches.next();
            latches.sample(VK_CONTROL,mods&ModControl,mods);
            latches.sample(key,down,mods);
            latches.consume(keys);
        };
        // Held on startup, then released. F10 still ignores modifiers.
        sample(VK_F10,true);
        CHECK(!hot.reload.down(keys));
        sample(VK_F10,false);
        CHECK(!hot.reload.down(keys));
        sample(VK_F10,true,ModControl);
        CHECK(hot.reload.down(keys));
        // A different key is already down at the instant the reload settles.
        hot.reload={'K'};
        hot.capture={'K',true};
        sample('K',true);
        CHECK(!hot.reload.down(keys) && !hot.capture.down(keys));
        sample('K',false);
        CHECK(!hot.reload.down(keys) && !hot.capture.down(keys));
        sample('K',true,ModControl);
        CHECK(!hot.reload.down(keys) && hot.capture.down(keys));
        sample('K',true);
        CHECK(!hot.reload.down(keys) && !hot.capture.down(keys));
        sample('K',false);
        CHECK(!hot.reload.down(keys));
        sample('K',true);
        CHECK(hot.reload.down(keys));
        // The polling thread can observe focus loss between two frames.
        latches.release();
        sample('K',true);
        CHECK(keys.interrupted && !hot.reload.down(keys));
        sample('K',true);
        CHECK(!keys.interrupted && !hot.reload.down(keys));
        sample('K',false);
        CHECK(!hot.reload.down(keys));
        sample('K',true);
        CHECK(hot.reload.down(keys));
        // Skip is a hold. An unfocused frame cancels it until release.
        sample(VK_F9,false);
        CHECK(!hot.skip.down(keys));
        sample(VK_F9,true,ModControl);
        CHECK(hot.skip.down(keys));
        sample(VK_F9,true,ModControl);
        CHECK(hot.skip.down(keys));
        keys.focused=false;
        CHECK(!hot.skip.down(keys));
        keys.focused=true;
        CHECK(!hot.skip.down(keys));
        sample(VK_F9,false);
        CHECK(!hot.skip.down(keys));
        sample(VK_F9,true,ModControl);
        CHECK(hot.skip.down(keys));
    }
    {
        // A tap between two frames is reported for exactly one frame.
        KeyLatch key;
        bool fresh=false;
        key.sample(true,0,1);key.sample(false,0,2);
        CHECK(frame(key,&fresh) && fresh);
        CHECK(!frame(key) && !frame(key));
        // A held key reports every frame but presses once.
        key.sample(true,0,3);
        CHECK(frame(key,&fresh) && fresh);
        CHECK(frame(key,&fresh) && !fresh);
        key.sample(true,0,4);
        CHECK(frame(key,&fresh) && !fresh);
        key.sample(false,0,5);
        CHECK(!frame(key));
        // Taps in consecutive frame intervals each press once.
        key.sample(true,0,6);key.sample(false,0,7);
        CHECK(frame(key,&fresh) && fresh);
        key.sample(true,0,8);key.sample(false,0,9);
        CHECK(!frame(key) && frame(key,&fresh) && fresh && !frame(key));
        // Several taps within one interval count once.
        for (uint32_t i=0;i<3;++i) {key.sample(true,0,10+2*i);key.sample(false,0,11+2*i);}
        CHECK(frame(key) && !frame(key) && !frame(key));
        // Release and press again while held: one released frame, then a press.
        key.sample(true,0,20);
        CHECK(frame(key));
        key.sample(false,0,21);key.sample(true,0,22);
        CHECK(!frame(key) && frame(key,&fresh) && fresh && frame(key,&fresh) && !fresh);
        // A press and release of a held key between frames is still one press.
        key.sample(false,0,23);key.sample(true,0,24);key.sample(false,0,25);
        CHECK(!frame(key) && frame(key,&fresh) && fresh && !frame(key));
    }
    {
        KeyLatches latches;
        KeyFrame keys;
        keys.focused=true;
        auto poll=[&](std::initializer_list<std::pair<int,bool>> samples,uint8_t mods) {
            latches.next();
            for (auto [code,down]:samples) latches.sample(code,down,mods);
        };
        // Chords read nothing until the sampler watches their keys.
        CHECK(!keys.chord("ctrl k") && !keys.chord("k no_modifiers") && !keys.chord("wheel_up ps_cross"));
        CHECK(latches.watch(keys,0) && latches.watched().size()==6 && keys.requested.empty());
        CHECK(!latches.watch(keys,1));
        latches.consume(keys);
        CHECK(!keys.chord("k"));
        // Ctrl released just before the frame still counts for K.
        poll({{VK_CONTROL,true}},ModControl);
        poll({{'K',true}},ModControl);
        poll({{'K',false},{VK_CONTROL,false}},0);
        latches.watch(keys,2);
        latches.consume(keys);
        CHECK(keys.chord("ctrl k") && keys.chord("k") && !keys.chord("k no_modifiers") && !keys.chord("k no_ctrl"));
        latches.watch(keys,3);
        latches.consume(keys);
        CHECK(!keys.chord("ctrl k") && !keys.chord("k"));
        // Ctrl pressed after K does not make a Ctrl chord on K's first frame.
        poll({{'K',true}},0);
        poll({{VK_CONTROL,true}},ModControl);
        latches.watch(keys,4);
        latches.consume(keys);
        CHECK(!keys.chord("ctrl k") && keys.chord("k no_modifiers") && keys.chord("k no_ctrl"));
        // Once K is held, modifiers count as they are now.
        latches.watch(keys,5);
        latches.consume(keys);
        CHECK(keys.chord("ctrl k") && !keys.chord("k no_modifiers") && keys.chord("ctrl"));
        poll({{'K',false},{VK_CONTROL,false}},0);
        latches.watch(keys,6);
        latches.consume(keys);
        CHECK(!keys.chord("k") && !keys.chord("ctrl"));
        // The latest press among the chord's keys decides the modifiers.
        CHECK(!keys.chord("j k no_modifiers"));
        latches.watch(keys,7);
        poll({{VK_SHIFT,true},{'J',true}},ModShift);
        poll({{VK_SHIFT,false},{'K',true}},0);
        latches.watch(keys,7);
        latches.consume(keys);
        CHECK(keys.chord("j k no_modifiers") && !keys.chord("shift j k") && keys.chord("shift j"));
        // Unknown names never hold. Unfocused frames read nothing.
        CHECK(!keys.chord("k bogus") && !keys.chord("ps_bogus"));
        keys.focused=false;
        const auto asked=keys.requested.size();
        CHECK(!keys.chord("x") && keys.requested.size()==asked);
        keys.focused=true;
        // Focus loss forgets held keys; a key still held presses anew.
        latches.release();
        poll({{'K',true}},0);
        latches.watch(keys,8);
        latches.consume(keys);
        CHECK(keys.fresh['K'] && keys.chord("k"));
        // Keys nobody reads for a while stop being sampled.
        CHECK(latches.watch(keys,9+KeyLatches::Linger) && latches.watched().size()==1 && latches.watched()[0]=='K');
    }
    {
        using namespace input;
        CHECK(input_code("f10")==VK_F10 && input_code("vk_f10")==VK_F10 && input_code("/")==VK_OEM_2);
        CHECK(input_code("return")==VK_RETURN && input_code("numpad_enter")==NumpadEnter);
        CHECK(input_code("wheel_up")==WheelUp && input_code("wheel_right")==WheelRight);
        CHECK(input_code("xb_a")==Xbox+12 && input_code("xb_guide")==Xbox+10 && input_code("xb_dpad_up")==Xbox);
        CHECK(input_code("ps_cross")==PlayStation+1 && input_code("ps_create")==input_code("ps_share"));
        CHECK(input_code("ps_dpad_left")==PlayStation+DpadLeft && input_code("ns_home")==Switch+12);
        CHECK(!input_code("ps_bogus") && !input_code("xb_lt") && !input_code("numpad_"));
        CHECK(pad_buttons(0x3,0xffff)==0x3 && pad_buttons(0xffffffff,0xffff)==(1u<<DpadUp)-1);
        CHECK(pad_buttons(0,0)==1u<<DpadUp && pad_buttons(0,9000)==1u<<DpadRight);
        CHECK(pad_buttons(0,4500)==(1u<<DpadUp|1u<<DpadRight) && pad_buttons(0,22500)==(1u<<DpadDown|1u<<DpadLeft));
        CHECK(input_code("xb_left_trigger")==Xbox+XboxLeftTrigger && pad_family(input_code("ns_zl"))==Switch);
        // Positions follow physical places, with PlayStation as the reference.
        const char *rows[][3]={
            {"ps_cross","xb_a","ns_b"},{"ps_circle","xb_b","ns_a"},{"ps_square","xb_x","ns_y"},
            {"ps_triangle","xb_y","ns_x"},{"ps_l1","xb_left_shoulder","ns_l"},{"ps_r1","xb_right_shoulder","ns_r"},
            {"ps_l2","xb_left_trigger","ns_zl"},{"ps_r2","xb_right_trigger","ns_zr"},
            {"ps_l3","xb_left_thumb","ns_left_stick"},{"ps_r3","xb_right_thumb","ns_right_stick"},
            {"ps_share","xb_back","ns_minus"},{"ps_options","xb_start","ns_plus"},{"ps_ps","xb_guide","ns_home"},
            {"ps_dpad_up","xb_dpad_up","ns_dpad_up"},{"ps_dpad_down","xb_dpad_down","ns_dpad_down"},
            {"ps_dpad_left","xb_dpad_left","ns_dpad_left"},{"ps_dpad_right","xb_dpad_right","ns_dpad_right"}};
        for (const auto &row:rows) {
            const int ps=input_code(row[0]),xb=input_code(row[1]),ns=input_code(row[2]);
            CHECK(ps && xb && ns && pad_position(xb)==ps-PlayStation && pad_position(ns)==ps-PlayStation);
            CHECK(pad_code(Xbox,pad_position(ps))==xb && pad_code(Switch,pad_position(ps))==ns);
            CHECK(pad_code(PlayStation,pad_position(ns))==ps && pad_code(Switch,pad_position(xb))==ns);
        }
        for (const char *alone:{"ps_touchpad","ps_mute"})
            CHECK(!pad_code(Xbox,pad_position(input_code(alone))) && !pad_code(Switch,pad_position(input_code(alone))));
        CHECK(pad_position(input_code("ns_capture"))<0 && !pad_code(PlayStation,-1));
        CHECK(pad_name(input_code("ns_b"))=="ns_b" && pad_name(VK_F1).empty());
    }
    {
        using Chords=std::vector<std::string>;
        auto follow=[](Chords chords) {follow_pad_layout(chords);return chords;};
        // Only Xbox named: PlayStation and Switch follow by position.
        CHECK((follow({"xb_a"})==Chords{"xb_a","ps_cross","ns_b"}));
        // A family named anywhere keeps only its own names. Switch follows PlayStation.
        CHECK((follow({"ps_cross","xb_b"})==Chords{"ps_cross","xb_b","ns_b"}));
        // Every family named: nothing is added.
        CHECK((follow({"ps_cross","xb_b","ns_a"})==Chords{"ps_cross","xb_b","ns_a"}));
        // Only Switch named: both others follow it.
        CHECK((follow({"ns_plus"})==Chords{"ns_plus","ps_options","xb_start"}));
        // Keyboard keys and modifiers stay; chords without a counterpart are not copied.
        CHECK((follow({"f7","ctrl ps_l2","ps_touchpad","no_ps_r1 ps_cross"})==Chords{
            "f7","ctrl ps_l2","ps_touchpad","no_ps_r1 ps_cross",
            "ctrl xb_left_trigger","no_xb_right_shoulder xb_a","ctrl ns_zl","no_ns_r ns_b"}));
        CHECK((follow({"f7","escape"})==Chords{"f7","escape"}));
        // A chord mixing families is taken literally and copied only for unnamed ones.
        CHECK((follow({"ps_l1 xb_a"})==Chords{"ps_l1 xb_a","ns_l xb_a"}));
    }
    {
        // A PlayStation controller also exposed through XInput reports one
        // button under two names. The binding presses once, even when the
        // two sources reach the latch in different frames.
        std::vector<std::string> binding{"xb_a"};
        follow_pad_layout(binding);
        KeyLatches latches;
        KeyFrame keys;
        keys.focused=true;
        auto held=[&] {
            return std::any_of(binding.begin(),binding.end(),[&](const std::string &c){return keys.chord(c);});
        };
        held();
        latches.watch(keys,0);
        latches.consume(keys);
        const int xb=input_code("xb_a"),ps=input_code("ps_cross");
        int edges=0;
        bool was=false;
        auto step=[&](std::initializer_list<std::pair<int,bool>> samples) {
            latches.next();
            for (auto [code,down]:samples) latches.sample(code,down,0);
            latches.watch(keys,1);
            latches.consume(keys);
            const bool now=held();
            if (now && !was) ++edges;
            was=now;
        };
        step({{xb,true},{ps,true}});
        step({});
        step({{xb,false},{ps,false}});
        step({});
        CHECK(edges==1);
        step({{xb,true},{xb,false}});
        step({{ps,true},{ps,false}});
        step({});
        step({});
        CHECK(edges==2);
    }
    return 0;
}
