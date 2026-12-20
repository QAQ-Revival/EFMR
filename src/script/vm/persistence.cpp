#include "machine.h"
#include <algorithm>
#include <fstream>
#include <sstream>
#include <windows.h>

namespace ef {
namespace fs = std::filesystem;

bool script::Machine::LegacyValues::current(const fs::path &file) const {
    return version && file_version(file)==version;
}

fs::path script::Machine::legacy_file(const fs::path &root) const {
    return program.userConfig.empty()?root/"d3dx_user.ini":program.userConfig;
}

// The shared legacy file can be many megabytes. Parse only declared
// persistent variables, retaining file order and the last assignment.
std::optional<script::Machine::LegacyValues> script::Machine::preload_legacy(const fs::path &root) const {
    const auto file=legacy_file(root);
    LegacyValues out;
    out.version=file_version(file);
    if (!out.version) return {};
    std::ifstream input(file);
    for (string line;std::getline(input,line);) {
        auto [key,value]=pair_of(line);
        auto it=program.names.find(key);
        if (it==program.names.end() || !program.symbols[it->second].persist) continue;
        float num;
        if (std::from_chars(value.data(),value.data()+value.size(),num).ec==std::errc{} && std::isfinite(num))
            out.values.emplace_back(it->second,num);
    }
    if (!input.eof() || !out.current(file)) return {};
    return out;
}

void script::Machine::initialize(const fs::path &root,const LegacyValues *legacy) {
    // A secondary menu alias must not disable the user's HUD shortcut.
    // Rebuilt from the original bindings on each load, including F10.
    if (!options.hudKey.empty() && options.hudKey!=options.reloadKey)
        for (auto &panel:program.menus) panel.controller.release_toggle_alias(options.hudKey);
    // EFMI Core duplicates the native temporary toggle. Only retire that
    // exact stock F11 chord, keeping other scripts and custom keys intact.
    if (options.modsKey=="f11" && options.hudKey!="f11" && options.reloadKey!="f11")
        for (auto &key:program.keys)
            if (key.scope=="efmiv1" && key.section=="keytogglemods")
                std::erase(key.forward.chords,"no_modifiers vk_f11");
    for (auto id:program.constants) {
        budget=500000;
        try { run(id); } catch (const Fault &e) {record_fault(e.what);}
    }
    // Every selected expression has its own ID. Freeze these reads once,
    // before either save layer is read. The underlying variables and other
    // reads (including menu sliders and dirty-state writes) remain live.
    if (!options.proportions) for (auto id:program.proportionReads) {
        auto &e=program.exprs.at(id);
        const auto &source=program.symbols.at(e.a);
        if (source.hasDefault && !source.passId && std::isfinite(source.val))
            e=Expr{Code::Num,0,0,0,source.val};
    }
    // DX11 and the bridge own user_config. Only the native overlay is writable.
    for (bool native:{false,true}) {
        const auto file=native?root/"efmr-user.ini":legacy_file(root);
        if (!native && legacy && legacy->current(file)) {
            for (auto [id,value]:legacy->values) program.symbols[id].val=value;
            continue;
        }
        if (native) for(auto &s:program.symbols) if (s.persist) s.persistBase=s.val;
        std::ifstream f(file);
        for (string line;std::getline(f,line);) {
            auto [k,v]=pair_of(line);
            auto it=program.names.find(k);
            const bool active=it!=program.names.end() && program.symbols[it->second].persist;
            if (!active && (!native || !k.starts_with('$'))) continue;
            float num;
            if (std::from_chars(v.data(),v.data()+v.size(),num).ec!=std::errc{} || !std::isfinite(num)) continue;
            if (native) saved[k]=num;
            if (active) program.symbols[it->second].val=num;
        }
    }
    for (auto id:program.afterConstants) {
        budget=500000;
        try {run(id);} catch (const Fault &e) {record_fault(e.what);}
    }
    loadedValues=true;
}

bool Scripts::persist(const fs::path &path) {
    if (impl->changedValues.empty()) return true;
    // The native file is shared by all loadouts, including disabled Mods.
    // Only replace keys changed since the last successful write.
    auto updated=impl->saved;
    for (auto id:impl->changedValues) {
        auto &s=impl->program.symbols[id];
        if (!std::isfinite(s.val)) continue;
        if (s.val==s.persistBase) updated.erase(s.name);
        else updated[s.name]=s.val;
    }
    if (updated==impl->saved) {impl->changedValues.clear();return true;}
    std::ostringstream text;
    text.precision(9);
    text<<"[Constants]\r\n";
    for(const auto &[name,value]:updated) text<<name<<" = "<<value<<"\r\n";
    const auto bytes=text.str();
    // The new contents reach the disk before they replace the file. A crash
    // at any point leaves either the previous file or the complete new one.
    auto tmp=path;tmp+=".tmp";
    const HANDLE file=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    DWORD written=0;
    const bool stored=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr) &&
        written==bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!stored) return false;
    // A just-closed file can remain briefly locked on Windows. Retry
    // only this rename, without sleeping or rewriting the settings.
    bool moved=false;
    for (unsigned attempt=0;attempt<5 && !moved;++attempt) {
        moved=MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
        const auto error=moved?DWORD(ERROR_SUCCESS):GetLastError();
        if (error!=ERROR_ACCESS_DENIED && error!=ERROR_SHARING_VIOLATION && error!=ERROR_LOCK_VIOLATION) break;
    }
    if (!moved) return false;
    impl->saved=std::move(updated);
    impl->changedValues.clear();
    return true;
}
} // namespace ef
