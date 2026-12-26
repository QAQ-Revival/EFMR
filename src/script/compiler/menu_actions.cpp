#include "compiler.h"
#include "script/functions.h"

namespace ef::script {
namespace {
struct MenuGraph {
    const Program &program;
    std::unordered_set<Id> visiting,checked;
    bool variable(Id id) const {
        const auto &n=program.symbols[id].name;
        return n.starts_with('$') || n.starts_with('#');
    }
    bool scalar(Id id,unsigned depth=0) const {
        if (!id || depth>128) return false;
        const auto &e=program.exprs[id];
        switch (e.op) {
        case Code::Num:return std::isfinite(e.value);
        case Code::Value: {
            const auto &n=program.symbols[e.a].name;
            return variable(e.a) || n=="time" || n=="cursor_x" || n=="cursor_y" || n=="false";
        }
        case Code::Index: case Code::Identity: case Code::Query:return false;
        case Code::Neg: case Code::Not: case Code::Inv:return scalar(e.a,depth+1);
        case Code::Func: {
            if (!pure_function(e)) return false;
            for (auto arg:program.args[e.c]) if (arg && !scalar(arg,depth+1)) return false;
            return true;
        }
        default:return scalar(e.a,depth+1) && scalar(e.b,depth+1);
        }
    }
    void visit(Id id) {
        if (checked.contains(id)) return;
        if (visiting.size()>=128 || !visiting.insert(id).second) throw Fault{"recursive menu command"};
        auto list=program.lists.find(id);
        if (list==program.lists.end() || !list->second.nativeCommand) throw Fault{"missing or ambiguous menu command"};
        if (list->second.post) visit(list->second.post);
        for (auto i:list->second.code) {
            switch (i.op) {
            case Op::Set:
                // The VM's expression zero is the default initializer for
                // a bare local declaration. Missing global values stay invalid.
                if (!i.b && program.symbols[i.a].name.starts_with('#')) break;
                if (!variable(i.a) || !scalar(i.b)) throw Fault{"non-scalar menu assignment"};
                break;
            case Op::Branch:
                if (i.c || !scalar(i.a)) throw Fault{"non-scalar menu condition"};
                break;
            case Op::Jump:break;
            case Op::Call:visit(i.a);break;
            default:throw Fault{"unsupported menu command"};
            }
        }
        visiting.erase(id);
        checked.insert(id);
    }
};
}

// Called after compiling every entry of just this package. References to
// another package cannot be satisfied by whichever script happened to load first.
void Compiler::check_menu_commands() const {
    std::unordered_set<Id> published;
    for (const auto &panel:program.menus) for (auto id:panel.outputs) if (id) {
        const auto &s=program.symbols[id];
        if (!s.name.starts_with('$') || s.persist || !published.insert(id).second)
            throw Fault{"menu state needs a distinct nonpersistent variable"};
    }
    for (const auto &clock:program.animationClocks) for (auto id:{clock.seconds,clock.frame,clock.active}) if (id) {
        const auto &s=program.symbols[id];
        if (!s.name.starts_with('$') || s.persist || !published.insert(id).second)
            throw Fault{"animation needs a distinct nonpersistent variable"};
    }
    MenuGraph graph{program};
    for (auto id:program.menuCommands) graph.visit(id);
}
}
