#include "game/camera_settings.h"
#include "game/close_view.h"
#include "script/virtual_key.h"
#include <cmath>
#include <string>
#include <windows.h>

namespace {
using namespace ef::camera;
bool approx(float a,float b,float e=1e-4f) {return std::abs(a-b)<e;}
bool approx(Vec3 a,Vec3 b,float e=1e-4f) {return approx(a.x,b.x,e) && approx(a.y,b.y,e) && approx(a.z,b.z,e);}
float degrees(float fov,float z) {return 2*std::atan(std::tan(fov*pi/360)/z)*180/pi;}

int math() {
    // Unity axes: yaw right turns forward to +X, pitch down to -Y, roll left lifts +X.
    if (!approx(rotate(euler(0,90,0),{0,0,1}),{1,0,0}) || !approx(rotate(euler(90,0,0),{0,0,1}),{0,-1,0}) ||
        !approx(rotate(euler(0,0,90),{1,0,0}),{0,1,0})) return 1;
    const auto q=euler(30,40,50);
    if (!approx(rotate(q,{1,0,0}),rotate(euler(0,40,0),rotate(euler(30,0,0),rotate(euler(0,0,50),{1,0,0}))))) return 2;
    // angles inverts euler.
    for (const Angles a:{Angles{30,40,50},Angles{-60,-170,0},Angles{0,179,-90},Angles{85,0,10}}) {
        const auto b=angles(euler(a.pitch,a.yaw,a.roll));
        if (!approx(a.pitch,b.pitch,1e-3f) || !approx(a.yaw,b.yaw,1e-3f) || !approx(a.roll,b.roll,1e-3f)) return 3;
    }
    if (zoomed(60,1000)!=minFov || zoomed(60,0.001f)!=maxFov || !approx(zoomed(60,2),degrees(60,2))) return 4;
    if (!approx(zoomed(60,clamp_zoom(60,1e6f)),minFov,1e-3f) || !approx(zoomed(60,clamp_zoom(60,1e-6f)),maxFov,1e-3f) ||
        clamp_zoom(60,2)!=2) return 5;
    const Pose base{{1,2,3},euler(0,90,0),60};
    const Quat flipped{-base.rotation.x,-base.rotation.y,-base.rotation.z,-base.rotation.w};
    if (!same(base,{base.position,flipped,base.fov}) || same(base,{{1,2,3.001f},base.rotation,60}) ||
        same(base,{base.position,base.rotation,60.001f}) || same(base,{base.position,euler(0,90.5f,0),60})) return 6;
    return 0;
}

int free_camera() {
    const Speeds s;
    Free f;
    const Pose game{{1,2,3},euler(10,20,0),50};
    f.start(game);
    if (!same(f.pose(),game)) return 10;
    // Forward follows the camera's own view, pitch included.
    Input in;
    in.move={0,1};
    f.step(in,0.1f,s);
    if (!approx(f.position,game.position+rotate(game.rotation,{0,0,0.3f}))) return 11;
    // Diagonals are no faster than straight moves; fast is four times as fast.
    f.start(game);
    in.move={1,1};
    in.fast=true;
    f.step(in,0.1f,s);
    const auto d=f.position-game.position;
    if (!approx(std::sqrt(dot(d,d)),1.2f)) return 12;
    // Lift follows the world vertical; one frame never covers more than 0.1 s.
    f.start(game);
    in={};
    in.lift=1;
    f.step(in,1,s);
    if (!approx(f.position,game.position+Vec3{0,0.3f,0})) return 13;
    // Mouse: 0.1 degrees per count whatever the frame time. Right turns right
    // about the world vertical; up the screen (negative y) looks up.
    f.start(game);
    in={};
    in.mouse={900,-36};
    f.step(in,0.016f,s);
    if (!approx(f.yaw,110) || !approx(f.pitch,10-3.6f) || !approx(rotate(f.pose().rotation,{1,0,0}).y,0)) return 14;
    f.step(in,0.1f,s);
    if (!approx(f.yaw,-160) || !approx(f.pitch,10-7.2f)) return 15;
    // The right stick turns by angular speed, up looks up, and adds to the mouse.
    in={};
    in.stick={-1,0.5f};
    in.mouse={30,0};
    f.step(in,0.1f,s);
    if (!approx(f.yaw,-169) || !approx(f.pitch,10-7.2f-6)) return 16;
    // Pitch stops short of straight up and down.
    in={};
    in.stick={0,-1};
    for (int i=0;i<20;++i) f.step(in,0.1f,s);
    if (f.pitch!=maxPitch) return 17;
    in.stick={0,1};
    for (int i=0;i<40;++i) f.step(in,0.1f,s);
    if (f.pitch!=-maxPitch) return 18;
    // Roll and the wheel; the view stays within its limits.
    f.start(game);
    in={};
    in.roll=1;
    in.wheel=2;
    f.step(in,0.1f,s);
    if (!approx(f.roll,4.5f) || !approx(f.zoom,1.21f) || !approx(f.pose().fov,degrees(50,1.21f))) return 19;
    in={};
    in.wheel=1000;
    f.step(in,0,s);
    if (!approx(f.pose().fov,minFov,1e-3f)) return 20;
    in.wheel=-2000;
    f.step(in,0,s);
    if (!approx(f.pose().fov,maxFov,1e-3f)) return 21;
    // The d-pad zooms by ten notches a second.
    f.zoom=1;
    in={};
    in.zoom=1;
    f.step(in,0.1f,s);
    if (!approx(f.zoom,1.1f)) return 22;
    // Reset: back to the game pose, level, at the game's field of view.
    f.position={9,9,9};
    f.reset({{4,5,6},euler(5,6,7),70});
    if (!approx(f.position,{4,5,6}) || !approx(f.pitch,5) || !approx(f.yaw,6) || f.roll!=0 || f.zoom!=1 ||
        !approx(f.pose().fov,70)) return 23;
    return 0;
}

int mode() {
    Mode m;
    if (m.step(ToggleKey,false)!=TurnedOn || !m.driving()) return 30;
    if (m.step(ToggleKey,false)!=NoEvent || !m.on) return 31;
    // Hold leaves the camera on but hands control back.
    if (m.step(HoldKey,false)!=Held || !m.on || m.driving()) return 32;
    if (m.step(HoldKey,false)!=NoEvent) return 33;
    m.step(0,false);
    if (m.step(HoldKey,false)!=Resumed || !m.driving()) return 34;
    m.step(0,false);
    // Both sticks toggle too. Switching off clears hold.
    m.step(HoldKey,false);
    if (m.step(PadToggle,false)!=TurnedOff || m.on || m.held) return 35;
    // Hold does nothing while off; the game's photo mode blocks switching on.
    if (m.step(HoldKey,false)!=NoEvent || m.on) return 36;
    if (m.step(ToggleKey,true)!=NoEvent || m.on) return 37;
    m.step(0,false);
    if (m.step(ToggleKey,false)!=TurnedOn) return 38;
    // Photo mode switches it off.
    if (m.step(0,true)!=TurnedOff || m.on) return 39;
    m.step(ToggleKey,false);
    if (m.stop()!=TurnedOff || m.stop()!=NoEvent) return 40;
    return 0;
}

int overlay() {
    Overlay ov;
    const Pose game{{0,0,0},euler(0,0,0),60},want{{1,2,3},euler(0,30,0),40};
    if (!ov.update(game,want)) return 50;
    // Unchanged camera: no second write, in any hook order.
    for (int i=0;i<3;++i) if (ov.update(want,want)) return 51;
    // The game rewrites only its position: the hand-back pose takes it.
    Pose partial=want;
    partial.position={5,0,0};
    if (!ov.update(partial,want)) return 52;
    Pose restored;
    if (!ov.restore(want,restored) || !same(restored,{{5,0,0},game.rotation,60}) || ov.valid) return 53;
    if (ov.restore(want,restored)) return 54;
    // The game rewrote everything since: nothing to hand back.
    ov.update(game,want);
    if (ov.restore({{9,9,9},euler(0,45,0),70},restored)) return 55;
    return 0;
}

int lens() {
    // The near plane: the game's 0.3 is lowered, written once, handed back once.
    Override<float> clip;
    if (close_plane(0.1f)!=0.001f || close_plane(0.0005f)!=0.0005f) return 76;
    float value=close_plane(clip.game(0.3f));
    if (value!=freeNear || !clip.want(0.3f,value)) return 70;
    for (int i=0;i<2;++i)
        if (clip.game(freeNear)!=0.3f || clip.want(freeNear,freeNear)) return 71;
    // The game sets its value again on each push; a new game value is taken.
    if (clip.game(0.5f)!=0.5f || !clip.want(0.5f,freeNear)) return 72;
    float target{};
    if (!clip.restore(freeNear,target) || target!=0.5f || clip.valid || clip.restore(freeNear,target)) return 73;
    // The game rewrote it since: nothing to hand back.
    clip.game(0.3f);
    clip.want(0.3f,freeNear);
    if (clip.restore(0.2f,target)) return 74;
    // A game value already below the free one stays and is never written.
    clip.game(0.0005f);
    if (clip.want(0.0005f,close_plane(0.0005f)) || clip.restore(0.0005f,target)) return 75;
    {
        using namespace close_view;
        if (!nearby({0,1.8f,0.3f},{},false) || nearby({2.1f,1.8f,0},{},true) ||
            nearby({1.7f,1.8f,0},{},false) || !nearby({1.7f,1.8f,0},{},true) ||
            nearby({0,7,0},{},false)) return 77;
        const Bounds face{{0,1.65f,0},{0.08f,0.1f,0.09f}};
        float inverse[16]={0,2,0,0, -1,0,0,0, 0,0,0.5f,0, 4,5,6,1};
        Lease lease;
        Bounds next{},saved{};
        if (!lease.update(face,inverse,next) || !approx(next.center,face.center) ||
            !approx(next.extents,face.extents+Vec3{1.25f,2.5f,0.625f})) return 78;
        if (lease.update(next,inverse,saved) || !lease.restore(next,saved) || !(saved==face)) return 79;
        if (!lease.update(face,inverse,next) || lease.restore(face,saved)) return 80;
        if (!lease.update(face,inverse,next)) return 82;
        next.center.x+=0.25f;
        if (lease.update(next,inverse,saved) || !lease.restore(next,saved) ||
            !approx(saved.center,next.center) || !approx(saved.extents,face.extents)) return 83;
        inverse[10]=0;
        if (lease.update(face,inverse,next)) return 81;
    }
    // The physical lens goes off and back on.
    Override<bool> physical;
    physical.game(true);
    bool on{};
    if (!physical.want(true,false) || !physical.restore(false,on) || !on) return 76;
    return 0;
}

int follow() {
    Follow f;
    int a{},b{};
    // Nothing on the first frame, then the target's movement.
    if (!approx(f.step(&a,{1,2,3}),{0,0,0}) || !approx(f.step(&a,{1.5f,2,4}),{0.5f,0,1})) return 80;
    // A new target does not move the camera, nor does a lost one.
    if (!approx(f.step(&b,{9,9,9}),{0,0,0}) || !approx(f.step(nullptr,{}),{0,0,0}) ||
        !approx(f.step(&b,{9,9,9}),{0,0,0})) return 81;
    f.reset();
    if (!approx(f.step(&b,{10,9,9}),{0,0,0}) || !approx(f.step(&b,{11,9,9}),{1,0,0})) return 82;
    return 0;
}

int focus() {
    if (!approx(distance({1,2,3},{4,6,3}),5)) return 100;
    // Automatic: the main character's distance, kept while there is none,
    // and never closer than the minimum.
    Focus f;
    f.start(0);
    if (!approx(f.step(0,0,0.016f,5),5) || !approx(f.step(0,0,0.016f,0),5) || f.step(0,0,0.016f,0.01f)!=minFocus) return 101;
    // A focus key continues from the automatic distance and then holds it.
    f.step(0,0,0,8);
    if (!approx(f.step(1,0,0.1f,8),8*std::pow(dofRate,0.1f)) || !approx(f.step(0,0,0.016f,2),8*std::pow(dofRate,0.1f))) return 102;
    // One frame never covers more than 0.1 s; the distance stays within its range.
    if (!approx(f.step(-1,0,1,2),8)) return 103;
    for (int i=0;i<200;++i) f.step(-1,0,0.1f,0);
    if (f.step(0,0,0,0)!=minFocus) return 104;
    // A fixed distance ignores the character.
    f.start(3);
    if (f.step(0,0,0.016f,20)!=3 || f.scale!=1) return 105;
    // The blur keys scale the configured amounts, within their range.
    f.step(0,1,0.1f,0);
    if (!approx(f.blur(4),4*std::pow(dofRate,0.1f)) || f.blur(0)!=0) return 106;
    for (int i=0;i<400;++i) f.step(0,1,0.1f,0);
    if (f.scale!=maxBlurScale || f.blur(4)!=maxBlur) return 107;
    for (int i=0;i<800;++i) f.step(0,-1,0.1f,0);
    if (f.scale!=minBlurScale || !approx(f.blur(4),0.25f)) return 108;
    // Starting again restores the configured values.
    f.start(0);
    if (f.manual!=0 || f.scale!=1) return 109;
    return 0;
}

int dof_settings() {
    const Settings d;
    if (d.dof || d.dofFocus!=0 || d.dofNear!=0 || d.dofFar!=4 || d.dofBand!=0.25f) return 110;
    // Off, the depth of field keys are free.
    auto s=parse_settings("[camera]\nup=prior\ndown=next\n");
    if (!s.valid || s.keys[FocusCloser] || s.keys[BlurMore] || !s.names[FocusFarther].empty() || s.keys[Up]!=VK_PRIOR) return 111;
    s=parse_settings("[camera]\ndof=on\n");
    if (!s.valid || !s.dof || s.keys[FocusCloser]!=VK_PRIOR || s.keys[FocusFarther]!=VK_NEXT || s.keys[BlurLess]!=VK_SUBTRACT ||
        s.keys[BlurMore]!=VK_ADD || s.names[FocusCloser]!="prior" || s.names[BlurMore]!="add") return 112;
    s=parse_settings("[camera]\ndof=on\ndof_focus=2.5\ndof_near=0\ndof_far=10\ndof_band=1\nfocus_closer=vk_numpad1\nblur_more=off\n"
                     "up=prior\n");
    if (!s.valid || s.dofFocus!=2.5f || s.dofNear!=0 || s.dofFar!=10 || s.dofBand!=1 || s.keys[FocusCloser]!=VK_NUMPAD1 ||
        s.names[FocusCloser]!="numpad1" || s.keys[BlurMore] || !s.names[BlurMore].empty()) return 113;
    s=parse_settings("[camera]\ndof=on\ndof_focus=auto\ndof_near=1.5\n");
    if (!s.valid || s.dofFocus!=0 || s.dofNear!=1.5f) return 114;
    for (const char *bad:{"[camera]\ndof=yes\n","[camera]\ndof=on\ndof=off\n","[camera]\ndof_focus=0\n","[camera]\ndof_focus=0.05\n",
                          "[camera]\ndof_focus=1001\n","[camera]\ndof_focus=near\n","[camera]\ndof_near=-1\n",
                          "[camera]\ndof_far=10.5\n","[camera]\ndof_far=4\ndof_far=5\n","[camera]\ndof_band=0\n",
                          "[camera]\ndof_band=1.5\n","[camera]\nfocus_closer=f10\n",
                          // A default depth of field key taken by another action.
                          "[camera]\ndof=on\nup=prior\n","[camera]\ndof=on\nblur_less=add\n"})
        if (parse_settings(bad).valid) return 115;
    return 0;
}

int path() {
    // Rotations take the shorter way, whatever the sign of the second one.
    const auto a=euler(0,0,0),b=euler(0,90,0);
    const Quat negated{-b.x,-b.y,-b.z,-b.w};
    if (!same_rotation(slerp(a,b,0.5f),euler(0,45,0)) || !same_rotation(slerp(a,negated,0.5f),euler(0,45,0)) ||
        !same_rotation(slerp(a,b,0),a) || !same_rotation(slerp(a,b,1),b) || !same_rotation(slerp(b,b,0.3f),b)) return 120;
    // The spline passes through its inner points and keeps even spacing straight.
    const Vec3 p0{0,0,0},p1{1,1,0},p2{2,0,1},p3{3,3,3};
    if (!approx(catmull_rom(p0,p1,p2,p3,0),p1) || !approx(catmull_rom(p0,p1,p2,p3,1),p2) ||
        !approx(catmull_rom({0,0,0},{1,0,0},{2,0,0},{3,0,0},0.5f),{1.5f,0,0})) return 121;
    // Playback needs two keyframes; recording stops at the limit.
    Path p;
    if (p.play() || p.length(3)!=0) return 122;
    p.add({{0,0,0},euler(0,0,0),60});
    if (p.play() || !same(p.at(5,3,true),p.keys[0])) return 123;
    for (const auto &k:{Pose{{1,0,0},euler(0,90,0),40},Pose{{2,0,0},euler(0,180,0),20},Pose{{3,0,0},euler(0,-90,0),20}})
        p.add(k);
    if (p.length(2)!=6) return 124;
    // Keyframes at their times; between, the spline, the shorter rotation and
    // a linear field of view.
    if (!same(p.at(0,2,false),p.keys[0]) || !same(p.at(2,2,false),p.keys[1]) || !same(p.at(6,2,false),p.keys[3]) ||
        !same(p.at(9,2,false),p.keys[3])) return 125;
    const auto mid=p.at(3,2,false);
    if (!approx(mid.position,{1.5f,0,0}) || !same_rotation(mid.rotation,euler(0,135,0)) || !approx(mid.fov,30)) return 126;
    // Easing slows the ends of the whole pass but keeps its middle.
    const auto eased=p.at(0.6,2,true);
    if (!same(p.at(3,2,true),mid) || !(eased.position.x<p.at(0.6,2,false).position.x) || eased.position.x<=0) return 127;
    // Real time, at most 0.1 s a frame.
    if (!p.play() || p.advance(0.05f,2,false) || !approx(float(p.time),0.05f) || p.advance(1,2,false) ||
        !approx(float(p.time),0.15f)) return 128;
    // Without a loop playback stops on the last keyframe; with one it starts over.
    p.time=5.95;
    if (p.advance(0.1f,2,false)!=Path::Finished || p.playing || p.time!=6 || p.advance(0.1f,2,false)) return 129;
    p.play();
    p.time=5.95;
    if (p.advance(0.1f,2,true)!=Path::Looped || !p.playing || !approx(float(p.time),0.05f)) return 130;
    // Recording stops the playback; so does clearing.
    if (!p.add(p.at(p.time,2,true)) || p.playing || p.keys.size()!=5) return 131;
    while (p.keys.size()<maxKeyframes) p.add({});
    if (p.add({}) || p.keys.size()!=maxKeyframes) return 132;
    p.play();
    p.clear();
    if (!p.keys.empty() || p.playing) return 133;
    return 0;
}

int path_settings() {
    const Settings d;
    if (d.path || d.pathLoop || !d.pathEase || d.pathSegment!=3) return 140;
    if (d.dollyZoom || d.pathSubjectDistance!=5 || d.pathTargetFov!=35) return 170;
    const auto dolly=parse_settings("[camera]\npath=on\npath_mode=dolly_zoom\npath_subject_distance=0.1\npath_target_fov=150\n");
    if (!dolly.valid || !dolly.dollyZoom || dolly.pathSubjectDistance!=0.1f || dolly.pathTargetFov!=150) return 171;
    if (!parse_settings("[camera]\npath_mode=normal\npath_subject_distance=1000\npath_target_fov=1\n").valid) return 172;
    for (auto bad:{"path_mode=dolly","path_subject_distance=0.099","path_subject_distance=1001","path_target_fov=0",
                   "path_target_fov=151","path_mode=dolly_zoom\npath_mode=normal","path_subject_distance=nan"})
        if (parse_settings(std::string("[camera]\n")+bad+"\n").valid) return 173;
    // Off, the keyframe keys are free.
    auto s=parse_settings("[camera]\ndown=delete\nup=insert\nreset=end\n");
    if (!s.valid || s.keys[PathAdd] || s.keys[PathPlay] || s.keys[PathClear] || !s.names[PathPlay].empty()) return 141;
    s=parse_settings("[camera]\npath=on\n");
    if (!s.valid || !s.path || s.keys[PathAdd]!=VK_INSERT || s.keys[PathPlay]!=VK_END || s.keys[PathClear]!=VK_DELETE ||
        s.names[PathAdd]!="insert" || s.names[PathClear]!="delete") return 142;
    s=parse_settings("[camera]\npath=on\npath_segment=0.2\npath_loop=on\npath_ease=off\npath_add=numpad0\npath_clear=off\n"
                     "down=delete\n");
    if (!s.valid || s.pathSegment!=0.2f || !s.pathLoop || s.pathEase || s.keys[PathAdd]!=VK_NUMPAD0 || s.keys[PathClear] ||
        s.keys[Down]!=VK_DELETE) return 143;
    if (!parse_settings("[camera]\npath_segment=60\n").valid) return 144;
    for (const char *bad:{"[camera]\npath=yes\n","[camera]\npath=on\npath=on\n","[camera]\npath_segment=0.1\n",
                          "[camera]\npath_segment=61\n","[camera]\npath_segment=slow\n","[camera]\npath_loop=1\n",
                          "[camera]\npath_ease=on\npath_ease=on\n","[camera]\npath_play=f10\n",
                          // A default keyframe key taken by another action, the depth of field's included.
                          "[camera]\npath=on\ndown=delete\n","[camera]\npath=on\nreset=end\n",
                          "[camera]\npath=on\ndof=on\npath_add=prior\n"})
        if (parse_settings(bad).valid) return 145;
    return 0;
}

int dolly_zoom() {
    Free view;
    view.start({{2,4,-6},euler(5,25,-4),75});
    view.zoom=1.5f;
    const Free before=view;
    Path path;
    if (path.play_dolly(view,5,35)) return 174;
    const Pose first{{4,3,1},euler(15,-30,7),60};
    path.add(first);
    const auto axis=rotate(first.rotation,{0,0,1});
    const auto subject=first.position+axis*5;
    // A single key generates the dolly along its optical axis. Measure
    // the projected framing from the actual free camera pose each step.
    for (float target:{35.f,90.f}) {
        view=before;
        if (!path.play_dolly(view,5,target) || path.length(1)!=1) return 175;
        path.step(view,0,1,false,true);
        if (!same(view.pose(),first)) return 176;
        for (int i=0;i<10;++i) {
            path.step(view,0.1f,1,false,true);
            const auto pose=view.pose();
            const auto delta=subject-pose.position;
            if (!same_rotation(pose.rotation,first.rotation) || !approx(delta,axis*dot(delta,axis)) ||
                !approx(dot(delta,axis)*half_tan(pose.fov),5*half_tan(60))) return 177;
        }
        if (path.playing || path.dolly || path.keys.size()!=1 || !same(path.keys[0],first) ||
            !approx(view.pose().fov,target)) return 178;
        path.stop(view);
        if (!approx(view.pose().fov,target)) return 179;
    }
    // Loop without appending synthetic keys. Cancellation restores the
    // previous camera, including its separate zoom factor.
    view=before;
    path.play_dolly(view,5,40);
    path.time=0.95;
    if (path.step(view,0.1f,1,true,false)!=Path::Looped || !path.playing) return 180;
    path.stop(view);
    if (!same(view.pose(),before.pose()) || view.zoom!=before.zoom || path.playing || path.dolly) return 181;
    // Stop the travel at a distance limit and keep the subject size.
    for (float depth:{minFocus,maxFocus}) {
        const float target=depth==minFocus?150.f:1.f;
        path.play_dolly(view,depth,target);
        path.time=0.95;
        if (path.step(view,0.1f,1,false,false)!=Path::Finished || !same(view.pose(),first)) return 182;
    }
    path.clear();
    path.add({{0,0,0},euler(0,0,0),60});
    path.add({{3,0,2},euler(0,0,0),10});
    path.play_dolly(view,5,12);
    path.time=0.95;
    // Lateral travel changes range but not depth. Ignore the last key's
    // FOV and the automatic target. The original track stays intact.
    if (path.step(view,0.1f,1,false,false)!=Path::Finished ||
        !approx(3*half_tan(view.pose().fov),5*half_tan(60)) || path.keys[1].fov!=10) return 183;
    if (!path.play()) return 184;
    path.time=0.95;
    if (path.step(view,0.1f,1,false,false)!=Path::Finished || !same(view.pose(),path.keys[1])) return 185;
    // Cross the subject, turn away from it, or exceed the distance/FOV limits.
    for (auto end:{Pose{{0,0,6}},Pose{{},euler(0,170,0)},Pose{{0,0,-1001}},Pose{{0,0,4.9f}}}) {
        view=before;
        path.keys.back()=end;
        path.play_dolly(view,5,35);
        path.step(view,0,1,false,false);
        path.time=0.95;
        if (path.step(view,0.1f,1,false,false)!=Path::OutOfRange || path.playing || path.dolly ||
            !same(view.pose(),before.pose()) || view.zoom!=before.zoom) return 186;
    }
    return 0;
}

int gamepad() {
    // The default layout needs six digital reads and two analogue reads.
    // The two stick clicks are also in the chord and must not be read twice.
    const auto defaults=parse_settings("[camera]\n");
    pad::Sample raw;
    unsigned calls{};
    raw.sample(defaults.pad,true,[&](pad::Button key) {
        ++calls;
        return key==pad::RT?0.72f:key==pad::LT?0.18f:key==pad::LB || key==pad::Up?1.f:0.f;
    });
    if (calls!=8) return 150;
    raw.left={0.6f,-0.2f};raw.right={-0.4f,0.8f};
    pad::State state;
    state.update(defaults.pad,true,{});
    auto result=state.update(defaults.pad,true,raw);
    if (result.move.x!=raw.left.x || result.turn.y!=raw.right.y || !approx(result.lift,0.54f) ||
        result.roll!=1 || result.zoom!=1 || result.fast || result.reset || result.toggle) return 151;
    raw.values[pad::L3]=raw.values[pad::R3]=1;
    result=state.update(defaults.pad,true,raw);
    if (!result.toggle || result.fast || result.reset || result.roll!=1 || result.zoom!=1) return 152;
    if (state.update(defaults.pad,true,raw).toggle) return 153;
    raw.values[pad::L3]=0;
    if (state.update(defaults.pad,true,raw).reset) return 154;
    state.update(defaults.pad,true,{});
    if (!state.update(defaults.pad,true,raw).reset) return 155;

    const auto swapped=parse_settings("[camera]\npad_chord=lt+a\npad_move=right\npad_turn=left\n"
        "pad_rise=lt\npad_sink=rt\npad_roll_left=x\npad_roll_right=y\npad_zoom_in=left\npad_zoom_out=right\n"
        "pad_fast=b\npad_reset=a\n");
    if (!swapped.valid || swapped.pad.chord[0]!=pad::LT || swapped.pad.chord[1]!=pad::A) return 156;
    auto read=[&]{return state.update(swapped.pad,swapped.padToggle,raw);};
    raw.values={};
    raw.values[pad::LT]=0.8f;
    raw.values[pad::A]=1;
    state={}; // Reload while holding the new toggle.
    result=read();
    if (result.toggle || result.reset || result.lift) return 157;
    raw.values={};
    read();
    raw.values[pad::X]=raw.values[pad::Right]=raw.values[pad::B]=1;
    raw.values[pad::LT]=0.375f;
    result=read();
    if (result.move.y!=raw.right.y || result.turn.x!=raw.left.x || result.lift!=0.375f ||
        !result.fast || result.reset || result.roll!=1 || result.zoom!=-1) return 158;
    raw.values[pad::A]=1;
    if (read().toggle) return 159;
    raw.values[pad::LT]=0.5f;
    result=read();
    if (!result.toggle || result.reset || result.lift || !result.fast) return 160;
    raw.values[pad::A]=0;
    raw.values[pad::LT]=0.3f;
    if (read().lift) return 161;
    raw.values={};
    read();
    raw.values[pad::A]=raw.values[pad::LT]=1;
    result=state.update(swapped.pad,false,raw);
    if (result.toggle || !result.reset || result.lift!=1) return 162;
    const auto disabled=parse_settings("[camera]\npad_move=off\npad_turn=off\npad_reset=off\npad_sink=off\npad_rise=off\n");
    result=state.update(disabled.pad,false,raw);
    if (!disabled.valid || result.turn.x || result.move.y || result.lift || result.reset) return 163;
    for (auto invalid:{"pad_chord=a+a","pad_chord=off+a","pad_chord=a+","pad_chord=+b","pad_chord=a+b+y",
                       "pad_chord=lt + rt","pad_chord=ps_cross+lb","pad_chord=left","pad_move=right",
                       "pad_move=left\npad_move=off","pad_turn=a","pad_rise=lt","pad_fast=x\npad_reset=x",
                       "pad_rise=","pad_reset=Left","pad_foo=off","pad_toggle=off\npad_chord=off"})
        if (parse_settings(std::string("[camera]\n")+invalid+"\n").valid) return 164;
    return 0;
}

int settings() {
    const Settings d;
    if (d.present || !d.enabled || !d.padToggle || d.keys[Toggle] || d.keys[Forward]!='W' || d.keys[Left]!='A' ||
        d.keys[Up]!=VK_SPACE || d.keys[Down]!=VK_CONTROL || d.keys[RollLeft]!='Q' || d.keys[Fast]!=VK_SHIFT ||
        d.keys[Reset]!=VK_HOME || d.keys[Hold]!=VK_F6 || d.hold!="f6" || d.speeds.move!=3 || d.speeds.turn!=120 ||
        d.speeds.roll!=45 || d.speeds.wheel!=1.1f || d.speeds.mouse!=0.1f || d.follow || d.fov!=0 ||
        d.free_camera() || d.global_fov()!=0) return 60;
    auto s=parse_settings("\xef\xbb\xbf; free camera\r\n[camera]\r\ntoggle = vk_f7\r\nenabled=on\r\n");
    if (!s.valid || !s.present || !s.enabled || s.keys[Toggle]!=VK_F7 || s.toggle!="f7" || s.keys[Back]!='S') return 61;
    s=parse_settings("[camera]\nenabled=off\npad_toggle=off\nforward=up\nback=down\nhold=off\nreset=;\n"
                     "move_speed=5\nturn_speed=90.5\nroll_speed=30\nwheel_zoom=1.25\nmouse_turn=0.25\n");
    if (!s.valid || s.enabled || s.padToggle || s.keys[Forward]!=VK_UP || s.keys[Hold] || !s.hold.empty() ||
        s.keys[Reset]!=ef::virtual_key(";") || s.speeds.move!=5 || s.speeds.turn!=90.5f || s.speeds.roll!=30 ||
        s.speeds.wheel!=1.25f || s.speeds.mouse!=0.25f) return 62;
    if (!parse_settings("[camera]\n").valid) return 63;
    for (const char *bad:{"","toggle=f7\n","[camera]\ntoggle=f10\n","[camera]\ntoggle=f7\ntoggle=f8\n",
                          "[camera]\nenabled=on\nenabled=on\n","[camera]\nmove_speed=1\nmove_speed=2\n",
                          "[camera]\nfly=w\n","[camera]\nforward=nothing\n","[camera]\nenabled=yes\n",
                          "[camera]\npad_toggle=1\n","[camera]\ntoggle=w\n","[camera]\nhold=space\n",
                          "[camera]\nmove_speed=0\n","[camera]\nwheel_zoom=1\n","[camera]\nturn_speed=fast\n",
                          "[camera]\nmouse_turn=-1\n","[camera]\nmouse_turn=11\n","[camera]\ntoggle\n","[other]\ntoggle=f7\n","[camera]\n[camera]\n",
                          "[camera]\n\xff\n",
                          // Keys of 0.1.0.225 are gone.
                          "[camera]\nyaw_left=numpad4\n","[camera]\nlock=numpad0\n","[camera]\nzoom_in=add\n",
                          "[camera]\nfaster=multiply\n","[camera]\nzoom_speed=1.5\n","[camera]\npitch_up=numpad8\n"})
        if (parse_settings(bad).valid) return 64;
    if (parse_settings("[camera]\n;"+std::string(4096,'x')).valid) return 65;
    // A rebound default frees its key for another action.
    s=parse_settings("[camera]\nforward=up\ntoggle=w\n");
    if (!s.valid || s.keys[Toggle]!='W') return 66;
    // Follow and the field of view. The pad switch alone makes the free camera usable.
    s=parse_settings("[camera]\nfollow=on\nfov=75\n");
    if (!s.valid || !s.follow || s.fov!=75 || !s.free_camera() || s.global_fov()!=75) return 67;
    s=parse_settings("[camera]\npad_toggle=off\nfov=150\n");
    if (!s.valid || s.free_camera() || s.global_fov()!=150) return 68;
    s=parse_settings("[camera]\nenabled=off\nfov=60\nfollow=off\n");
    if (!s.valid || s.follow || s.free_camera() || s.global_fov()!=0) return 69;
    s=parse_settings("[camera]\nfov=off\n");
    if (!s.valid || s.fov!=0) return 90;
    for (const char *bad:{"[camera]\nfov=10\n","[camera]\nfov=151\n","[camera]\nfov=wide\n","[camera]\nfov=70\nfov=80\n",
                          "[camera]\nfollow=yes\n","[camera]\nfollow=on\nfollow=off\n"})
        if (parse_settings(bad).valid) return 91;
    return 0;
}
}

int main() {
    if (const int r=math()) return r;
    if (const int r=free_camera()) return r;
    if (const int r=mode()) return r;
    if (const int r=overlay()) return r;
    if (const int r=lens()) return r;
    if (const int r=follow()) return r;
    if (const int r=focus()) return r;
    if (const int r=dof_settings()) return r;
    if (const int r=path()) return r;
    if (const int r=path_settings()) return r;
    if (const int r=dolly_zoom()) return r;
    if (const int r=gamepad()) return r;
    return settings();
}
