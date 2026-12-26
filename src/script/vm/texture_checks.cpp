#include "machine.h"
#include <algorithm>

namespace ef::script {
bool BufferRule::matches(const Data &data,const DrawArgs &args) const {
    if (data.image || !draw.matches(args)) return false;
    if (stride.op!=DrawTest::Any && (!data.stride || !stride.matches(data.stride))) return false;
    if (bytes.op==DrawTest::Any) return true;
    // REF windows keep their parent allocation. COPY creates an allocation
    // with its own size. Neither requires reading device or file contents.
    uint64_t size=data.bufferBytes;
    if (!size && data.bytes) size=data.bytes->size();
    if (!size && !data.file.empty()) {
        std::error_code ec;
        size=fs::file_size(data.file,ec);
        if (ec) return false;
        data.bufferBytes=size;
    }
    return size && bytes.matches(size);
}

float Program::buffer_filter(const Data &data,const DrawArgs &args,float fallback) const {
    bool matched=false;
    for (auto it=bufferRules.rbegin();it!=bufferRules.rend();++it) {
        if (!it->matches(data,args)) continue;
        if (it->filter) return *it->filter;
        matched=true;
    }
    return matched?1.f:fallback;
}

namespace {
u32 checked_format(const View &v) {
    if (!v.data || !v.data->image) return 0;
    v.data->dimensions();
    if (v.viewFormat) return v.viewFormat;
    const SV name=v.data->format;
    return name.starts_with("dxgi")?u32(number(name.substr(4),0)):format_code(name);
}
}

// Resolve a checked slot only when needed. The caller owns the target,
// including any changes made by an inner command list through "this".
void Machine::check_texture(Id id,std::optional<int> element,unsigned depth,Id phase) {
    if (!input || !id) return;
    id=target(id);
    const auto &symbol=program.symbols[id];
    const auto &name=symbol.name;
    const int pixel=symbol.kind==Name::PixelViews?symbol.slot:-1;
    u32 hash=0;
    const View *source=nullptr;
    if (element) {
        auto &pool=pool_state(id);
        if (pool.mode!=Pool::Ring || pool.capacity<=0) return;
        auto &n=*element;
        n%=pool.capacity;
        if (n<0) n+=pool.capacity;
        const auto found=pool.resources.find(n);
        if (found==pool.resources.end()) return;
        source=&found->second;
    } else if (pixel>=0) {
        // A check is not a binding. In particular, probing a whole range
        // of empty slots must not grow each subsequent texture snapshot.
        source=&std::as_const(slots.ps)[pixel];
        if (source->original==-1 && !source->data) {
            hash=input->imageHashes[pixel];
            if (!hash) {
                if (program.bufferCommands) source=&view(id);
                else if (program.imageCommands.empty()) return;
            }
        }
    } else if (slot(name,"vs-t",128)>=0 || slot(name,"cs-t",128)>=0 || name.starts_with("resource") ||
               (program.bufferCommands && (name=="ib" || slot(name,"vb",16)>=0 || slot(name,"vs-cb",16)>=0 ||
                slot(name,"ps-cb",16)>=0 || slot(name,"cs-cb",16)>=0 || slot(name,"cs-u",16)>=0))) {
        source=&view(id);
    } else return;

    struct Restore {
        CheckedTexture &current,previous;
        ~Restore() {current=previous;}
    } restore{checkedTexture,std::exchange(checkedTexture,CheckedTexture{id,element})};
    if (source->data && !source->data->image) {
        if (!program.bufferCommands) return;
        // An IB/VB hash was already dispatched as geometry. Only run the
        // independent descriptor checks explicitly requested by this command.
        const auto selected=source->data;
        const auto args=input->arguments();
        auto check=[&](bool post) {
            for (const auto &rule:program.bufferRules) {
                if (aborted) return;
                const auto cmd=post?rule.post:rule.command;
                if (cmd && rule.matches(*selected,args)) run(cmd,depth+1);
            }
        };
        if (phase!=PostOnly) check(false);
        if (phase!=Inherit) check(true);
        return;
    }
    if (source->data) {
        hash=source->data->imageHash;
        const auto first=DrawSlots::source_slot(DrawSlots::PixelViews,0);
        const auto offset=int(source->original)-first;
        if (!hash && offset>=0 && offset<128) hash=input->imageHashes[offset];
    }
    const auto &all=program.triggers;
    const auto specific=hash?all.find(hash):all.end();
    const auto &general=program.imageCommands;
    if (specific==all.end() && general.empty()) return;
    const auto exact=specific==all.end()?std::span<const Trigger>{}:std::span<const Trigger>(specific->second);
    const bool metadata=!general.empty() ||
        std::any_of(exact.begin(),exact.end(),[](const auto &t){return t.format || t.image.required;});
    if (metadata && pixel>=0 && source->original==-1 && !source->data) source=&view(id);
    // Retain the matched version through both phases, even if the first
    // callback replaces the slot or changes the pool containing it.
    const auto selected=*source;
    const auto format=metadata?checked_format(selected):0;
    const auto draw=input->arguments();

    // Both lists are sorted at compile time. Merge them without allocating a
    // per-draw list. All pre commands precede every post command for a slot.
    const auto check=[&](bool post) {
        size_t a=0,b=0;
        while (!aborted && (a<exact.size() || b<general.size())) {
            const auto &t=b==general.size() || (a<exact.size() && exact[a].priority<=general[b].priority)?
                exact[a++]:general[b++];
            if ((t.format && t.format!=format) || !t.range.matches(draw,follow_active()) ||
                !t.image.matches(selected.data.get())) continue;
            const auto cmd=post?t.post:t.command;
            if (cmd) run(cmd,depth+1);
        }
    };
    if (phase!=PostOnly) check(false);
    if (phase!=Inherit) check(true);
}
} // namespace ef::script
