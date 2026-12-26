#include "diagnostics.h"
#include "streamline.h"
#include "vulkan/runtime_state.h"
#include <algorithm>
#include <array>
#include <fstream>

namespace ef::vk {
std::optional<Diagnostics> Diagnostics::read(const fs::path &base) {
    Diagnostics result;
    const auto path=base/"efmr-diagnostics.ini";
    std::error_code error;
    if (!fs::exists(path,error) && !error) return result;
    std::ifstream file(path,std::ios::binary);
    char bytes[4097];
    file.read(bytes,sizeof(bytes));
    if (!file.eof() || file.bad()) return {};
    std::string_view text(bytes,size_t(file.gcount()));
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    const std::pair<std::string_view,bool *> fields[]={
        {"enabled",&result.enabled},{"statistics",&result.statistics},{"slow",&result.slow},
        {"features",&result.features},{"samples",&result.samples},{"menu",&result.menu},{"controls",&result.controls}
    };
    bool header=false;
    std::array<bool,std::size(fields)> seen{};
    auto trim=[](std::string_view s) {
        const auto first=s.find_first_not_of(" \t\r");
        return first==s.npos?std::string_view{}:s.substr(first,s.find_last_not_of(" \t\r")-first+1);
    };
    while (!text.empty()) {
        const auto end=text.find('\n');
        const auto line=trim(text.substr(0,end));
        text.remove_prefix(end==text.npos?text.size():end+1);
        if (line.empty() || line.front()==';' || line.front()=='#') continue;
        if (!header && line=="[diagnostics]") {header=true;continue;}
        const auto eq=line.find('=');
        if (!header || eq==line.npos) return {};
        const auto name=trim(line.substr(0,eq)),value=trim(line.substr(eq+1));
        const auto field=std::find_if(std::begin(fields),std::end(fields),[&](auto &f){return f.first==name;});
        if (field==std::end(fields) || seen[field-fields] || (value!="on" && value!="off")) return {};
        seen[field-fields]=true;
        *field->second=value=="on";
    }
    if (!header) return {};
    return result;
}

bool configure_diagnostics(Refresh refresh) {
    const auto next=Diagnostics::read(rt->base);
    const auto previous=rt->diagnostics;
    if (next && next->enabled!=rt->diagnostics.enabled) refresh=Refresh::All;
    if (next) configure_log(*next);
    else rt->log<<"Invalid efmr-diagnostics.ini, keeping log settings\n";
    const auto &settings=rt->diagnostics;
    if (settings.sampling()!=previous.sampling()) {
        rt->metrics.samples.clear();
        rt->metrics.sampleStart=0;
        rt->metrics.reports=0;
        const bool focused=rt->transitions.focused();
        rt->transitions={};
        rt->transitions.focus(focused);
    }
    if ((settings.enabled && settings.slow)!=(previous.enabled && previous.slow))
        rt->metrics.reset_frames();
    if (!settings.enabled || !settings.menu) rt->traceMenu=0;
    if (refresh==Refresh::All || refresh==Refresh::Probe)
        rt->uiProbe.configure(rt->base,rt->log,settings.enabled);
    bool ok=next && (!settings.enabled || rt->log.good());
    if (refresh==Refresh::All || refresh==Refresh::Hunting) {
        rt->hunting.configure(rt->base,rt->log,settings.enabled);
        rt->shortcuts.configure(rt->scripts,rt->hunting.enabled(),rt->log);
        if (!rt->hunting.valid() || (rt->hunting.watches_streamline() && !watch_streamline())) ok=false;
    }
    return ok;
}
}
