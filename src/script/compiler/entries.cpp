#include "entries.h"
#include "compiler.h"
#include "recursive.h"
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <set>
#include <sstream>

namespace ef::script {
namespace {
std::wstring key(fs::path path) {
    auto value=path.make_preferred().native();
    std::transform(value.begin(),value.end(),value.begin(),::towlower);
    return value;
}

// Only select files discovered in the enabled tree. A manifest cannot
// opt a disabled sibling back in, or redirect another Mod's includes.
using NativeFiles=std::map<std::wstring,fs::path>;
struct Manifest {
    std::vector<fs::path> scripts;
    std::vector<fs::path> members;
    std::map<fs::path,std::vector<fs::path>> parts;
    JoinedEntries joined;
    ProportionFiles scoped;
    std::map<std::wstring,fs::path> shared;
    MaterialFeatures features;
    string read(const fs::path &path,const NativeFiles &available) {
        std::ifstream in(path);
        bool version=false,requiresTextures=false,allowParts=false;
        std::set<std::wstring> seen;
        for (string line;std::getline(in,line);) {
            if (line.starts_with("\xef\xbb\xbf")) line.erase(0,3);
            line=trim(SV(line).substr(0,line.find(';')));
            if (line.empty()) continue;
            const auto [field,value]=pair_of(line);
            if (field=="version" && !version && value=="1") version=true;
            else if (field=="requires" && !requiresTextures) {
                for (const auto &feature:split(lower(value))) {
                    if (feature=="base-textures" && !requiresTextures) requiresTextures=true;
                    else if (feature=="glow" && !features.glow) features.glow=true;
                    else if (feature=="cutout" && !features.cutout) features.cutout=true;
                    else if (feature=="translucent-draws" && !features.translucentDraws) features.translucentDraws=true;
                    else if (feature=="rain" && !features.rain) features.rain=true;
                    else if (feature=="material-state" && !features.state) features.state=true;
                    else if (feature=="active-material" && !features.active) features.active=true;
                    else if (feature=="discard" && !features.discard) features.discard=true;
                    else if (feature=="skeleton" && !features.skeleton) features.skeleton=true;
                    else if (feature=="spatial-identity" && !features.identity) features.identity=true;
                    else if (feature=="identity-config" && !features.identityConfig) features.identityConfig=true;
                    else if (feature=="identity-only" && !features.identityOnly) features.identityOnly=true;
                    else if (feature=="identity-components" && !features.identityComponents) features.identityComponents=true;
                    else if (feature=="wide-identity" && !features.wideIdentity) features.wideIdentity=true;
                    else if (feature=="identity-query" && !features.identityQuery) features.identityQuery=true;
                    else if (feature=="identity-confirmed" && !features.identityConfirmed) features.identityConfirmed=true;
                    else if (feature=="weighted-bones" && !features.weightedBones) features.weightedBones=true;
                    else if (feature=="quantized-shape-keys" && !features.quantizedShape) features.quantizedShape=true;
                    else if (feature=="pose-status" && !features.poseStatus) features.poseStatus=true;
                    else if (feature=="pose-dependencies" && !features.poseDependencies) features.poseDependencies=true;
                    else if (feature=="pose-pass" && !features.posePass) features.posePass=true;
                    else if (feature=="bind-correction" && !features.bindCorrection) features.bindCorrection=true;
                    else if (feature=="shape-keys" && !features.shape) features.shape=true;
                    else if (feature=="sparse-shape-keys" && !features.sparseShape) features.sparseShape=true;
                    else if (feature=="proportions" && !features.proportions) features.proportions=true;
                    else if (feature=="proportion-controls" && !features.proportionControls) features.proportionControls=true;
                    else if (feature=="menu" && !features.menu) features.menu=true;
                    else if (feature=="menu-actions" && !features.menuActions) features.menuActions=true;
                    else if (feature=="menu-input" && !features.menuInput) features.menuInput=true;
                    else if (feature=="menu-state" && !features.menuState) features.menuState=true;
                    else if (feature=="menu-palette" && !features.menuPalette) features.menuPalette=true;
                    else if (feature=="menu-visuals" && !features.menuVisuals) features.menuVisuals=true;
                    else if (feature=="screen-opener" && !features.screenOpener) features.screenOpener=true;
                    else if (feature=="entry-parts" && !allowParts) allowParts=true;
                    else if (feature=="camera-fade" && !features.cameraFade) features.cameraFade=true;
                    else if (feature=="follow-scale" && !features.followScale) features.followScale=true;
                    else if (feature=="animation" && !features.animation) features.animation=true;
                    else return "unsupported capability "+feature;
                }
            } else if (field=="proportion_read") {
                auto args=split(value);
                if (args.size()<3) return "incomplete proportion_read";
                const auto target=asset(path.parent_path(),path.parent_path(),args.front());
                const auto ext=lower(utf(target.extension()));
                auto file=available.find(key(target));
                if ((ext!=".ini" && ext!=".vkini") || file==available.end()) return "missing shared proportion script";
                if (shared.emplace(file->first,file->second).second) members.push_back(file->second);
                const auto section=lower(args[1]);
                if (section!="present" && !section.starts_with("commandlist") && !section.starts_with("customshader"))
                    return "invalid proportion_read section";
                auto &variables=scoped[file->first][section];
                for (size_t i=2;i<args.size();++i) {
                    auto symbol=lower(args[i]);
                    if (!symbol.starts_with("$\\") || symbol.find('\\',2)==string::npos || symbol.back()=='\\' ||
                        symbol.find_first_of(" \t!+-*/%<>|&^=,()[]~")!=string::npos || !variables.insert(symbol).second)
                        return "invalid or duplicate proportion_read variable";
                }
            } else if (field=="entry" || field=="part") {
                auto logical=asset(path.parent_path(),path.parent_path(),value);
                if (field=="entry") {
                    if (lower(utf(logical.extension()))!=".ini") return "invalid entry";
                    logical.replace_extension(".efvk");
                } else if (scripts.empty() || lower(utf(logical.extension()))!=".efpart") return "invalid entry part";
                auto id=key(logical);
                if (!seen.insert(id).second) return "duplicate entry";
                auto file=available.find(id);
                if (file==available.end()) return "missing "+utf(logical.filename());
                members.push_back(file->second);
                if (field=="entry") scripts.push_back(file->second);
                else parts[scripts.back()].push_back(file->second);
            } else return "unsupported "+field;
        }
        if (!in.eof() || !version || !requiresTextures || scripts.empty()) return "incomplete manifest";
        if (!parts.empty() && !allowParts) return "missing entry-parts capability";
        if (!scoped.empty() && !features.proportionControls) return "missing proportion-controls capability";
        return {};
    }
    // Resolve every part in the enabled package before any bytes can be
    // used. Validation and the actual compiler share this immutable text.
    string assemble() {
        if (!shared.empty()) {
            for (auto script:scripts) for (auto ext:{".ini",".vkini"})
                if (shared.contains(key(script.replace_extension(ext)))) return "proportion_read targets a native entry";
            for (const auto &[id,path]:shared) {
                auto file=read_file(path,path.parent_path(),joined);
                if (!file.enabled) return "invalid proportion include condition";
                if (!*file.enabled) continue;
                for (const auto &[name,variables]:scoped.at(id)) {
                    if (std::count_if(file.sections.begin(),file.sections.end(),
                        [&](const Section &s){return s.name==name;})!=1) return "missing or ambiguous proportion section "+name;
                }
            }
        }
        for (const auto &[entry,files]:parts) {
            auto &joinedEntry=joined[entry];
            auto &text=joinedEntry.text;
            unsigned lines=0;
            auto append=[&](const fs::path &path,bool part) {
                if (part) joinedEntry.parts.emplace_back(lines+1,path);
                std::ifstream input(path);
                bool content=false;
                for (string line;std::getline(input,line);) {
                    if (line.starts_with("\xef\xbb\xbf")) line.erase(0,3);
                    auto code=trim(SV(line).substr(0,line.find(';')));
                    if (!code.empty()) {
                        if (part && lower(trim(SV(code).substr(0,code.find('='))))=="namespace") return false;
                        content=true;
                    }
                    text+=line;
                    text+='\n';
                    ++lines;
                }
                return input.eof() && !input.bad() && content;
            };
            if (!append(entry,false)) return "unreadable entry "+utf(entry.filename());
            for (const auto &part:files)
                if (!append(part,true)) return "invalid entry part "+utf(part.filename());
        }
        return {};
    }
};
}

std::unique_ptr<std::istream> entry_stream(const fs::path &path,const JoinedEntries &joined) {
    if (!joined.empty()) {
        auto it=joined.find(path);
        if (it!=joined.end()) return std::make_unique<std::istringstream>(it->second.text);
    }
    return std::make_unique<std::ifstream>(path);
}

Entries::Path Entries::select(const Path &logical) const {
    if (replacements.empty()) return logical;
    auto found=replacements.find(key(logical));
    return found==replacements.end()?logical:found->second;
}

bool Entries::menu_only(const Path &directory) const {
    if (menuOnly.empty()) return false;
    const auto path=key(directory);
    std::wstring_view part=path;
    for (;;) {
        if (menuOnly.contains(part)) return true;
        const auto sep=part.find_last_of(L"\\/");
        if (sep==part.npos) return false;
        part=part.substr(0,sep);
    }
}

bool Entries::native_package(std::wstring_view path) const {
    if (packages.empty()) return false;
    for (;;) {
        const auto sep=path.find_last_of(L"\\/");
        if (sep==path.npos) return false;
        path=path.substr(0,sep);
        const auto owner=packages.find(path);
        if (owner!=packages.end()) return owner->second;
    }
}

Entries scan_directory(const fs::path &directory,bool native,const Exclusions &exclude) {
    Entries result;
    std::error_code ec;
    if (!fs::is_directory(directory,ec)) return result;
    NativeFiles available;
    std::vector<fs::path> manifests;
    for (fs::recursive_directory_iterator it(directory,fs::directory_options::skip_permission_denied),end;it!=end;++it) {
        auto path=it->path();
        auto name=lower(utf(path.filename()));
        if (it->is_symlink() || name.starts_with("disabled") || name.starts_with(".") ||
            exclude.matches(name)) {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file()) continue;
        if (native && name=="efmr-menu-only.txt") result.menuOnly.insert(key(path.parent_path()));
        else if (native && name=="ef-vulkan.mod") manifests.push_back(path);
        else if (native && (name.ends_with(".efvk") || name.ends_with(".efpart"))) {
            if (name.ends_with(".efvk") && exclude.matches(name.substr(0,name.size()-5)+".ini")) continue;
            available.emplace(key(path),path);
        }
        else if (name.ends_with(".ini") || name.ends_with(".vkini")) {
            auto sibling=path;
            if (name.ends_with(".ini") && !exclude.matches(name.substr(0,name.size()-4)+".vkini") &&
                fs::is_regular_file(sibling.replace_extension(".vkini"),ec)) continue;
            if (native) available.emplace(key(path),path);
            result.files.push_back(path);
        }
    }
    // The nearest manifest owns its subtree. A parent package cannot
    // partially replace a child that chose the legacy fallback.
    for (const auto &path:manifests) result.packages.emplace(key(path.parent_path()),false);
    for (const auto &path:manifests) {
        Manifest package;
        auto reason=package.read(path,available);
        for (const auto &script:package.members) {
            auto parent=script.parent_path();
            while (parent!=path.parent_path() && parent.has_relative_path()) {
                if (result.packages.contains(key(parent))) { reason="entry belongs to a nested package"; break; }
                parent=parent.parent_path();
            }
        }
        if (reason.empty()) reason=package.assemble();
        if (reason.empty()) reason=Compiler::check_native(directory.parent_path(),package.scripts,package.features,package.joined);
        if (!reason.empty()) {
            result.warnings.push_back(utf(path.lexically_relative(directory))+": "+reason);
            continue;
        }
        result.packages.at(key(path.parent_path()))=true;
        result.joined.merge(package.joined);
        result.proportionFiles.merge(package.scoped);
        for (const auto &script:package.scripts) {
            auto logical=script;
            result.replacements.emplace(key(logical.replace_extension(".ini")),script);
            result.replacements.emplace(key(logical.replace_extension(".vkini")),script);
        }
    }
    if (!result.replacements.empty()) {
        std::erase_if(result.files,[&](const auto &path){return result.replacements.contains(key(path));});
        for (auto &[id,script]:result.replacements)
            if (id.ends_with(L".ini")) result.files.emplace_back(fs::path(script).replace_extension(".ini"));
    }
    // Native entries and their legacy equivalents must enumerate the same
    // selectors in the same order, including during offline replay.
    order_recursive(result.files);
    return result;
}
} // namespace ef::script
