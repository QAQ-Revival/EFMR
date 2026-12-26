#include "compiler.h"
#include "uid/legacy.h"
#include <algorithm>
#include <cstdlib>

namespace ef::script {
static bool command_section(SV name) {
    return name.starts_with("commandlist") || name.starts_with("customshader") ||
        name=="present" || name=="constants" || name.starts_with("textureoverride");
}

static bool has_post(const Section &s) {
    return std::any_of(s.lines.begin(),s.lines.end(),[](const auto &l) {
        const auto line=lower(l);
        if (line.starts_with("post ")) return true;
        if (!line.starts_with("handling")) return false;
        const auto [key,value]=pair_of(line);
        return key=="handling" && value=="abort";
    });
}

void Compiler::load_resource(const Section &s,const fs::path &dir) {
    const auto id=resolve(s.name);
    auto &d=program.declarations[id];
    for (auto &line:s.lines) {
        auto [k,raw]=pair_of(line);
        auto v=lower(raw);
        try {
            if (k=="filename") d.path=asset(root,dir,raw);
            else if (k=="format") {take(v,"dxgi_format_");d.fmt=v;d.viewFormat=format_code(v);}
            else if (k=="type") {
                d.image=v.find("texture")!=string::npos;
                d.texture2D=v=="texture2d";
                d.volume=v=="texture3d" || v=="rwtexture3d";
                d.structured=v.find("structured")!=string::npos;
            }
            else if (k=="msaa" || k=="msaa_quality") d.multisample|=number(v)!=(k=="msaa"?1:0);
            else if (k=="data") d.initial=raw;
            else if (k=="array") d.array=expression(v);
            else if (k=="stride") d.stride=expression(v);
            else if (k=="width") d.width=expression(v);
            else if (k=="height") d.height=expression(v);
            else if (k=="mips") d.mips=expression(v);
            else if (k=="width_multiply") d.widthMultiplier=expression(v);
            else if (k=="height_multiply") d.heightMultiplier=expression(v);
            else if (k=="max_copies_per_frame") {
                const int count=number(v);
                if (count<0) throw Fault{"invalid resource copy limit"};
                if (count) program.copyLimits[id].maximum=u32(count);
                else program.copyLimits.erase(id);
            }
        } catch (const Fault &) { ++program.stats.invalid; }
    }
}

void Compiler::load_pool(const Section &s) {
    const auto id=resolve(s.name);
    auto &p=program.pools[id];
    for (auto &line:s.lines) {
        auto [k,v]=pair_of(lower(line));
        if (k=="pool_index_type") p.mode=v=="spatial"?Pool::Spatial:v=="fifo"?Pool::Fifo:Pool::Ring;
        else if (k=="pool_size") p.sizeExpr=expression(v);
        else if (k=="pool_spatial_radius") p.radiusExpr=expression(v);
        else if (k=="pool_expiration_timeout_frames") p.expireExpr=expression(v);
        else if (k=="pool_expiration_refresh_on_read") p.refreshExpr=expression(v);
        else if (k=="pool_expiration_reset_elements") p.resetExpr=expression(v);
        else if (k=="pool_allocate_slot_on_missing") p.allocateExpr=expression(v);
        else if (k=="pool_variable_default_value") p.initialExpr=expression(v);
        else if (k=="format") {take(v,"dxgi_format_");program.declarations[id].fmt=v;}
        else if (k=="array") program.declarations[id].array=expression(v);
    }
    // A declared pool defaults to one slot. Undeclared legacy variable
    // pools remain sparse and accept arbitrary indices.
    if (!p.sizeExpr) p.sizeExpr=program.expr({Code::Num,0,0,0,1.f});
}

void Compiler::load_override(const Section &s,Id key,const fs::path &dir) {
    u32 hash=0;
    bool explicitHash=false;
    bool buffer=false;
    DrawTest bytes,stride;
    Trigger t{key};
    t.native=native;
    auto invalid=[&](const string &k) {
        ++program.stats.invalid;
        ++program.failures["invalid "+k+" in "+s.name];
    };
    for (auto &l:s.lines) {
        auto [k,v]=pair_of(lower(l));
        if (k=="hash") {
            explicitHash=true;
            if (v.size()!=8 || std::from_chars(v.data(),v.data()+v.size(),hash,16).ptr!=v.data()+v.size()) hash=0;
        } else if (auto *test=t.range.field(k)) {
            if (!test->parse(v,test==&t.range.base)) {
                // A malformed guard must not turn a narrow match into an
                // unrestricted skip for every instance of the same mesh.
                return invalid(k);
            }
        } else if (native && k=="condition" && v=="follow_scale") {
            t.range.scaledOnly=true;
            program.stats.features.followScale=true;
        } else if (k=="match_priority") t.priority=number(v,0);
        else if (k=="match_format") {
            take(v,"dxgi_format_");
            t.format=format_code(v);
            if (!t.format) return invalid(k);
        } else if (k=="match_type") {
            take(v,"d3d11_resource_dimension_");
            if (v=="buffer") buffer=true;
            else if (v=="texture2d") t.image.required=true;
            else return invalid(k);
        } else if (k=="match_byte_width" || k=="match_stride") {
            auto &rule=k=="match_byte_width"?bytes:stride;
            if (!rule.parse(v,false)) return invalid(k);
            buffer=true;
        } else if (k=="match_width" || k=="match_height" || k=="match_mips") {
            auto &test=k=="match_width"?t.image.width:k=="match_height"?t.image.height:t.image.mips;
            if (!test.parse(v,false)) return invalid(k);
            t.image.required=true;
        } else if (k.starts_with("match_")) return invalid(k);
        else if (k=="filter_index") t.filter=std::strtof(v.c_str(),nullptr);
        else if ((k=="handling" && v=="skip") || (native &&
                 (k=="skeleton.observe" || k=="skeleton.lookup" || k=="skeleton.route"))) t.indexRule=true;
        else if (k=="commandlist\\efmiv1\\callback_component_drawcustom") ++program.stats.callbacks;
    }
    if (buffer && (explicitHash || t.format || t.image.required)) return invalid("mixed buffer selector");
    if (!buffer && !hash && ((!t.format && !t.image.required) || explicitHash)) return;
    ++program.stats.overrides;
    if (!buffer && t.range.indices.op!=DrawTest::Any) {
        ++program.stats.selectors;
        t.indexRule=true;
        if (t.range.indices.op==DrawTest::Equal) t.count=t.range.indices.value;
    }
    if (hash && !t.image.required && t.range.vertices.op!=DrawTest::Any && t.range.indices.matches(0) &&
        !(t.range.vertices.op==DrawTest::Equal && !t.range.vertices.value)) {
        ++program.stats.vertexSelectors;
        t.vertexRule=true;
        auto &options=t.range.vertices.op==DrawTest::Equal?
            program.vertexRanges[t.range.vertices.value]:program.anyVertices;
        if (std::find(options.begin(),options.end(),t.range)==options.end()) options.push_back(t.range);
    }
    if (!hash || t.image.required || !t.range.vertices.matches(0) ||
        (t.format && t.format!=57 && t.format!=42)) t.indexRule=false;
    // Follow-only exact IB selectors can bypass index hashing while all owners
    // are at native scale. Retain independent ranges for other users of this count.
    if (t.range.scaledOnly && (!t.indexRule || !t.count || t.vertexRule || t.filter || t.format))
        return invalid("follow_scale selector");
    if (t.indexRule) {
        auto &options=t.count?program.ranges[t.count]:program.anyCount;
        if (std::find(options.begin(),options.end(),t.range)==options.end()) options.push_back(t.range);
    }
    compile(key,s,dir);
    if (has_post(s)) {
        t.post=program.intern("#drawpost"+std::to_string(program.stats.sections));
        compile(t.post,s,dir,true);
        program.lists.at(key).post=t.post;
    }
    if (buffer) {
        program.bufferRules.push_back({key,t.post,t.priority,t.range,bytes,stride,t.filter});
        if (t.post || !program.lists.at(key).code.empty()) program.bufferCommands=true;
    } else program.triggers[hash].push_back(t);
}

void Compiler::load_file(const File &f) {
    ++program.stats.files;
    sourceFile=u32(program.sources.size());
    program.sources.push_back({f.path,f.parts});
    const bool mod=lower(f.path.substr(0,f.path.find_first_of("\\/")))==modsFolder;
    const auto firstExpression=program.exprs.size(),firstAnimation=program.animations.size();
    sourceLine=0;
    space=f.ns;
    native=f.native;
    expandedDraw=native || f.nativePackage;
    if (native) ++program.stats.nativeEntries;
    const auto uidPlan=uid::classify_legacy(f);
    if (uidPlan.status==uid::LegacyStatus::Conflict) ++program.stats.uidConflicts;
    if (uidPlan.status==uid::LegacyStatus::Verified) {
        ++program.stats.uidLegacy;
        locals.clear();
        program.legacyUidFlags.emplace_back(resolve("$hideuid"),unsigned(uid::LegacyField::Menu));
        program.legacyUidFlags.emplace_back(resolve("$hideuid1"),unsigned(uid::LegacyField::Card));
        for (const auto &skip:uidPlan.skips)
            uidSkips.emplace(&f.sections[skip.section].lines[skip.line],unsigned(skip.field));
    }
    const auto firstPredicate=program.predicates.size();
    load_shader_rules(f);
    for (const auto &s:f.sections) {
        ++program.stats.sections;
        sourceLine=s.numbers.empty()?0:s.numbers.front();
        locals.clear();
        proportionScope=nullptr;
        if (f.proportionSections) {
            auto found=f.proportionSections->find(s.name);
            if (found!=f.proportionSections->end()) proportionScope=&found->second;
        }
        if (native && s.name.starts_with("nativeskeleton")) {load_skeleton(s);continue;}
        if (native && s.name.starts_with("nativemenu")) {load_menu(f,s);continue;}
        if (native && s.name.starts_with("nativeanimation")) {
            if (mod || modsFolder.empty()) load_animation(f,s);
            continue;
        }
        if (s.name.starts_with("resource")) { load_resource(s,f.dir); continue; }
        if (s.name.starts_with("pool")) { load_pool(s); continue; }
        const auto key=program.intern("#section"+std::to_string(program.stats.sections));
        if (s.name.starts_with("key") || s.name.starts_with("preset")) { load_key(s,key,f.dir); continue; }
        if (s.name.starts_with("shaderoverride")) {load_shader_override(s,key,f.dir);continue;}
        if (!command_section(s.name)) continue;
        if (s.name=="present" || s.name=="constants") {
            compile(key,s,f.dir);
            (s.name=="constants"?program.constants:program.present).push_back(key);
            if (has_post(s)) {
                auto id=program.intern("#post"+std::to_string(program.stats.sections));
                compile(id,s,f.dir,true);
                program.lists.at(key).post=id;
            }
        } else if (s.name.starts_with("textureoverride")) {
            load_override(s,key,f.dir);
        } else {
            const auto id=resolve(s.name);
            const bool unique=native && s.name.starts_with("commandlist") && !program.lists.contains(id);
            compile(id,s,f.dir);
            program.lists.at(id).nativeCommand=unique;
            if (s.name.starts_with("customshader")) {
                ++program.stats.shaders;
                // Both phases run inside this invocation. Appending the
                // post phase keeps the shader, local values and nested calls
                // in scope until all explicit restores have completed.
                if (has_post(s)) {
                    compile(id,s,f.dir,true);
                    program.lists.at(id).inlinePost=true;
                }
            } else if (has_post(s)) {
                auto &post=program.lists.at(id).post;
                if (!post) post=program.intern("#commandpost"+std::to_string(id));
                compile(post,s,f.dir,true);
                program.lists.at(post).nativeCommand=unique;
            }
        }
    }
    uidSkips.clear();
    proportionScope=nullptr;
    const bool owned=program.stats.nativeTranslucency;
    init_translucency(f);
    if (mod && firstAnimation==program.animations.size()) script_clock(f,firstExpression);
    if (!owned && program.stats.nativeTranslucency) {
        // The verified translucency program already routes its material
        // selectors on participant draws. Do not schedule its bookkeeping
        // on every unrelated mesh using a similar sample sequence.
        for (auto i=firstPredicate;i<program.predicates.size();++i) {
            auto &p=program.predicates[i];
            p.materialScope=p.signature || p.factor || !p.samples.empty();
        }
    }
}
} // namespace ef::script
