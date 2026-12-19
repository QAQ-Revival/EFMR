#pragma once
#include "uid/unity.h"
#include <windows.h>
#include <cstddef>
#include <initializer_list>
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
}
