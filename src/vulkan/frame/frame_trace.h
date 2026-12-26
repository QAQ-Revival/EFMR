#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

namespace ef {
// Count frames around focus and presentation-rate transitions. A generated
// present is an observation here, never a reason to run an EFMI script.
class FrameTrace {
    using U=uint32_t;
    struct Pass {
        uint64_t target;
        U mesh,region,config;
        bool colour;
        auto key() const {return std::tie(target,mesh,region);}
    };
    std::vector<Pass> passes;
    bool haveFocus{},changed{},multi{};
    U singles{},multiples{},remaining{},lastMismatch{};
public:
    struct Sample {
        U frame{},presents{},during{},batches{},signals{},paired{},mismatches{},unpaired{},example{};
        bool focus{},focusChange{},rateChange{},multi{};
        char boundary{};
    };
private:
    Sample current{};
    std::array<Sample,6> history{};
    U next{},used{};
    std::vector<U> known;
    // A mesh whose passes always differ, such as one with a deliberately
    // different outline, says nothing new after its first report.
    bool unreported(U mesh) {
        if (known.size()>=64 || std::find(known.begin(),known.end(),mesh)!=known.end()) return false;
        known.push_back(mesh);
        return true;
    }
    void compare() {
        std::sort(passes.begin(),passes.end(),[](const Pass &a,const Pass &b) {
            if (a.key()!=b.key()) return a.key()<b.key();
            return a.config<b.config;
        });
        for (size_t i=0;i<passes.size();) {
            const auto &first=passes[i];
            unsigned phases=0;
            bool mismatch=false;
            do {
                const auto key=passes[i].config;
                unsigned seen=0;
                do {
                    seen|=passes[i].colour?2u:1u;
                    ++i;
                } while(i<passes.size() && first.key()==passes[i].key() && passes[i].config==key);
                phases|=seen;
                mismatch|=seen!=3;
            } while(i<passes.size() && first.key()==passes[i].key());
            if (phases!=3) ++current.unpaired;
            else {
                ++current.paired;
                if (mismatch && ++current.mismatches==1) current.example=first.mesh;
            }
        }
        passes.clear();
    }
public:
    bool focused() const {return current.focus;}
    void focus(bool active) {
        changed|=haveFocus && active!=current.focus;
        current.focus=active;
        haveFocus=true;
    }
    void present(bool during) {++current.presents;current.during+=during;}
    void submit(bool signals) {++current.batches;current.signals+=signals;}
    void pass(uint64_t target,U mesh,U region,U config,bool colour) {
        if (passes.size()<1024) passes.push_back({target,mesh,region,config,colour});
    }
    bool finish(U frame,char boundary,auto report) {
        compare();
        current.frame=frame;
        current.boundary=boundary;
        current.focusChange=changed;
        changed=false;
        // Ignore occasional zero/two pairs when recording runs ahead.
        if (current.presents>1) {
            singles=0;
            if (++multiples>=2 && !multi) {multi=true;current.rateChange=true;}
        } else {
            multiples=0;
            if (current.presents && ++singles>=3 && multi) {multi=false;current.rateChange=true;}
        }
        current.multi=multi;
        const bool change=current.focusChange || current.rateChange;
        const bool firstMismatch=current.mismatches && (!lastMismatch || frame-lastMismatch>=240) &&
            unreported(current.example);
        if (firstMismatch) lastMismatch=frame;
        if (change) remaining=64;
        if (remaining || firstMismatch) {
            while (used) {
                report(history[(next+history.size()-used)%history.size()]);
                --used;
            }
            report(current);
            if (remaining) --remaining;
        } else {
            history[next]=current;
            next=(next+1)%history.size();
            used=std::min(U(history.size()),used+1);
        }
        const bool sample=change || firstMismatch;
        const bool focus=current.focus;
        current={};
        current.focus=focus;
        return sample;
    }
};
}
