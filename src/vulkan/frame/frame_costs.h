#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <utility>

namespace ef::vk {
// Completions can arrive on several threads, including between two game
// frames. Move the count, total and peak together without taking rt->guard.
struct QueueCosts {
    struct Calls {
        uint64_t calls{},total{},peak{};
        void add(uint64_t ns) {
            ++calls;
            total+=ns;
            peak=std::max(peak,ns);
        }
        void merge(const Calls &other) {
            calls+=other.calls;
            total+=other.total;
            peak=std::max(peak,other.peak);
        }
    };
    struct Snapshot {Calls submit,present;};
    void submit(uint64_t ns) {std::lock_guard lock(mutex);current.submit.add(ns);}
    void present(uint64_t ns) {std::lock_guard lock(mutex);current.present.add(ns);}
    Snapshot take() {
        std::lock_guard lock(mutex);
        return std::exchange(current,{});
    }
private:
    std::mutex mutex;
    Snapshot current;
};

struct FrameSample {
    uint32_t frame{},thread{},drawThread{};
    char boundary{};
    bool focused{};
    uint64_t elapsed{},cycles{},firstDraw{},lastDraw{};
    QueueCosts::Snapshot driver;
    uint64_t hash{},prepare{},script{},binding{},shader{},ui{},input{},vm{},menu{},menuWait{},menuSubmit{};
    uint64_t lock{},pipeline{},firstUse{},warmWait{},maintenance{},report{};
};

struct FrameSamples {
    QueueCosts::Snapshot driver;
    uint32_t measured{},focused{},over20{},over50{},focusedOver20{},kept{};
    // Bound the text and disk traffic even when a game limits background
    // rendering to a few FPS. Keep the worst intervals, not the first six.
    std::array<FrameSample,6> slow{};
    void add(const FrameSample &s) {
        driver.submit.merge(s.driver.submit);
        driver.present.merge(s.driver.present);
        if (!s.elapsed) return;
        ++measured;
        focused+=s.focused;
        if (s.elapsed<20'000'000) return;
        ++over20;
        focusedOver20+=s.focused;
        over50+=s.elapsed>=50'000'000;
        if (kept==slow.size() && slow.back().elapsed>=s.elapsed) return;
        if (kept<slow.size()) ++kept;
        auto i=kept-1;
        while (i && slow[i-1].elapsed<s.elapsed) {
            slow[i]=slow[i-1];
            --i;
        }
        slow[i]=s;
    }
};
} // namespace ef::vk
