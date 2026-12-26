#include "vm/machine.h"
#include "setup.h"
#include "compiler/compiler.h"
#include <algorithm>
#include <set>
#include <sstream>

namespace ef {
namespace fs = std::filesystem;
using std::string;

Scripts::Scripts() : impl(std::make_unique<script::Machine>()) {}
Scripts::~Scripts()=default;
Scripts::Scripts(Scripts &&) noexcept=default;
Scripts &Scripts::operator=(Scripts &&) noexcept=default;
ScriptSetup::ScriptSetup(const fs::path &mods)
    :root(fs::absolute(mods).parent_path()),next(std::make_unique<script::Machine>()) {
    script::Compiler(next->program).load(mods);
}
ScriptSetup::~ScriptSetup()=default;
bool ScriptSetup::needs_graphics() const {return next->program.stats.privatePasses!=0;}
void ScriptSetup::activate(Scripts &scripts) {
    next->dispatch=scripts.impl->dispatch;
    next->options=read_options(root,scripts.impl->options);
    next->initialize(root);
    next->inherit_animations(*scripts.impl);
    scripts.impl=std::move(next);
}
void Scripts::load(const fs::path &mods) {
    ScriptSetup(mods).activate(*this);
}
void Scripts::set_dispatch(Dispatch d) { impl->dispatch=std::move(d); }
const NativeOptions &Scripts::options() const {return impl->options;}
bool Scripts::uses_single_key(std::string_view key) const {
    return impl->single_key_owner(key).has_value();
}
std::optional<script::Machine::KeyClaim> script::Machine::single_key_owner(std::string_view key) const {
    auto matches=[&](const auto &binding) {
        for (std::string_view chord:binding.chords) {
            bool found=false,other=false;
            while (!chord.empty()) {
                const auto end=chord.find_first_of(" \t");
                auto token=chord.substr(0,end);
                if (token.starts_with("vk_")) token.remove_prefix(3);
                if (token==key) found=true;
                else if (!token.empty() && !token.starts_with("no_")) other=true;
                if (end==chord.npos) break;
                chord.remove_prefix(end+1);
            }
            if (found && !other) return true;
        }
        return false;
    };
    // Script keys do not respond while menus have sole control.
    if (!options.menuOnly) for (u32 i=0;i<program.keys.size();++i) {
        const auto &action=program.keys[i];
        if (matches(action.forward) || matches(action.back)) return KeyClaim{i,{}};
    }
    if (options.menu) for (u32 i=0;i<program.menus.size();++i) {
        const auto &bindings=program.menus[i].controller.bindings();
        for (u32 j=0;j<bindings.size();++j) if (matches(bindings[j])) return KeyClaim{i,j};
    }
    return {};
}
bool Scripts::reads_game_texture(u32 width,u32 height) const {
    return impl->program.computeExtents.contains((uint64_t(width)<<32)|height);
}
std::vector<fs::path> Scripts::compute_files() const {
    std::set<fs::path> files;
    for (const auto &[id,list]:impl->program.lists) {
        if (list.custom && !list.shader.empty() && (!list.core || list.textLayout) &&
            std::any_of(list.code.begin(),list.code.end(),[](const auto &i) {
                return i.op==script::Op::Dispatch || i.op==script::Op::DispatchIndirect;
            }))
            files.insert(list.shader);
    }
    return {files.begin(),files.end()};
}
void Scripts::present(const Frame &frame) { impl->present_frame(frame); }
const std::vector<OverlayItem> &Scripts::overlay() const {return impl->menu;}
bool Scripts::gamepad_menu() const {return impl->menuFocus.pointer==menu::Pointer::Gamepad;}
const std::vector<ShaderRule> &Scripts::shader_rules() const {return impl->program.patches;}
const std::vector<ShaderIssue> &Scripts::shader_issues() const {return impl->program.shaderIssues;}
const std::vector<ShaderPredicate> &Scripts::shader_predicates() const {return impl->program.predicates;}
const std::vector<ShaderPredicate> &Scripts::pipeline_predicates() const {return impl->program.pipelinePredicates;}
bool Scripts::wants_draw(const DrawArgs &draw) const {
    // An index count alone can match hundreds of unrelated scene draws.
    // Test the remaining known arguments before reading any device memory.
    const auto &p=impl->program;
    const bool scaled=impl->follow_active();
    const auto &broad=draw.vertices?p.anyVertices:p.anyCount;
    for (auto &range:broad) if (range.matches(draw,scaled)) return true;
    const auto &ranges=draw.vertices?p.vertexRanges:p.ranges;
    auto it=ranges.find(draw.vertices?draw.vertices:draw.count);
    if (it==ranges.end()) return false;
    for (auto &range:it->second) if (range.matches(draw,scaled)) return true;
    return false;
}
float Scripts::filter(u32 hash,const DrawArgs &draw,u32 format,const Data *image) const {
    if (image && !image->image) return impl->program.buffer_filter(*image,draw);
    int priority=INT_MIN;
    float index=0;
    bool matched=false;
    for (u32 id:{hash,0u}) {
        auto found=impl->program.triggers.find(id);
        if (found==impl->program.triggers.end()) continue;
        for(const auto &t:found->second) {
            if ((t.count && t.count!=draw.count) || !t.range.matches(draw,impl->follow_active()) ||
                (t.format && t.format!=format) || t.priority<priority || !t.image.matches(image)) continue;
            matched=true;
            if (t.filter) {index=*t.filter;priority=t.priority;}
        }
        if (!hash) break;
    }
    return matched && priority==INT_MIN?1.f:index;
}
float Scripts::material_filter(bool shadow) const {
    for (auto &rule:impl->program.materials) if (rule.shadow==shadow) return rule.filter;
    return -1;
}
bool Scripts::interested(u32 hash,const DrawArgs &draw) const {
    auto it=impl->program.triggers.find(hash);
    if (it==impl->program.triggers.end()) return false;
    for (auto &t:it->second) if (t.accepts(draw,impl->follow_active())) return true;
    return false;
}
std::shared_ptr<const ShaderHooks> Scripts::shader_overrides(uint64_t vertex,uint64_t pixel) const {
    const auto &program=impl->program;
    if (program.shaderOverrides.empty()) return {};
    std::shared_ptr<ShaderHooks> hooks;
    bool onlySkip=true,onlyScaled=true;
    for (bool vs:{true,false}) {
        const auto match=program.shaderOverrides.find(vs?vertex:pixel);
        if (match==program.shaderOverrides.end()) continue;
        if (!hooks) hooks=std::make_shared<ShaderHooks>();
        const auto &group=match->second;
        (vs?hooks->vertex:hooks->pixel)=group.filter;
        for (auto id:group.ids) {
            const auto &list=program.lists.at(id);
            if (list.code.empty() && !list.post) continue;
            hooks->commands.push_back({id,list.post,list.scaledOnly});
            onlyScaled=onlyScaled && list.scaledOnly;
            if (list.post || list.code.size()!=1 || list.code.front().op!=script::Op::Skip ||
                list.code.front().a) onlySkip=false;
        }
    }
    if (hooks) {
        hooks->skipOnly=onlySkip && !hooks->commands.empty();
        hooks->scaledOnly=onlyScaled && !hooks->commands.empty();
    }
    return hooks;
}
bool Scripts::follow_active() const {return impl->follow_active();}
Output Scripts::execute(const Input &draw) { return impl->execute(draw); }
const Statistics &Scripts::stats() const { return impl->program.stats; }
bool Scripts::defined(string n) const {return impl->program.names.contains(script::lower(n));}
float Scripts::value(string n) const {
    auto pos=impl->program.names.find(script::lower(n));
    return pos==impl->program.names.end()?0:impl->program.symbols[pos->second].val;
}
size_t Scripts::failure_count() const {
    size_t total=0;
    for (const auto &[_,n]:impl->program.failures) total+=n;
    return total;
}
string Scripts::unprovided() const {
    std::ostringstream s;
    for (const auto &u:impl->program.unprovided)
        s<<"Unprovided variable "<<u.name<<" first read "<<u.file<<":"<<u.line<<'\n';
    return s.str();
}
string Scripts::diagnostics(size_t limit) const {
    std::vector<std::pair<size_t,string>> notes;
    for (auto &[name,n]:impl->program.failures) notes.emplace_back(n,name);
    std::sort(notes.rbegin(),notes.rend());
    std::ostringstream s;
    for (auto &[n,name]:notes) {
        if (!limit--) break;
        s << n << " x " << name << '\n';
    }
    return s.str();
}
} // namespace ef
