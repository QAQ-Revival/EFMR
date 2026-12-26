#include "recursive.h"
#include "compiler.h"
#include <algorithm>
#include <cwctype>
#include <iterator>
#include <set>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace ef::script {
struct Exclusions::Pattern {
    pcre2_code *code{};
    pcre2_match_data *match{};
    ~Pattern() {
        if (match) pcre2_match_data_free(match);
        if (code) pcre2_code_free(code);
    }
};

void Exclusions::add(const string &pattern) {
    if (pattern.empty()) return;
    auto p=std::make_shared<Pattern>();
    PCRE2_UCHAR *converted{};
    PCRE2_SIZE length{},at{};
    int error{};
    if (pcre2_pattern_convert(reinterpret_cast<PCRE2_SPTR>(pattern.data()),pattern.size(),
                              PCRE2_CONVERT_GLOB,&converted,&length,nullptr)) return;
    p->code=pcre2_compile(converted,length,PCRE2_CASELESS,&error,&at,nullptr);
    pcre2_converted_pattern_free(converted);
    if (!p->code) return;
    p->match=pcre2_match_data_create_from_pattern(p->code,nullptr);
    if (p->match) patterns.push_back(std::move(p));
}

bool Exclusions::matches(SV basename) const {
    for (const auto &p:patterns)
        if (pcre2_match(p->code,reinterpret_cast<PCRE2_SPTR>(basename.data()),basename.size(),
                        0,0,p->match,nullptr)>=0) return true;
    return false;
}

namespace {
fs::path folded(const fs::path &path) {
    auto name=path.native();
    std::transform(name.begin(),name.end(),name.begin(),::towlower);
    return fs::path(std::move(name)).make_preferred();
}
}

// DX11 processes a directory's own files before descending into sorted
// subdirectories. Sorting full path strings instead interleaves the two.
void order_recursive(std::vector<fs::path> &paths) {
    struct Item {fs::path directory,name,path;};
    std::vector<Item> items;
    items.reserve(paths.size());
    for (auto &path:paths) {
        auto full=folded(path);
        items.push_back({full.parent_path(),full.filename(),std::move(path)});
    }
    std::sort(items.begin(),items.end(),[](const auto &a,const auto &b) {
        if (a.directory!=b.directory) return a.directory<b.directory;
        return a.name<b.name;
    });
    for (size_t i=0;i<items.size();++i) paths[i]=std::move(items[i].path);
}

RecursiveIncludes::RecursiveIncludes(const Path &mods):root(mods.parent_path()) {
    auto main=read_file(root/"d3dx.ini",root,{});
    std::vector<string> configured;
    for (const auto &section:main.sections) {
        if (!section.name.starts_with("include")) continue;
        for (const auto &line:section.lines) {
            auto [key,value]=pair_of(line);
            if (key=="exclude_recursive" && section.name=="include") exclude.add(value);
            if (key=="user_config" && section.name=="include" && !value.empty()) {
                auto path=fs::u8path(value);
                if (path.is_absolute() && path.root_name().native().size()==2)
                    userConfig=path.lexically_normal();
                else userConfig=asset(root,root,value);
            }
            if (key=="include_recursive") configured.push_back(std::move(value));
        }
    }
    // Standalone packs and the audit tool can run without a launcher INI.
    if (configured.empty()) scan(mods);
    else for (const auto &path:configured) add(root,path);
}

void RecursiveIncludes::add(const Path &base,const string &relative) {
    if (relative.empty()) return;
    auto path=asset(root,base,relative);
    if (path.empty()) return;
    if (!path.has_filename()) path=path.parent_path();
    if (path==root) return;
    std::error_code ec;
    const auto target=fs::weakly_canonical(path,ec);
    if (ec || !inside(folded(root),folded(target))) return;
    scan(std::move(path));
}

void RecursiveIncludes::scan(Path directory) {
    const auto id=folded(directory);
    for (const auto &seen:visited) if (inside(seen,id)) return;
    const bool overlaps=std::any_of(visited.begin(),visited.end(),[&](const auto &path){return inside(id,path);});
    visited.push_back(id);
    auto batch=scan_directory(directory,true,exclude);
    if (overlaps) {
        std::set<Path> known;
        for (const auto &path:entries.files) known.insert(folded(path));
        std::erase_if(batch.files,[&](const auto &path){return known.contains(folded(path));});
    }
    entries.files.insert(entries.files.end(),std::make_move_iterator(batch.files.begin()),
                         std::make_move_iterator(batch.files.end()));
    entries.replacements.merge(batch.replacements);
    entries.packages.merge(batch.packages);
    entries.menuOnly.merge(batch.menuOnly);
    entries.joined.merge(batch.joined);
    entries.proportionFiles.merge(batch.proportionFiles);
    for (auto &warning:batch.warnings) entries.warnings.push_back(std::move(warning));
}

void RecursiveIncludes::walk(const std::function<void(const File &)> &visit,std::stop_token stop) {
    auto core=scan_directory(root/"Core"/"EFMI",false,exclude);
    // Explicit includes are relative to the referring file. Follow the
    // active bridge list rather than scanning state for disabled Mods.
    std::set<std::wstring> loaded;
    auto include=[&](auto &&self,fs::path path,unsigned depth)->void {
        if (stop.stop_requested() || depth>48 || !inside(root,path)) return;
        if (depth) {
            const auto extension=lower(utf(path.extension()));
            if (extension==".efvk" || extension==".efpart") return;
        }
        path=entries.select(path);
        std::error_code ec;
        if (!fs::is_regular_file(path,ec)) return;
        auto key=path.native();
        std::transform(key.begin(),key.end(),key.begin(),::towlower);
        if (!loaded.insert(key).second) return;
        auto file=read_file(path,root,entries.joined);
        file.nativePackage=entries.native_package(key);
        if (file.nativePackage && !file.native) {
            auto selected=entries.proportionFiles.find(key);
            if (selected!=entries.proportionFiles.end()) file.proportionSections=&selected->second;
        }
        if (!file.enabled) invalidConditions.push_back(utf(path.lexically_relative(root)));
        if (!file.enabled.value_or(false)) return;
        for (const auto &section:file.sections) {
            if (!section.name.starts_with("include")) continue;
            for (const auto &line:section.lines) {
                auto [k,value]=pair_of(line);
                if (k=="include_recursive") {
                    if (depth || path!=root/"d3dx.ini") add(file.dir,value);
                    continue;
                }
                if (k!="include") continue;
                auto child=asset(root,file.dir,value);
                if (child.empty()) continue;
                auto sibling=child;
                if (lower(utf(child.extension()))==".ini" && fs::is_regular_file(sibling.replace_extension(".vkini"),ec))
                    child=std::move(sibling);
                self(self,std::move(child),depth+1);
            }
        }
        if (depth || path!=root/"d3dx.ini") visit(file);
    };
    include(include,root/"d3dx.ini",0);
    for (auto *set:{&core,&entries})
        for (size_t i=0;i<set->files.size();++i) {
            if (stop.stop_requested()) return;
            // A file may append a nested recursive include during this visit.
            include(include,set->files[i],0);
        }
}

Entries scan_entries(const fs::path &directory,bool native) {
    if (!native) return scan_directory(directory,false,{});
    return std::move(RecursiveIncludes(fs::absolute(directory)).entries);
}
} // namespace ef::script
