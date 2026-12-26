#pragma once
#include <cstdint>
#include <utility>
#include <algorithm>
#include <array>
#include <vector>

namespace ef {
struct FrameTimes {
    uint64_t last{};
    std::vector<uint64_t> intervals;
    void note(uint64_t now) {
        if (last && now>last) intervals.push_back(now-last);
        last=now;
    }
    std::array<double,4> report() {
        if (intervals.empty()) return {};
        std::sort(intervals.begin(),intervals.end());
        auto ms=[&](size_t percentile) {return intervals[(intervals.size()*percentile-1)/100]/1e6;};
        // Throughput of the slowest 1% of game intervals, including hitches
        // beyond p99. Generated presents never enter the denominator.
        const auto count=(intervals.size()+99)/100;
        uint64_t total=0;
        for (size_t i=0;i<count;++i) total+=intervals[intervals.size()-1-i];
        std::array<double,4> result={ms(50),ms(95),ms(99),1e9*count/total};
        intervals.clear();
        return result;
    }
};

// A generated present can arrive between two passes of the next frame.
// Consume completed render submissions before the next script starts, or
// on the first present if it comes sooner. Never use a generated present
// to advance a script batch whose commands are still being recorded.
struct FrameClock {
    using Tick=uint64_t;
    Tick markerId{},markerTime{},submitTime{},lastScript{},recordStart{};
    bool drew=true,submitted{},markerSeen{},submitSeen{};
    uint32_t owner{},peak{};
    uintptr_t scriptQueue{};
    bool recording{},scriptBatch{},ready{},advanced{};
    uint32_t batches{},signalled{},handoffs{},duringRecording{},late{};
    bool recentMarker(Tick now) const {return markerSeen && now-markerTime<500;}
    void consume() {submitted=scriptBatch=ready=false;}
    bool marker(Tick id,Tick now) {
        if (id==markerId && recentMarker(now)) return false;
        markerSeen=true;markerId=id;markerTime=now;
        drew=recording=false;
        consume();
        return !std::exchange(advanced,false);
    }
    void submission(uint32_t thread,uint32_t draws,Tick now,bool scripts=false,bool signals=false,uintptr_t queue=0,
                    Tick through=0) {
        // An earlier command buffer can reach the queue while a later one
        // is still being recorded. Its signal cannot close that later batch.
        if (scripts && recording && through && through<lastScript) {
            ++late;
            return;
        }
        // A last batch can consist only of the signal for presentation.
        if (signals && scriptBatch && !recording && thread==owner && queue==scriptQueue) ready=true;
        if (!draws) return;
        if (!scripts && owner && thread!=owner && now-submitTime<500 && draws<=peak) return;
        if (!owner || thread!=owner) {owner=thread;peak=draws;}
        else if (draws>peak) peak=draws;
        else if (peak>16) peak-=peak/16;
        submitTime=now;
        submitSeen=true;
        if (scripts) {
            ++batches;
            if (signals) ++signalled;
            recording=false;
            scriptBatch=true;
            scriptQueue=queue;
            ready=signals;
        }
        if (signals || scripts || !advanced) submitted=true;
    }
    bool before_script(Tick now) {
        ++lastScript;
        if (!recording) recordStart=now;
        const bool start=ready && !recording && !recentMarker(now);
        recording=drew=true;
        if (!start) return false;
        consume();
        advanced=true;
        ++handoffs;
        return true;
    }
    bool present(Tick now) {
        if (recentMarker(now)) return false;
        if (std::exchange(advanced,false)) return false;
        // Do not strand the UI if the game abandoned a command buffer
        // while recreating the swapchain or switching render paths.
        if (submitSeen && recording && now-recordStart<2000) {++duringRecording;return false;}
        if (submitSeen && now-submitTime<500 && !submitted) return false;
        if (!submitted && !drew) return false;
        consume();
        drew=recording=false;
        return true;
    }
};
}
