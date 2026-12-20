#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

// Engine-free part of the free camera. Unity conventions: left-handed,
// +X right, +Y up, +Z forward, quaternions stored x,y,z,w, angles in degrees.
namespace ef::camera {
// Same layout as UnityEngine.Vector2, Vector3 and Quaternion, so the
// generated entries can take and return them by value under Win64 rules.
struct Vec2 {float x,y;};
struct Vec3 {float x,y,z;};
struct Quat {float x,y,z,w;};
static_assert(sizeof(Vec2)==8 && sizeof(Vec3)==12 && sizeof(Quat)==16);

inline constexpr float pi=3.14159265358979f;
inline constexpr float minFov=1,maxFov=150,maxPitch=89;

inline Vec3 operator+(Vec3 a,Vec3 b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
inline Vec3 operator-(Vec3 a,Vec3 b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
inline Vec3 operator*(Vec3 a,float s) {return {a.x*s,a.y*s,a.z*s};}
inline float dot(Vec3 a,Vec3 b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
inline Vec3 cross(Vec3 a,Vec3 b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}

// Hamilton product, as Unity's operator*: a*b applies b first.
inline Quat operator*(Quat a,Quat b) {
    return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
            a.w*b.y+a.y*b.w+a.z*b.x-a.x*b.z,
            a.w*b.z+a.z*b.w+a.x*b.y-a.y*b.x,
            a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}
inline float dot(Quat a,Quat b) {return a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w;}
inline Quat normalize(Quat q) {
    const float n=std::sqrt(dot(q,q));
    return n>0?Quat{q.x/n,q.y/n,q.z/n,q.w/n}:Quat{0,0,0,1};
}
inline Vec3 rotate(Quat q,Vec3 v) {
    const Vec3 u{q.x,q.y,q.z};
    const auto t=cross(u,v)*2;
    return v+t*q.w+cross(u,t);
}
inline Quat axis_angle(Vec3 axis,float degrees) {
    const float h=degrees*pi/360;
    const float s=std::sin(h);
    return {axis.x*s,axis.y*s,axis.z*s,std::cos(h)};
}
// Quaternion.Euler order: roll about Z, then pitch about X, then yaw about
// Y. So yaw turns about the world vertical and pitch about the camera's own
// right axis. Positive pitch looks down, yaw turns right, roll tilts left.
inline Quat euler(float pitch,float yaw,float roll) {
    return axis_angle({0,1,0},yaw)*axis_angle({1,0,0},pitch)*axis_angle({0,0,1},roll);
}
struct Angles {float pitch,yaw,roll;};
// The inverse of euler for pitch within (-90, 90).
inline Angles angles(Quat q) {
    const auto f=rotate(q,{0,0,1}),r=rotate(q,{1,0,0}),u=rotate(q,{0,1,0});
    constexpr float deg=180/pi;
    return {std::asin(std::clamp(-f.y,-1.f,1.f))*deg,std::atan2(f.x,f.z)*deg,std::atan2(r.y,u.y)*deg};
}
inline float wrap(float a) {return a-360*std::floor((a+180)/360);}

inline float half_tan(float fov) {return std::tan(fov*pi/360);}
// Vertical field of view after magnifying by z.
inline float zoomed(float fov,float z) {
    return std::clamp(std::atan(half_tan(fov)/z)*360/pi,minFov,maxFov);
}
// The magnification range that keeps a base view within the limits, so
// zooming past a limit does not wind up an unseen factor.
inline float clamp_zoom(float fov,float z) {
    const float t=half_tan(std::clamp(fov,minFov,maxFov));
    return std::clamp(z,t/half_tan(maxFov),t/half_tan(minFov));
}

struct Pose {
    Vec3 position{};
    Quat rotation{0,0,0,1};
    float fov=60;
};
inline bool same_position(Vec3 a,Vec3 b) {const auto d=a-b;return dot(d,d)<1e-8f;}
// The engine re-normalises and may flip the sign of what it reads back.
inline bool same_rotation(Quat a,Quat b) {return std::abs(dot(a,b))>1-1e-6f;}
inline bool same_fov(float a,float b) {return std::abs(a-b)<1e-4f;}
inline bool same(const Pose &a,const Pose &b) {
    return same_position(a.position,b.position) && same_rotation(a.rotation,b.rotation) && same_fov(a.fov,b.fov);
}

struct Speeds {
    // Metres per second, stick degrees per second, roll degrees per second,
    // magnification per wheel notch, mouse degrees per count.
    float move=3,turn=120,roll=45,wheel=1.1f,mouse=0.1f;
};
// Wheel notches per second of a held d-pad.
inline constexpr float padZoomRate=10;
inline constexpr float fastFactor=4;

// One frame of input. Axes are -1..1 unless noted.
struct Input {
    Vec2 move{};       // x right, y forward: keys and left stick
    float lift{};      // world up
    float roll{};      // positive tilts left
    Vec2 mouse{};      // counts moved: +x right, +y towards the user
    Vec2 stick{};      // right stick: +y up
    float wheel{};     // notches, positive zooms in
    float zoom{};      // d-pad, positive zooms in
    bool fast{};
};

// The free camera's absolute pose. Main thread only in the runtime.
struct Free {
    Vec3 position{};
    float pitch{},yaw{},roll{},fov=60,zoom=1;
    void start(const Pose &p) {
        const auto a=angles(p.rotation);
        position=p.position;
        pitch=std::clamp(a.pitch,-maxPitch,maxPitch);
        yaw=a.yaw;
        roll=a.roll;
        fov=p.fov;
        zoom=1;
    }
    // Back to the game camera, level and at its field of view.
    void reset(const Pose &p) {start(p);roll=0;}
    Pose pose() const {return {position,normalize(euler(pitch,yaw,roll)),zoomed(fov,zoom)};}
    // dt is capped at 0.1 s. The mouse turns per count, not per second:
    // right turns right, up looks up.
    void step(const Input &in,float dt,const Speeds &s) {
        const float t=std::clamp(dt,0.f,0.1f);
        yaw=wrap(yaw+in.mouse.x*s.mouse+in.stick.x*s.turn*t);
        pitch=std::clamp(pitch+in.mouse.y*s.mouse-in.stick.y*s.turn*t,-maxPitch,maxPitch);
        roll=wrap(roll+std::clamp(in.roll,-1.f,1.f)*s.roll*t);
        Vec2 m=in.move;
        if (const float l=std::sqrt(m.x*m.x+m.y*m.y);l>1) m={m.x/l,m.y/l};
        const float speed=s.move*(in.fast?fastFactor:1)*t;
        position=position+rotate(euler(pitch,yaw,roll),Vec3{m.x,0,m.y}*speed)+
            Vec3{0,std::clamp(in.lift,-1.f,1.f)*speed,0};
        zoom=clamp_zoom(fov,zoom*std::pow(s.wheel,in.wheel+in.zoom*padZoomRate*t));
    }
};

enum Switch : unsigned {ToggleKey=1,PadToggle=2,HoldKey=4};
enum Event : unsigned {NoEvent=0,TurnedOn=1,TurnedOff=2,Held=4,Resumed=8};

// On, off and hold. Held keeps the camera in place and hands control back
// to the character. Main thread only in the runtime.
struct Mode {
    bool on{},held{};
    unsigned previous{};
    bool driving() const {return on && !held;}
    unsigned stop() {
        if (!on) return NoEvent;
        on=held=false;
        return TurnedOff;
    }
    // pressed: Switch bits held now. blocked: the game's photo mode, a load,
    // a cutscene or a video. It switches the camera off and keeps it off.
    unsigned step(unsigned pressed,bool blocked) {
        const unsigned edges=pressed&~previous;
        previous=pressed;
        if (on && blocked) return stop();
        if (edges&(ToggleKey|PadToggle)) {
            if (on) return stop();
            if (blocked) return NoEvent;
            on=true;
            held=false;
            return TurnedOn;
        }
        if (on && (edges&HoldKey)) {
            held=!held;
            return held?Held:Resumed;
        }
        return NoEvent;
    }
};

// Writes the free pose once after the game's last write, however often and
// in whichever order the hooks run in one frame. Position, rotation and
// field of view are tracked apart, so the game pose to hand back stays
// right when the game rewrites only some of them.
struct Overlay {
    bool valid{};
    // The game's latest pose, and what this module wrote over it.
    Pose base,written;
    // Returns whether want differs from the camera and must be written.
    bool update(const Pose &current,const Pose &want) {
        if (!valid || !same_position(current.position,written.position)) base.position=current.position;
        if (!valid || !same_rotation(current.rotation,written.rotation)) base.rotation=current.rotation;
        if (!valid || !same_fov(current.fov,written.fov)) base.fov=current.fov;
        written=want;
        valid=true;
        return !same(want,current);
    }
    // Hands the camera back once: the game pose where the camera still
    // shows what this module wrote, the camera's own value elsewhere.
    bool restore(const Pose &current,Pose &target) {
        if (!valid) return false;
        valid=false;
        target=current;
        if (same_position(current.position,written.position)) target.position=base.position;
        if (same_rotation(current.rotation,written.rotation)) target.rotation=base.rotation;
        if (same_fov(current.fov,written.fov)) target.fov=base.fov;
        return !same(target,current);
    }
};

// Keep a positive plane for the perspective projection. Per-mesh
// visibility is handled separately before the renderer culls the scene.
inline constexpr float freeNear=0.001f;
inline float close_plane(float game) {return std::min(game,freeNear);}

// One camera property the free camera overrides, such as the near plane.
// The game's latest value is kept apart from what this module wrote, so the
// camera can be handed back once, like the pose.
template<class T> struct Override {
    bool valid{};
    T base{},written{};
    // The game's value, given what the camera holds now.
    T game(T current) {
        if (!valid || current!=written) base=current;
        return base;
    }
    // Records value; returns whether the camera must be written.
    bool want(T current,T value) {
        written=value;
        valid=true;
        return current!=value;
    }
    // The game's value, only where the camera still holds what was written.
    bool restore(T current,T &target) {
        if (!valid) return false;
        valid=false;
        target=base;
        return current==written && current!=base;
    }
};

inline float distance(Vec3 a,Vec3 b) {const auto d=a-b;return std::sqrt(dot(d,d));}

// Depth of field of the free camera: focus distance in metres, blur in the
// game's units (HGDepthOfField allows radii up to 10).
inline constexpr float minFocus=0.1f,maxFocus=1000,maxBlur=10;
// Range of the blur keys' factor on the configured blur.
inline constexpr float minBlurScale=1.f/16,maxBlurScale=16;
// A held focus or blur key doubles or halves its value each second.
inline constexpr float dofRate=2;

// Main thread only in the runtime.
struct Focus {
    // Metres; 0 follows the main character.
    float manual{};
    float scale=1;
    // The distance used last, kept while no character is found.
    float last=10;
    void start(float configured) {manual=configured;scale=1;}
    // focus: +1 farther, -1 closer. blur: +1 more, -1 less. target: the
    // distance to the main character, 0 without one. dt is capped at 0.1 s.
    // A focus key in automatic mode continues from the current distance.
    float step(float focus,float blur,float dt,float target) {
        const float t=std::clamp(dt,0.f,0.1f);
        if (!manual && target>0) last=std::clamp(target,minFocus,maxFocus);
        if (focus) manual=std::clamp((manual?manual:last)*std::pow(dofRate,focus*t),minFocus,maxFocus);
        scale=std::clamp(scale*std::pow(dofRate,blur*t),minBlurScale,maxBlurScale);
        if (manual) last=manual;
        return last;
    }
    float blur(float configured) const {return std::clamp(configured*scale,0.f,maxBlur);}
};

// Shortest rotation from a to b at t in 0..1.
inline Quat slerp(Quat a,Quat b,float t) {
    float d=dot(a,b);
    if (d<0) {
        b={-b.x,-b.y,-b.z,-b.w};
        d=-d;
    }
    float wa=1-t,wb=t;
    // Nearly equal rotations blend linearly and normalise.
    if (d<0.9995f) {
        const float angle=std::acos(d),s=std::sin(angle);
        wa=std::sin(wa*angle)/s;
        wb=std::sin(wb*angle)/s;
    }
    return normalize({a.x*wa+b.x*wb,a.y*wa+b.y*wb,a.z*wa+b.z*wb,a.w*wa+b.w*wb});
}
// Uniform Catmull-Rom between p1 and p2 at t in 0..1.
inline Vec3 catmull_rom(Vec3 p0,Vec3 p1,Vec3 p2,Vec3 p3,float t) {
    const float t2=t*t,t3=t2*t;
    return (p1*2+(p2-p0)*t+(p0*2-p1*5+p2*4-p3)*t2+(p1*3-p0-p2*3+p3)*t3)*0.5f;
}

inline constexpr size_t maxKeyframes=64;
// Seconds from one keyframe to the next.
inline constexpr float minSegment=0.2f,maxSegment=60;

// The half-height of the frame at the subject is depth * tan(vertical FOV/2).
// Store the subject relative to the first key to avoid subtracting two
// large world coordinates after adding a small focus distance.
struct DollyZoom {
    Free before;
    Vec3 forward;
    float depth,halfHeight,endDepth;

    bool frame(Pose &pose,const Pose &first,bool automatic,float progress) const {
        float z{};
        if (automatic) {
            z=std::lerp(depth,endDepth,progress);
            pose.position=first.position+forward*(depth-z);
        } else {
            const auto toSubject=(first.position-pose.position)+forward*depth;
            z=dot(toSubject,rotate(pose.rotation,{0,0,1}));
        }
        // A point behind the camera cannot be framed. Also stop before
        // the requested composition would exceed the physical lens limits.
        constexpr float tolerance=1e-5f;
        if (!std::isfinite(z) || z<minFocus*(1-tolerance) || z>maxFocus*(1+tolerance)) return false;
        const float fov=std::atan2(halfHeight,z)*360/pi;
        if (!std::isfinite(fov) || fov<minFov*(1-tolerance) || fov>maxFov*(1+tolerance)) return false;
        pose.fov=std::clamp(fov,minFov,maxFov);
        return true;
    }
};

// Keyframes of the free camera and their playback. Main thread only in the
// runtime.
struct Path {
    std::vector<Pose> keys;
    bool playing{};
    std::optional<DollyZoom> dolly;
    // Seconds into the current pass.
    double time{};
    // Recording stops the playback. False once full.
    bool add(const Pose &p) {
        playing=false;
        dolly.reset();
        if (keys.size()>=maxKeyframes) return false;
        keys.push_back(p);
        return true;
    }
    void clear() {
        keys.clear();
        playing=false;
        dolly.reset();
    }
    // Plays from the first keyframe; needs two.
    bool play() {
        if (keys.size()<2) return false;
        dolly.reset();
        playing=true;
        time=0;
        return true;
    }
    bool play_dolly(const Free &view,float depth,float targetFov) {
        if (keys.empty() || !(depth>=minFocus && depth<=maxFocus) ||
            !(targetFov>=minFov && targetFov<=maxFov)) return false;
        const auto &first=keys.front();
        if (!(first.fov>=minFov && first.fov<=maxFov)) return false;
        const float h=depth*half_tan(first.fov);
        dolly=DollyZoom{view,rotate(first.rotation,{0,0,1}),depth,h,
                        std::clamp(h/half_tan(targetFov),minFocus,maxFocus)};
        playing=true;
        time=0;
        return true;
    }
    void stop(Free &view) {
        if (dolly) view=dolly->before;
        dolly.reset();
        playing=false;
    }
    double length(float segment) const {
        if (dolly && keys.size()==1) return segment;
        return keys.size()<2?0:double(segment)*double(keys.size()-1);
    }
    float progress(double t,float segment,bool ease) const {
        const float u=float(std::clamp(t/length(segment),0.,1.));
        return ease?u*u*(3-2*u):u;
    }
    // The pose at t seconds into a pass. Ease slows the start and end of the
    // whole pass, not of each segment.
    Pose at(double t,float segment,bool ease) const {
        if (keys.size()<2) return keys.empty()?Pose{}:keys.front();
        const float u=progress(t,segment,ease);
        const size_t last=keys.size()-1;
        const float x=u*float(last);
        const size_t i=std::min(size_t(x),last-1);
        const float f=x-float(i);
        const auto &a=keys[i?i-1:0],&b=keys[i],&c=keys[i+1],&d=keys[std::min(i+2,last)];
        return {catmull_rom(a.position,b.position,c.position,d.position,f),slerp(b.rotation,c.rotation,f),
                b.fov+(c.fov-b.fov)*f};
    }
    enum : unsigned {Looped=1,Finished=2,OutOfRange=3};
    // Advances real time, at most 0.1 s a frame. At the end a loop starts
    // again from the first keyframe; otherwise playback stops on the last.
    unsigned advance(float dt,float segment,bool loop) {
        if (!playing) return 0;
        time+=std::clamp(dt,0.f,0.1f);
        const double total=length(segment);
        if (time<total) return 0;
        if (loop) {
            time=std::fmod(time,total);
            return Looped;
        }
        time=total;
        playing=false;
        return Finished;
    }
    unsigned step(Free &view,float dt,float segment,bool loop,bool ease) {
        if (!playing) return 0;
        const auto event=advance(dt,segment,loop);
        auto pose=at(time,segment,ease);
        if (dolly) {
            const bool automatic=keys.size()==1;
            if (!dolly->frame(pose,keys.front(),automatic,automatic?progress(time,segment,ease):0)) {
                stop(view);
                return OutOfRange;
            }
            // Natural completion keeps the end composition. A later stop
            // must never restore an old camera or alter the recorded keys.
            if (!playing) dolly.reset();
        }
        view.start(pose);
        return event;
    }
};

// The target's movement since the previous frame. Nothing on the first frame
// or when the target changes, so a new target does not move the camera.
struct Follow {
    const void *target{};
    Vec3 last{};
    Vec3 step(const void *now,Vec3 at) {
        const auto moved=now && now==target?at-last:Vec3{};
        target=now;
        last=at;
        return moved;
    }
    void reset() {target=nullptr;}
};
}
