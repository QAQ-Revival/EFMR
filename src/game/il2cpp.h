#pragma once
#include "uid/unity.h"
#include <windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iosfwd>
#include <string>

// Shared by the engine-side modules that bind IL2CPP methods by name and
// signature and call or hook their generated entries.
namespace ef::il2cpp {
using Object=void *;
using Weak=std::uint32_t;
// Il2CppTypeEnum values of the signatures accepted by find. type_get_type
// does not report byref, so `out`/`ref` value types also read ValueType.
enum Type : int { Void=1, Boolean=2, Int32=8, Float=12, String=14, ValueType=17, Class=18 };

struct Fields {
    Object (*class_get_fields)(Object,Object *){};
    const char *(*field_get_name)(Object){};
    Object (*field_get_type)(Object){};
    void (*field_static_get_value)(Object,void *){};
    Object (*class_get_field_from_name)(Object,const char *){};
    size_t (*field_get_offset)(Object){};
    bool bind(HMODULE module);
};

// Accepted types of one parameter: an int may also be an enum.
struct Param {int type,other=-1;};
inline constexpr Param integer{Int32,ValueType};
// Any integer type up to eight bytes, or an enum.
inline constexpr Param anyInteger{-2};

bool accepts(const Param &p,int type);
Object find(const uid::UnityApi &api,Object klass,const char *name,int result,std::initializer_list<Param> params,
            bool isStatic=false);
// Every method of this name as "[static ]return(params)" in Il2CppTypeEnum
// values, for the report when none has the expected signature.
std::string signatures(const uid::UnityApi &api,Object klass,const char *name);
// The generated entry of a MethodInfo, only if it lies in GameAssembly.
void *entry(Object method,HMODULE game);
// The thread that owns the visible Unity window of this process.
DWORD game_thread();
// The other methods of the method's own class that start at the same
// generated entry, such as identical bodies folded by the linker, joined
// by '|'. Empty if none, or if the class cannot be read.
std::string sharers(const uid::UnityApi &api,Object method,HMODULE game);

// A per-frame hook is reported once the witness of the code that calls it
// reached this count without one call.
inline constexpr uint64_t quietLimit=3600;
constexpr bool never_called(uint64_t calls,uint64_t witness) {return !calls && witness>=quietLimit;}

// Calls of one hooked entry. A game update can inline the method into its
// callers or stop using it: the hook then stays installed but never runs.
struct Probe {
    // "Class.Method", for the log.
    const char *name;
    std::atomic<uint64_t> calls{};
    // Set once the detour is enabled on this method's own entry.
    std::atomic<bool> hooked{};
    // Render thread only.
    bool reported{};
    explicit Probe(const char *method):name(method) {}
    // First statement of the detour.
    void hit() noexcept {calls.fetch_add(1,std::memory_order_relaxed);}
    uint64_t count() const noexcept {return calls.load(std::memory_order_relaxed);}
    // True once, when a hooked per-frame entry was never called although
    // its witness reached the limit.
    bool quiet(uint64_t witness) {
        if (reported || !hooked.load(std::memory_order_acquire) || !never_called(count(),witness)) return false;
        return reported=true;
    }
};
// Logs a hooked per-frame entry once, if it is quiet. `unit` names what
// the witness counts.
void report_quiet(std::ostream &log,const char *module,Probe &probe,uint64_t witness,const char *unit);
}
