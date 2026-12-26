#include "compiler.h"
#include "script/functions.h"
#include "script/material_fields.h"

namespace ef::script {
static constexpr SV kinds[]={"commandlist","customshader","resource","pool","filter","nativeskeleton","preset"};
static string qualify(SV space, SV name) {
    if (name.empty()) return {};
    SV kind;
    if (name.front()=='$') kind="$";
    else for (auto k:kinds) if (name.starts_with(k)) {kind=k;break;}
    if (kind.empty() || name.substr(kind.size()).starts_with('\\')) return string(name);
    return string(kind)+"\\"+string(space)+"\\"+string(name.substr(kind.size()));
}
struct Operator { SV token; int priority; Code code; };
constexpr Operator ops[]={
    {"||",1,Code::Or},{"&&",2,Code::And},{"===",6,Code::Identical},{"!==",6,Code::Different},
    {"==",6,Code::Eq},{"!=",6,Code::Ne},{"<=",7,Code::Le},{">=",7,Code::Ge},
    {"<<",8,Code::Shl},{">>",8,Code::Shr},{"**",11,Code::Pow},
    {"|",3,Code::Bor},{"^",4,Code::Bxor},{"&",5,Code::Band},
    {"<",7,Code::Lt},{">",7,Code::Gt},{"+",9,Code::Add},{"-",9,Code::Sub},
    {"*",10,Code::Mul},{"//",10,Code::FloorDiv},{"/",10,Code::Div},{"%",10,Code::Rem}
};

struct Compiler::Parser {
    Compiler &compiler;
    SV s;
    unsigned depth{};
    void ws() { while(!s.empty() && (s[0]==' ' || s[0]=='\t')) s.remove_prefix(1); }
    bool eat(SV text) {
        ws();
        if (!s.starts_with(text)) return false;
        s.remove_prefix(text.size());
        return true;
    }
    string name() {
        ws();
        size_t len=0;
        while (len<s.size()) {
            char c=s[len];
            if (c=='-' && len==2 && !s.substr(2).starts_with("->") &&
                (s.starts_with("vs-") || s.starts_with("ps-") || s.starts_with("cs-") || s.starts_with("gs-"))) { ++len; continue; }
            if (SV(" \t!+-*/%<>|&^=,()[]~").find(c)!=SV::npos) break;
            ++len;
        }
        if (!len) throw Fault{"expected identifier"};
        string token(s.substr(0,len)); s.remove_prefix(len);
        return token;
    }
    Id primary() {
        if (eat("(")) {
            auto v=parse(); if (!eat(")")) throw Fault{"parentheses"}; return v;
        }
        if (eat("-")) return compiler.program.expr({Code::Neg,parse(12)});
        if (eat("+")) return parse(12);
        if (eat("!")) return compiler.program.expr({Code::Not,parse(12)});
        if (eat("~")) return compiler.program.expr({Code::Inv,parse(12)});
        if (!s.empty() && ((s.front()>='0' && s.front()<='9') || s.front()=='.')) {
            float value{};
            if (s.starts_with("0x") || s.starts_with("0b")) {
                int radix=s[1]=='x'?16:2; s.remove_prefix(2);
                u32 bits;
                auto r=std::from_chars(s.data(),s.data()+s.size(),bits,radix);
                if (r.ec!=std::errc{}) throw Fault{"number"};
                value=float(bits); s.remove_prefix(r.ptr-s.data());
            } else {
                auto r=std::from_chars(s.data(),s.data()+s.size(),value);
                if (r.ec!=std::errc{}) throw Fault{"float"};
                s.remove_prefix(r.ptr-s.data());
                if (s.starts_with('f')) s.remove_prefix(1);
            }
            return compiler.program.expr({Code::Num,0,0,0,value});
        }
        bool exists=eat("@");
        const bool poolIndex=!exists && eat("#");
        string n=name();
        if (n=="proportion" && !exists && !poolIndex && eat("(")) {
            const auto source=name();
            if (!compiler.native || !source.starts_with('$') || source.size()<2 || !eat(")"))
                throw Fault{"proportion requires a native scalar variable"};
            const auto id=compiler.resolve(source);
            auto &program=compiler.program;
            if (!program.symbols[id].name.starts_with('$')) throw Fault{"local proportion source"};
            const auto reference=program.expr({Code::Value,id});
            compiler.note_read(id);
            program.proportionReads.push_back(reference);
            program.stats.features.proportionControls=true;
            return reference;
        }
        Id index=0;
        if (eat("[")) {
            index=parse();
            if (!eat("]")) throw Fault{"index"};
            if (n.starts_with("$pool")) n.erase(0,1);
            else if (n.starts_with("$\\") && n.find_last_of('\\')!=string::npos) {
                n.erase(0,1);
                auto last=n.find_last_of('\\');
                if (n.substr(last+1).starts_with("pool")) n.erase(last+1,4);
                n="pool"+n;
            }
        }
        const Id id=compiler.resolve(n);
        if (exists) return compiler.program.expr({Code::Identity,id,index});
        const bool property=poolIndex || eat("->");
        if (property || s.starts_with('(')) {
            const auto method=property?compiler.program.intern(poolIndex?"index":name()):Id(function_of(n));
            std::array<Id,5> a{};
            if (eat("(") && !eat(")")) {
                size_t i=0;
                do {
                    if (i==a.size()) throw Fault{"too many arguments"};
                    a[i++]=parse();
                } while (eat(","));
                if (!eat(")")) throw Fault{"arguments"};
            }
            compiler.program.args.push_back(a);
            return compiler.program.expr({property?Code::Query:Code::Func,id,method,Id(compiler.program.args.size()-1),float(index)});
        }
        const auto reference=compiler.program.expr({index?Code::Index:Code::Value,id,index});
        if (!index) compiler.note_read(id);
        if (!index && compiler.proportionScope &&
            compiler.proportionScope->contains(compiler.program.symbols[id].name)) {
            compiler.program.proportionReads.push_back(reference);
            compiler.program.stats.features.proportionControls=true;
        }
        return reference;
    }
    Id parse(int priority=1) {
        if (++depth>64) throw Fault{"expression depth"};
        auto left=primary();
        while(true) {
            ws();
            const Operator *op=nullptr;
            for (auto &candidate:ops) if (s.starts_with(candidate.token)) {op=&candidate;break;}
            if (!op || op->priority<priority) break;
            s.remove_prefix(op->token.size());
            auto right=parse(op->priority+(op->code==Code::Pow?0:1));
            left=compiler.program.expr({op->code,left,right});
        }
        --depth;
        return left;
    }
};

Id Compiler::resolve(const string &n) {
    if (n.empty() || n=="null") return none;
    // Shared INI helpers and native entry points must agree on the same
    // expanded draw. Native commands still require a real .efvk entry.
    if (!expandedDraw && n=="draw_type") return program.intern("source_draw_type");
    if (n.starts_with("skeleton.")) {
        if (native && n=="skeleton.pass_id") program.stats.features.posePass=true;
        else if (native && pose_field(n)) program.stats.features.poseStatus=true;
        else if (!native || (n!="skeleton.palette" && n!="skeleton.config" &&
                        n!="skeleton.current" && n!="skeleton.history" && n!="skeleton.lod" && n!="skeleton.slot"))
            throw Fault{"invalid native skeleton field"};
        program.stats.features.skeleton=true;
    }
    if (n.starts_with(materialPrefix)) {
        const auto field=SV(n).substr(materialPrefix.size());
        if (!native) throw Fault{"native material field in legacy script"};
        if (field=="main" || field=="shadow") program.stats.features.active=true;
        else if (field.starts_with(activePrefix)) {
            if (!texture_field(field) && applied_index(field.substr(activePrefix.size()))<0)
                throw Fault{"unknown active material field"};
            program.stats.features.active=true;
        } else {
            if (!texture_field(field) && parameter_index(field)<0) throw Fault{"unknown material field"};
            program.stats.features.state=true;
        }
    }
    if (auto it=locals.find(n);it!=locals.end()) return it->second;
    return program.intern(qualify(space,n));
}
Id Compiler::expression(SV text) {
    if (text.empty()) return none;
    Parser p{*this,text};
    auto id=p.parse(); p.ws();
    if (!p.s.empty()) throw Fault{"expression suffix"};
    return id;
}
Address Compiler::address(string text,bool ranges) {
    Address a;
    if (text.starts_with(materialPrefix) && !texture_field(SV(text).substr(materialPrefix.size())))
        throw Fault{"expected material texture"};
    if (auto pos=text.find("->region(");pos!=string::npos && text.back()==')') {
        auto v=split(SV(text).substr(pos+9,text.size()-pos-10));
        if (v.size()!=2) throw Fault{"region"};
        a.offset=expression(v[0]); a.length=expression(v[1]); text.resize(pos);
    }
    if (auto pos=text.find('[');pos!=string::npos && text.back()==']') {
        const auto inner=SV(text).substr(pos+1,text.size()-pos-2);
        const auto colon=inner.find(':');
        if (ranges && trim(inner)=="*") a.last=allElements;
        else if (ranges && colon!=SV::npos) {
            a.index=expression(trim(inner.substr(0,colon)));
            a.last=expression(trim(inner.substr(colon+1)));
            if (!a.index || !a.last) throw Fault{"missing range bound"};
        } else a.index=expression(inner);
        text.resize(pos);
        if (text.starts_with("$pool")) text.erase(0,1);
        else if (text.starts_with("$\\")) {
            auto k=text.find_last_of('\\');
            if (text.substr(k+1).starts_with("pool")) text.erase(k+1,4);
            text="pool"+text.substr(1);
        }
    }
    if (a.last && (a.offset || (!text.starts_with("pool") && (a.last==allElements || !range_limit(text)))))
        throw Fault{"unsupported resource range"};
    a.name=resolve(text);
    return a;
}
Instruction Compiler::indirect_command(SV key,SV value) {
    const auto fields=split(value);
    if (fields.size()!=2 || fields[0].empty() || fields[1].empty())
        throw Fault{"expected indirect buffer and byte offset"};
    const auto src=address(fields[0]);
    const auto &name=program.symbols[src.name].name;
    bool valid;
    if (src.index) valid=name.starts_with("pool") || name=="vb" || range_limit(name)>0;
    else {
        valid=name.starts_with("resource") || name=="ib" || name=="this" || slot(name,"vb",16)>=0;
        for (SV prefix:{"vs-t","ps-t","cs-t","vs-cb","ps-cb","cs-cb","cs-u"})
            if (slot(name,prefix,range_limit(prefix))>=0) valid=true;
    }
    if (!valid) throw Fault{"invalid indirect buffer"};
    const auto offset=expression(fields[1]);
    const auto op=key=="dispatchindirect"?Op::DispatchIndirect:
        key=="drawinstancedindirect"?Op::RenderIndirect:Op::DrawIndirect;
    program.indirectSources.push_back(src);
    return {op,Id(program.indirectSources.size()-1),offset};
}

Id Compiler::arguments(SV text) {
    auto parts=split(text);
    if (parts.size()>5) throw Fault{"argument count"};
    std::array<Id,5> a{};
    for (size_t i=0;i<parts.size();++i) a[i]=expression(parts[i]);
    program.args.push_back(a);
    return Id(program.args.size()-1);
}
} // namespace ef::script
