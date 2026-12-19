#include "compiler.h"
#include "post_flow.h"
#include "target.h"
#include <algorithm>

namespace ef::script {
static bool implicit_copy(SV dst,SV src) {
    // Unqualified assignments follow the same ownership rules as the
    // D3D command lists: fetch into private storage, bind it by reference.
    if (src.empty() || src=="null") return false;
    if (dst.starts_with("resource") || dst.starts_with("pool")) return true;
    if (src.starts_with("resource") || dst=="o0" || dst=="o1") return false;
    auto category=[](SV name) {
        if (name.starts_with("vb")) return SV("vb");
        if (name.size()>3 && name[2]=='-') {
            if (name.substr(3).starts_with("cb")) return SV("cb");
            if (name[3]=='t') return SV("srv");
            if (name[3]=='u') return SV("uav");
        }
        return name;
    };
    const auto type=category(dst);
    if (type=="srv" && (src=="iniparams" || src=="cursor_mask" || src=="cursor_color")) return false;
    return type!=category(src);
}

void Compiler::compile(Id id,const Section &section,const fs::path &dir,bool after) {
    auto &list=program.lists[id];
    auto &code=list.code;
    const auto first=code.size();
    list.custom=section.name.starts_with("customshader");
    if (!after) locals.clear();
    if (!after && list.custom) graphics_pass(list,section,dir);
    struct Block { size_t test; std::vector<size_t> ends; };
    std::vector<Block> blocks;
    auto bad=[&](string why) {
        ++program.stats.invalid;
        ++program.failures["syntax "+why];
        code.push_back({Op::Invalid,program.intern(why)});
    };
    for (size_t at=0;at<section.lines.size();++at) {
        const auto &raw=section.lines[at];
        if (at<section.numbers.size()) sourceLine=section.numbers[at];
        string line=lower(raw);
        const bool postLine=take(line,"post ");
        const bool preLine=take(line,"pre ");
        const auto phase=preLine || postLine?Together:after?PostOnly:Inherit;
        if (postLine!=after && !line.starts_with("if ") && !line.starts_with("elif ") &&
            !line.starts_with("else") && line!="endif") {
            if (phase!=PostOnly) continue;
            const auto [key,value]=pair_of(line);
            if (key!="checktextureoverride" && !(key=="run" && value.starts_with("commandlist")) &&
                !(key=="handling" && value=="abort")) continue;
        }
        try {
            if (take(line,"if ")) {
                blocks.push_back({code.size(),{}});
                auto condition=expression(line);
                code.push_back({Op::Branch,condition});
                continue;
            }
            if (line=="else" || line.starts_with("else if ") || line.starts_with("elif ")) {
                if (blocks.empty()) throw Fault{"unpaired else"};
                auto &b=blocks.back();
                if (b.test>=code.size()) throw Fault{"invalid branch"};
                b.ends.push_back(code.size());
                code.push_back({Op::Jump});
                code[b.test].b=Id(code.size());
                if (line=="else") b.test=SIZE_MAX;
                else {
                    if (!take(line,"else if ")) take(line,"elif ");
                    b.test=code.size();
                    code.push_back({Op::Branch,expression(line)});
                }
                continue;
            }
            if (line=="endif") {
                if (blocks.empty()) throw Fault{"unpaired endif"};
                auto &b=blocks.back();
                if (b.test<code.size()) code[b.test].b=Id(code.size());
                for (auto pos:b.ends) code[pos].a=Id(code.size());
                blocks.pop_back();
                continue;
            }
            auto [key,value]=pair_of(line);
            if (key=="hash" || key.starts_with("match_") || key=="filter_index" ||
                key=="allow_duplicate_hash" || key=="priority" || key=="condition" ||
                (key=="only_when" && section.name.starts_with("shaderoverride"))) continue;
            if (native && (key=="palette.layout" || key=="palette.draw")) {
                if (section.name!="present" && !section.name.starts_with("commandlist"))
                    throw Fault{"expected palette in Present or a command list"};
                code.push_back(palette_command(key=="palette.draw",pair_of(raw).second,dir));
            } else if (native && key=="drawindexed.translucent") {
                if (!section.name.starts_with("textureoverride") && !section.name.starts_with("commandlist") &&
                    !section.name.starts_with("shaderoverride")) throw Fault{"translucent draw outside a draw list"};
                code.push_back(translucent_draw(value));
            } else if (native && (key=="height" || key=="head")) {
                code.push_back(load_proportions(key=="head",value));
            } else if (native && (key=="follow" || key=="follow_anchor")) {
                if (section.name=="present" || section.name=="constants" || section.name.starts_with("key"))
                    throw Fault{"follow outside a draw"};
                code.push_back(load_follow(key=="follow_anchor",value));
            } else if (native && (key=="shape" || key=="shape.sparse" || key=="shape.quantized")) {
                code.push_back(load_shape(value,key));
            } else if (native && (key=="skeleton.lookup" || key=="skeleton.route")) {
                if (section.name=="present" || section.name=="constants" || section.name.starts_with("key") ||
                    (key=="skeleton.route" && after)) throw Fault{"identity query outside a draw"};
                code.push_back(identity_query(value,key=="skeleton.route"));
            } else if (native && key=="skeleton.require") {
                auto fields=split(value);
                if (section.name=="present" || section.name=="constants" || section.name=="key" ||
                    fields.empty() || fields.size()>2 || fields.front().empty() || fields.back().empty())
                    throw Fault{"invalid pose dependency"};
                code.push_back({Op::RequirePose,expression(fields[0]),fields.size()==2?expression(fields[1]):none});
                program.stats.features.poseDependencies=true;
            } else if (native && (key=="skeleton" || key=="skeleton.observe")) {
                if (section.name=="present" || section.name=="constants" || section.name=="key")
                    throw Fault{"skeleton outside a draw"};
                auto op=import_skeleton(value);
                if (key=="skeleton.observe")
                    program.imports.at(op.a).observe=program.stats.features.poseStatus=true;
                code.push_back(op);
            } else if (native && (key=="material" || key.starts_with("material."))) {
                if (section.name=="present" || section.name=="constants" || section.name=="key")
                    throw Fault{"material outside a draw"};
                code.push_back(material_command(key,std::move(value)));
            } else if (key=="run") {
                code.push_back({Op::Call,resolve(value),0,value.starts_with("commandlist")?phase:Inherit});
            } else if (key=="preset" || key=="exclude_preset") {
                if (value.empty()) throw Fault{"missing preset"};
                if (!value.starts_with("preset")) value="preset"+value;
                code.push_back({Op::Preset,resolve(value),u32(key=="exclude_preset")});
            } else if (key=="handling" && value=="abort") {
                code.push_back({Op::Abort});
            } else if (key=="reset_per_frame_limits") {
                if (!value.starts_with("resource") && !value.starts_with("customshader"))
                    throw Fault{"invalid reset target"};
                code.push_back({Op::ResetLimit,resolve(value)});
            } else if (key=="handling" && value=="skip") {
                // Annotate just the validated command in this file. Other
                // Mods using the same geometry keep their own behaviour.
                const auto found=uidSkips.find(&raw);
                code.push_back({Op::Skip,found==uidSkips.end()?0u:found->second});
            }
            else if ((key=="draw" || key=="drawinstanced") && value=="from_caller") code.push_back({Op::Caller});
            else if (key=="draw" && value=="auto") code.push_back({Op::AutoVertices});
            else if (key=="drawindexed" || key=="drawindexedinstanced" || key=="dispatch") {
                const auto op=key=="dispatch"?Op::Dispatch:key=="drawindexed"?Op::Draw:Op::Instanced;
                if (value=="auto" && op!=Op::Dispatch) {
                    code.push_back({op==Op::Instanced?Op::AutoInstanced:Op::AutoIndexed});
                } else {
                    if (value=="from_caller" && op!=Op::Dispatch)
                        value=op==Op::Instanced?"index_count,instance_count,first_index,first_vertex,first_instance":
                            "index_count,first_index,first_vertex";
                    code.push_back({op,arguments(value)});
                }
            } else if (key=="drawindexedinstancedindirect" || key=="drawinstancedindirect" || key=="dispatchindirect") {
                code.push_back(indirect_command(key,value));
            } else if (key=="checktextureoverride") {
                auto a=address(value,true);
                const auto &name=program.symbols[a.name].name;
                if (name.starts_with("pool") && !a.index && !a.last) throw Fault{"missing pool element"};
                if (a.last) {
                    if (!range_limit(name) && !name.starts_with("pool"))
                        throw Fault{"unsupported texture check range"};
                    program.textureChecks.push_back(a);
                    code.push_back({Op::CheckRange,Id(program.textureChecks.size()-1),0,phase});
                } else code.push_back({Op::Check,a.name,a.index,phase});
            } else if (key=="store") {
                auto p=split(value);
                if (p.size()!=3) throw Fault{"store"};
                code.push_back({Op::Store,resolve(p[0]),resolve(p[1]),expression(p[2])});
            } else if (key=="clear") {
                code.push_back(clear_command(std::move(value),section.name=="present"));
            } else if (key.starts_with("commandlist") || (key.starts_with("pool") && key.find('[')==string::npos)) {
                if (!take(value,"ref ")) take(value,"reference ");
                code.push_back({Op::Alias,resolve(key),resolve(value)});
            } else if (key.starts_with("vb") && key.find("->elementformat(")!=string::npos) {
                if (key.starts_with("vb2->elementformat(blendindices") && value.ends_with("r16g16b16a16_uint"))
                    code.push_back({Op::Wide});
                else bad("element format");
            } else if (key=="max_executions_per_frame" && list.custom) {
                const int count=number(value);
                if (count<0) throw Fault{"invalid shader execution limit"};
                list.executions.maximum=u32(count);
            } else if (key=="cs") {
                if (value=="null") continue;
                auto file=pair_of(raw).second;
                list.shader=asset(root,dir,file);
                list.core=inside(root/"Core"/"EFMI"/"Shaders",list.shader);
                list.kernel=list.core?core_kernel(list.shader):CoreKernel::Unknown;
                list.textLayout=list.core && lower(utf(list.shader.filename()))=="textprinter.hlsl";
            } else if (key=="gs" && value!="null" && list.custom) {
                auto shader=asset(root,dir,pair_of(raw).second);
                list.textDraw=inside(root/"Core"/"EFMI"/"Shaders",shader) && lower(utf(shader.filename()))=="textprinter.hlsl";
            } else if (key=="draw" || key=="drawinstanced") {
                code.push_back({Op::Render,arguments(value),u32(key=="drawinstanced")});
            } else if (key.starts_with('$') || key.starts_with("local ") || key.starts_with("global ") ||
                       key.starts_with("persist ") || param_index(key)>=0) {
                const bool local=take(key,"local ");
                const bool global=take(key,"global ");
                // Older backends see an ordinary, zero-initialised variable.
                // Only this declaration in a legacy [Constants] opts in.
                const bool passId=!native && !local && global && section.name=="constants" &&
                    key=="$efvk_pass_id" && (value=="0" || value=="0.0");
                bool keep=take(key,"persist ");
                take(key,"locked ");
                if (local) locals[key]=program.intern("#"+std::to_string(id)+key);
                auto dst=address(key,true);
                if (dst.last && dst.last!=allElements) throw Fault{"variable pool range"};
                if (passId) program.symbols[dst.name].passId=program.stats.features.posePass=true;
                if (keep) program.symbols[dst.name].persist=true;
                const auto op=dst.last?Op::FillPool:dst.index?Op::SetPool:Op::Set;
                const bool initial=op==Op::Set && global && section.name=="constants" && !after;
                code.push_back({op,dst.name,expression(value),initial?1u:dst.index});
            } else if (key.starts_with("resource") || key.starts_with("pool") || key.starts_with("vb") ||
                       key=="ib" || key=="this" || key.starts_with("ps-") || key.starts_with("vs-") ||
                       key.starts_with("cs-") || key.starts_with("gs-t") || key.starts_with("o[") || slot(key,"o",8)>=0 || key=="od") {
                if (list.custom && value!="null" && (slot(key,"o",8)>=0 || key=="od") &&
                    list.graphics && list.graphics->redirected) {
                    auto operand=target_operand(value);
                    if (operand.route==TargetRoute::BackBuffer) {
                        code.push_back({Op::BindBackBuffer});
                        continue;
                    }
                    if (operand.route!=TargetRoute::Resource) continue; // rejected at the invocation boundary
                    value="ref "+value;
                }
                bool unlessNull=take(value,"unless_null ");
                bool copy=take(value,"copy ");
                const bool description=take(value,"copy_desc ");
                const bool reference=take(value,"ref ") || take(value,"reference ");
                unlessNull=take(value,"unless_null ") || unlessNull;
                if (value.ends_with(" unless_null")) {value.resize(value.size()-12);unlessNull=true;}
                auto dst=address(key,true),src=address(value,true);
                const bool pool=key.starts_with("pool");
                if (dst.last || src.last) {
                    const bool otherPool=value.starts_with("pool");
                    if (!dst.last || src.last==allElements || src.offset ||
                        (dst.last==allElements && src.last) ||
                        (pool && dst.last!=allElements && !src.last) ||
                        (!pool && (src.last?!otherPool:src.name && !value.starts_with("resource"))))
                        throw Fault{"invalid resource range pair"};
                    if (!description && !reference && pool) copy=true;
                } else if (!copy && !description && !reference) copy=implicit_copy(key,value);
                program.transfers.push_back({dst,src,copy,description,unlessNull});
                code.push_back({Op::Bind,Id(program.transfers.size()-1)});
            } else if (list.custom && (key=="vs" || key=="ps" || key=="hs" || key=="ds" || key=="gs" ||
                                       graphics_state(key))) continue;
            else if (!key.empty()) bad("unsupported "+key.substr(0,50));
        } catch (const Fault &e) {
            if (!blocks.empty() && blocks.back().test==code.size()) {
                code.push_back({Op::Branch,0});
                code.back().c=program.intern(e.what);
            } else bad(e.what+" in "+line.substr(0,80));
        }
    }
    if (!blocks.empty()) { code.resize(first); bad("unterminated condition"); }
    if (after) prune_post_branches(code,first);
    program.stats.actions+=code.size()-first;
}
} // namespace ef::script
