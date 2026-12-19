#include "il2cpp.h"
#include <cstring>
#include <cwchar>
#include <ostream>

namespace ef::il2cpp {
bool Fields::bind(HMODULE module) {
#define RESOLVE(name) name=reinterpret_cast<decltype(name)>(GetProcAddress(module,"il2cpp_" #name)); if (!name) return false
    RESOLVE(class_get_fields);
    RESOLVE(field_get_name);
    RESOLVE(field_get_type);
    RESOLVE(field_static_get_value);
    RESOLVE(class_get_field_from_name);
    RESOLVE(field_get_offset);
#undef RESOLVE
    return true;
}

bool accepts(const Param &p,int type) {
    if (p.type==anyInteger.type) return (type>=4 && type<=11) || type==ValueType;
    return type==p.type || type==p.other;
}

Object find(const uid::UnityApi &api,Object klass,const char *name,int result,std::initializer_list<Param> params,
            bool isStatic) {
    for (;klass;klass=api.class_get_parent(klass)) {
        Object iter{};
        while (auto method=api.class_get_methods(klass,&iter)) {
            if (std::strcmp(api.method_get_name(method),name) || api.method_get_param_count(method)!=params.size())
                continue;
            uint32_t implFlags{};
            if (bool(api.method_get_flags(method,&implFlags)&0x10)!=isStatic) continue;
            if (api.type_get_type(api.method_get_return_type(method))!=result) continue;
            uint32_t i=0;
            bool same=true;
            for (const auto &p:params) same=same && accepts(p,api.type_get_type(api.method_get_param(method,i++)));
            if (same) return method;
        }
    }
    return nullptr;
}

std::string signatures(const uid::UnityApi &api,Object klass,const char *name) {
    std::string out;
    for (;klass;klass=api.class_get_parent(klass)) {
        Object iter{};
        while (auto method=api.class_get_methods(klass,&iter)) {
            if (std::strcmp(api.method_get_name(method),name)) continue;
            uint32_t implFlags{};
            if (!out.empty()) out+=';';
            if (api.method_get_flags(method,&implFlags)&0x10) out+="static ";
            out+=std::to_string(api.type_get_type(api.method_get_return_type(method)))+'(';
            const auto count=api.method_get_param_count(method);
            for (uint32_t i=0;i<count;++i)
                out+=(i?",":"")+std::to_string(api.type_get_type(api.method_get_param(method,i)));
            out+=')';
        }
    }
    return out.empty()?"no method":out;
}

// IL2CPP MethodInfo starts with the generated method entry.
void *entry(Object method,HMODULE game) {
    if (!method) return nullptr;
    void *address{};
    std::memcpy(&address,method,sizeof(address));
    HMODULE owner{};
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,static_cast<LPCWSTR>(address),&owner) || owner!=game)
        return nullptr;
    return address;
}

DWORD game_thread() {
    struct Search {DWORD process,thread;} search{GetCurrentProcessId(),0};
    EnumWindows([](HWND window,LPARAM param)->BOOL {
        auto &found=*reinterpret_cast<Search *>(param);
        DWORD process{};
        const auto thread=GetWindowThreadProcessId(window,&process);
        wchar_t name[32]{};
        if (process!=found.process || !IsWindowVisible(window) || !GetClassNameW(window,name,32) ||
            std::wcscmp(name,L"UnityWndClass")) return TRUE;
        found.thread=thread;
        return FALSE;
    },reinterpret_cast<LPARAM>(&search));
    return search.thread;
}

// Reads only the declaring class, whose methods the lookup already set up.
std::string sharers(const uid::UnityApi &api,Object method,HMODULE game) {
    std::string out;
    const auto owner=reinterpret_cast<Object (*)(Object)>(GetProcAddress(game,"il2cpp_method_get_class"));
    if (!method || !owner) return out;
    void *address{};
    std::memcpy(&address,method,sizeof(address));
    const auto klass=owner(method);
    if (!address || !klass) return out;
    Object iter{};
    while (auto other=api.class_get_methods(klass,&iter)) {
        void *at{};
        std::memcpy(&at,other,sizeof(at));
        if (other==method || at!=address) continue;
        const auto name=api.method_get_name(other);
        if (!out.empty()) out+='|';
        out+=name?name:"?";
    }
    return out;
}

void report_quiet(std::ostream &log,const char *module,Probe &probe,uint64_t witness,const char *unit) {
    if (probe.quiet(witness)) log<<module<<" hook never called: "<<probe.name<<" after "<<witness<<' '<<unit<<std::endl;
}
}
