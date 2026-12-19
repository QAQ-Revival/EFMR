#include "compiler.h"
#include "script/key_latch.h"
#include <algorithm>

namespace ef::script {
namespace {
bool enabled(SV value) {
    return value!="0" && value!="false" && value!="no" && value!="off";
}
u32 milliseconds(SV value) {
    return u32(std::max(0,number(value,0)));
}
}

void Compiler::load_key(const Section &section,Id key,const fs::path &dir) {
    Key binding;
    u32 required=1;
    for (const auto &line:section.lines) {
        auto [field,value]=pair_of(lower(line));
        if (field=="key") binding.forward.chords.push_back(value);
        else if (field=="back") binding.back.chords.push_back(value);
        else if (field=="wrap") binding.wrap=enabled(value);
        else if (field=="smart") binding.smart=enabled(value);
        else if (field=="delay") binding.delay=milliseconds(value);
        else if (field=="release_delay") binding.releaseDelay=milliseconds(value);
        else if (field=="unique_triggers_required") required=u32(std::max(1,number(value,1)));
        else if (field=="type") {
            if (value=="hold") binding.type=Key::Hold;
            else if (value=="toggle") binding.type=Key::Toggle;
            else if (value=="cycle") binding.type=Key::Cycle;
        }
    }
    // Every key line of one direction is one binding.
    follow_pad_layout(binding.forward.chords);
    follow_pad_layout(binding.back.chords);
    const bool preset=section.name.starts_with("preset");
    if (preset) binding.type=Key::Triggered;
    const bool cycle=binding.type==Key::Cycle;
    if (!preset && binding.forward.chords.empty() && (!cycle || binding.back.chords.empty())) return;

    // Each column can have a different length. A short column carries its
    // final entry forward, while an explicitly empty cell leaves it alone.
    std::vector<std::pair<string,std::vector<string>>> columns;
    size_t count=1;
    for (const auto &line:section.lines) {
        auto [field,value]=pair_of(lower(line));
        if (!field.starts_with('$') && param_index(field)<0 && field!="condition" &&
            field!="run" && field!="post run" && field!="pre run" &&
            field!="transition" && field!="release_transition" &&
            field!="transition_type" && field!="release_transition_type") continue;
        auto cells=cycle?split(value):std::vector<string>{value};
        if (cells.size()>1 && cells.back().empty()) cells.pop_back();
        count=std::max(count,cells.size());
        columns.emplace_back(std::move(field),std::move(cells));
    }
    try {
        for (size_t i=0;i<count;++i) {
            auto &step=binding.steps.emplace_back();
            Section down{"key"},up{"key"};
            for (auto &[field,cells]:columns) {
                const auto &cell=cells[std::min(i,cells.size()-1)];
                if (cell.empty()) continue;
                if (field=="condition") step.condition=expression(cell);
                else if (field=="run" || field=="pre run") down.lines.push_back(field+"="+cell);
                else if (field=="post run") up.lines.push_back("pre run="+cell);
                else if (field=="transition") step.press.ms=milliseconds(cell);
                else if (field=="release_transition") step.release.ms=milliseconds(cell);
                else if (field=="transition_type") step.press.cosine=cell=="cosine";
                else if (field=="release_transition_type") step.release.cosine=cell=="cosine";
                else step.values.emplace_back(resolve(field),expression(cell));
            }
            const auto suffix=std::to_string(key)+"/"+std::to_string(i);
            if (!down.lines.empty()) {
                step.down=i?program.intern("#keydown"+suffix):key;
                compile(step.down,down,dir);
            }
            if (!up.lines.empty()) {
                step.up=program.intern("#keyup"+suffix);
                compile(step.up,up,dir);
            }
        }
    } catch (const Fault &error) {
        ++program.failures["key "+section.name+": "+error.what];
        return;
    }
    if (preset) program.presets.insert_or_assign(resolve(section.name),Preset{std::move(binding),required});
    else {
        binding.scope=space;
        binding.section=section.name;
        binding.source={sourceFile,section.header};
        program.keys.push_back(std::move(binding));
        ++program.stats.keys;
    }
}
} // namespace ef::script
