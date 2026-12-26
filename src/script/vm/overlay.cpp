#include "machine.h"
#include <algorithm>
#include <cstring>

namespace ef::script {
// EFMI's text ABI supplies one line record per group of up to 64
// characters. Expand each group into instanced quads, avoiding a geometry
// shader feature requirement and depth clipping of packed D3D coordinates.
void Machine::draw_text(u32 count,u32 start) {
    const auto layout=view(program.intern("gs-t112")).read();
    const auto text=view(program.intern("gs-t113")).read();
    const auto params=view(program.intern("gs-t114")).read();
    if (layout.size()<32 || text.empty() || params.size()<18*4 || !slots.ps[100].data) return;
    struct Line { u32 first,length;float x,y; };
    auto line=[&](size_t i){Line result;memcpy(&result,layout.data()+i*sizeof(Line),sizeof(Line));return result;};
    const auto size=line(0);
    float p[18];
    memcpy(p,params.data(),sizeof(p));
    auto x=p[0],y=p[1],z=p[2],w=p[3];
    const float scale=p[17]*std::max(1.f,cs.params[3]/120.f);
    if (!(cs.params[0]>0 && cs.params[1]>0 && scale>0)) return;
    const float cx=(x+z)/2,cy=(y+w)/2;
    if (p[14]==1) z=x+size.x;
    else if (p[14]==2) {x=cx-size.x/2;z=cx+size.x/2;}
    else if (p[14]==3) x=z-size.x;
    if (p[15]==1) w=y+size.y;
    else if (p[15]==2) {y=cy-size.y/2;w=cy+size.y/2;}
    else if (p[15]==3) y=w-size.y;
    const auto shift=((z-x)-(p[2]-p[0]))*p[16]/2;
    const auto end=std::min<size_t>(layout.size()/sizeof(Line),size_t(start)+count);
    for (size_t i=std::max(1u,start);i<end && menu.size()<4096;++i) {
        const auto row=line(i);
        if (!row.length || row.first>=text.size()) break;
        const auto n=std::min<size_t>({64,row.length,text.size()-row.first});
        auto &item=menu.emplace_back();
        item.vertex=drawing->vertex;item.pixel=drawing->pixel;
        item.image=slots.ps[100].record();item.count=4;item.textInstances=u32(n+1);
        auto &v=item.params;
        std::copy_n(p+4,8,v.begin());
        v[8]=x-p[12];v[9]=y+p[13];v[10]=z+p[12];v[11]=w-p[13];
        v[12]=x+row.x+shift;v[13]=y+row.y;
        v[14]=2*scale/cs.params[0];v[15]=2*scale/cs.params[1];
        v[16]=float(i==1 && start==0);
        for (size_t j=0;j<n;++j) v[20+j]=text[row.first+j];
    }
}
// A clear starts a private attachment's lifetime for this Present. Only
// the recorded version can feed later passes. Never capture a game target,
// a compute allocation or an immutable file image as a writable layer.
bool Machine::clear_overlay(const View &view,const std::array<float,4> &color) {
    if (!view.data || !view.data->image || view.original>=0 || view.offset || view.length) return false;
    const auto &d=*view.data;
    if (!d.width || !d.height || d.mips!=1 || !d.file.empty() || d.mapped || d.gamePixels ||
        d.imageViewSerial || d.texture || d.bytes || menu.size()>=4096) return false;
    const auto fmt=format_code(d.format);
    if (!fmt || (view.viewFormat && view.viewFormat!=fmt)) return false;
    auto &item=menu.emplace_back();
    item.target=view.record();
    item.target.viewFormat=fmt;
    item.clearColor=color;
    clearedLayers[item.target.data.get()]=fmt;
    return true;
}

void Machine::draw_overlay(const Instruction &i) {
    if (!drawing || drawing->vertex.empty() || drawing->pixel.empty() || menu.size()>=4096) return;
    const auto &pass=drawing->graphics;
    View target;
    // Never leak a nested draw from a private target onto the window.
    if (targets[0].data && (!pass || pass->target.route!=TargetRoute::Resource)) return;
    if (pass && pass->target.route==TargetRoute::Resource) {
        if (!targets[0].data || targets[0].original>=0) return;
        const auto &v=targets[0];
        if (!pass->target.viewport && (v.data->width!=frame.width || v.data->height!=frame.height)) return;
        for (size_t n=1;n<targets.size();++n) if (targets[n]) return;
        const auto found=clearedLayers.find(v.data->recorded.get());
        if (found==clearedLayers.end() || (v.viewFormat && v.viewFormat!=found->second)) return;
        target=v.record();
        target.viewFormat=found->second;
    }
    u32 count,start,instances=1,first=0;
    if (i.op==Op::RenderIndirect) {
        const auto a=indirect_arguments(i);
        count=a[0];instances=a[1];start=a[2];first=a[3];
        if (!count || !instances) return;
    } else {
        const auto &a=program.args[i.a];
        count=positive(eval(a[0]));start=positive(eval(a[i.b?2:1]));
        if (i.b) {instances=positive(eval(a[1]));first=positive(eval(a[3]));}
    }
    if (drawing->textDraw) {
        if (!target) draw_text(count,start);
        return;
    }
    if (!count || count>65536 || !instances || count-1>UINT32_MAX-start || instances-1>UINT32_MAX-first) return;
    auto &item=menu.emplace_back(drawing->vertex,drawing->pixel,slots.ps[100].record(),cs.params,count,start);
    item.instances=instances;item.firstInstance=first;
    item.target=std::move(target);item.style=pass;
    auto bind=[&](DrawSlots::Stage stage,const auto &views) {
        for (u32 n=0;n<views.size();++n) {
            if (!views[n].data || (stage==DrawSlots::PixelViews && n==100)) continue;
            item.textures.push_back({DrawSlots::source_slot(stage,n),views[n].record()});
        }
    };
    bind(DrawSlots::VertexViews,slots.vs);
    bind(DrawSlots::PixelViews,slots.ps);
}

void Machine::present_frame(const Frame &f) {
    frameScale=frame.time>0 && f.time>frame.time?(f.time-frame.time)*120.f:1.f;
    frame=f;
    clearedLayers.clear();
    menu.clear();
    menuPad.reset();
    snapshots.clear();
    input=nullptr; out=nullptr;
    // Culling a UID label can remove the draw that normally closes its
    // legacy group. Keep the nickname rule for this frame, then expire
    // only the verified group's flag before the next screen can reuse it.
    if (hiddenUidThisFrame) {
        for (auto [id,field]:program.legacyUidFlags)
            if ((hiddenUidThisFrame&field) && program.symbols[id].val==1) set(id,0);
        hiddenUidThisFrame=0;
    }
    ++frameNo;
    if (!program.animations.empty()) update_animations();
    waiting.clear();
    posePasses.clear();
    serial=0;
    slots.clear();
    targets={};
    auto invoke=[&](Id id) {
        budget=500000;
        try {run(id);} catch(const Fault &e){record_fault(e.what);}
    };
    for (auto id:program.present) invoke(id);
    update_keys();
    if (!program.menus.empty()) update_menus();
    else for (auto &action:frame.actions)
        if (action.kind!=ControlAction::Key) action.outcome=ControlAction::NotFound;
    for(auto id:program.post) invoke(id);
    // Post lists can add a colour wheel above the panel. Draw the pad
    // pointer last, using the same client point as the hit test.
    if (menuPad && menuFocus.owner && menu.size()<4096 && frame.width && frame.height) {
        auto &item=menu.emplace_back();
        item.widget=true;
        item.count=4;
        const float size=std::max(18.f,frame.height/54.f);
        auto &p=item.params;
        p[2]=size/frame.width;p[3]=size/frame.height;
        p[0]=menuPad->x-p[2]*.5f;p[1]=menuPad->y-p[3]*.5f;
        p[6]=1;p[7]=-1;p[12]=float(menu::PaletteIcon::Marker);
    }
    frame.actions={};
}
} // namespace ef::script
