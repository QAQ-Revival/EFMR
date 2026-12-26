#include "machine.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ef::script {
namespace {
// Rows of the game's 256-byte instance record: world = row0*x + row1*y +
// row2*z + row3; rows 6-9 hold the previous pose.
constexpr size_t rowBytes=16,currentRoot=3,previousRoot=9;
}

void Machine::follow_anchor(Id id) {
    const auto &op=program.follows[id];
    const auto key=eval(op.key),scale=eval(op.scale);
    if (!(key>=0 && key<256 && key==std::trunc(key))) throw Fault{"invalid follow anchor key"};
    const auto window=source(op.window);
    const auto bytes=window.data && !window.data->image?record_bytes(window):std::span<const unsigned char>{};
    if (bytes.empty()) throw Fault{"unreadable follow anchor"};
    Anchor anchor;
    copy_mapped(anchor.root.data(),bytes.data()+currentRoot*rowBytes,12);
    copy_mapped(anchor.previous.data(),bytes.data()+previousRoot*rowBytes,12);
    anchor.key=u32(key);
    anchor.scale=scale;
    anchor.frame=frameNo;
    // Prune once on the first registration. One mesh may be submitted by
    // several passes, but actors 0, 8, ... have distinct world-space roots.
    if (!anchors.empty() && anchors.back().frame!=frameNo)
        std::erase_if(anchors,[&](const Anchor &a){return !recent(a.frame,frameNo);});
    size_t instances=0;
    for (const auto &a:anchors) {
        if (a.key!=anchor.key || a.frame!=frameNo) continue;
        if (a.root==anchor.root) return;
        ++instances;
    }
    // Keep up to 64 distinct actors per owner. Replace this key's stale
    // observations only when the first current-frame observation arrives.
    if (!instances) std::erase_if(anchors,[&](const Anchor &a){return a.key==anchor.key;});
    if (instances>=8) return;
    anchors.push_back(anchor);
    if (scale<0.999f || scale>1.001f) scaledFrame=ownerScaled[size_t(key)/8]=frameNo;
}

void Machine::follow(Id id) {
    const auto &op=program.follows[id];
    set(op.moved,0);
    if (!out || !input) throw Fault{"follow outside a draw"};
    // Another entry already owns this draw, or nobody is scaled.
    if (out->skip || !out->draws.empty() || input->start || !follow_active()) return;
    const auto owner=eval(op.owner),inner=eval(op.inner),outer=eval(op.outer),vertical=eval(op.vertical);
    if (owner>=0 && (!(owner<32) || !recent(ownerScaled[size_t(owner)],frameNo))) return;
    // Unscaled anchors still claim nearby objects, so a neighbour's scale never leaks.
    auto &candidates=followCandidates;
    candidates.clear();
    for (const auto &a:anchors) {
        if (owner>=0 && a.key/8!=u32(owner)) continue;
        if (!recent(a.frame,frameNo) || !(a.scale>0.1f && a.scale<10.f)) continue;
        auto &c=candidates.emplace_back(a);
        // Owner not drawn yet this frame: extrapolate last frame's root one frame ahead.
        if (a.frame!=frameNo) for (size_t i=0;i<3;++i) {
            c.previous[i]=a.root[i];
            c.root[i]=a.root[i]+(a.root[i]-a.previous[i]);
        }
    }
    if (candidates.empty()) return;
    const auto count=input->instances;
    if (count>256) throw Fault{"follow instance count"};
    auto window=source(op.window);
    if (!window.data || window.data->image) throw Fault{"unreadable follow window"};
    const auto size=size_t(count)*InstanceWindow::size;
    const auto bytes=count==1?record_bytes(window):window.read();
    if (bytes.size()<size) throw Fault{"short follow window"};
    struct Move {u32 record;float scale;const Anchor *owner;};
    std::array<Move,256> moves;
    size_t moved=0;
    for (u32 r=0;r<count;++r) {
        float root[4];
        copy_mapped(root,bytes.data()+r*InstanceWindow::size+currentRoot*rowBytes,sizeof(root));
        // The game leaves some records without a pose. They stay as written.
        if (!std::isfinite(root[0]) || !std::isfinite(root[1]) || !std::isfinite(root[2])) continue;
        float best=1e30f;
        const Anchor *nearest{};
        for (const auto &c:candidates) {
            const float dx=root[0]-c.root[0],dy=root[1]-c.root[1],dz=root[2]-c.root[2];
            const float h=std::sqrt(dx*dx+dz*dz);
            if (std::abs(dy)<=vertical && h<best) {best=h;nearest=&c;}
        }
        if (!nearest) continue;
        // 1 - smoothstep(inner, outer, h) with HLSL saturate semantics.
        float t=(best-inner)/(outer-inner);
        t=t>0?(t<1?t:1):0;
        const float w=1-t*t*(3-2*t),s=1+w*(nearest->scale-1);
        if (w>0 && s!=1) moves[moved++]={r,s,nearest};
    }
    if (!moved) return;
    // Keep every record so one packet draws all instances in their original order.
    window.length=size;
    auto output=copy_input(window);
    const auto target=output.write();
    if (target.size()!=size) throw Fault{"unreadable follow window"};
    for (size_t m=0;m<moved;++m) {
        const auto &[record,s,c]=moves[m];
        float rows[InstanceWindow::size/sizeof(float)];
        auto *data=target.data()+size_t(record)*InstanceWindow::size;
        std::memcpy(rows,data,sizeof(rows));
        for (size_t i=0;i<3;++i) {
            rows[currentRoot*4+i]=c->root[i]+s*(rows[currentRoot*4+i]-c->root[i]);
            rows[previousRoot*4+i]=c->previous[i]+s*(rows[previousRoot*4+i]-c->previous[i]);
        }
        // Only xyz of the two poses change. Flags and offsets keep their bits.
        for (u32 row:{0u,1u,2u,6u,7u,8u}) for (size_t i=0;i<3;++i) rows[row*4+i]*=s;
        std::memcpy(data,rows,sizeof(rows));
    }
    auto &dst=view(op.output,0,Access::Replace);
    assign_binding(op.output,dst,std::move(output));
    set(op.moved,float(moved));
}
} // namespace ef::script
