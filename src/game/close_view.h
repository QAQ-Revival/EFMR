#pragma once
#include "camera_math.h"
#include <cstdint>

// Visibility bounds are local to each renderer. No vertices, bones or
// camera transforms are changed by the close-view guard.
namespace ef::camera::close_view {
struct Bounds {
    Vec3 center,extents;
    bool same_size(const Bounds &b) const {
        return extents.x==b.extents.x && extents.y==b.extents.y && extents.z==b.extents.z;
    }
    bool operator==(const Bounds &b) const {
        return center.x==b.center.x && center.y==b.center.y && center.z==b.center.z &&
            same_size(b);
    }
};
static_assert(sizeof(Bounds)==24);

inline bool nearby(Vec3 camera,Vec3 feet,bool held) {
    const auto d=camera-feet;
    const float radius=held?1.9f:1.5f;
    return d.y>=-0.6f && d.y<=3.5f && d.x*d.x+d.z*d.z<=radius*radius;
}

// A world-space margin around the mesh in all directions. Unity's
// world-to-local matrix is column major. Project a sphere onto the local
// axes, including mirrored and non-uniformly scaled meshes.
inline std::optional<Bounds> padded(Bounds box,const float *inverse) {
    auto axis=[&](int i) {
        const Vec3 row{inverse[i],inverse[4+i],inverse[8+i]};
        return 1.25f*std::sqrt(dot(row,row));
    };
    const Vec3 extra{axis(0),axis(1),axis(2)};
    auto valid=[](float c,float size,float margin) {
        return std::isfinite(c) && std::isfinite(size) && size>=0 && margin>0 && margin<=10000;
    };
    const auto c=box.center,e=box.extents;
    if (!valid(c.x,e.x,extra.x) || !valid(c.y,e.y,extra.y) || !valid(c.z,e.z,extra.z)) return {};
    box.extents=box.extents+extra;
    return box;
}

// Preserve a replacement bounds value written by the game. Repeated
// visits must not keep adding padding to our own previous value.
struct Lease {
    Bounds original{},written{};
    bool active{};
    bool update(Bounds current,const float *inverse,Bounds &target) {
        if (active && current.same_size(written)) return false;
        active=false;
        const auto larger=padded(current,inverse);
        if (!larger || *larger==current) return false;
        original=current;
        target=written=*larger;
        active=true;
        return true;
    }
    bool restore(Bounds current,Bounds &target) {
        if (!active) return false;
        active=false;
        if (!current.same_size(written)) return false;
        target={current.center,original.extents};
        return true;
    }
};
}
