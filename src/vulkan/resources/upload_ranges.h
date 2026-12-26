#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <vector>

namespace ef {
// Spread first-use and retry allocations across frames. A single large
// range may use the frame by itself, within the total residency limit.
class UploadBudget {
    static constexpr size_t total=64u<<20,increment=4u<<20;
    size_t used{},growth{};
    std::uint32_t frame{};
public:
    size_t memory() const {return used;}
    size_t allowance(std::uint32_t current,size_t owned,size_t wanted) {
        if (frame!=current) {frame=current;growth=0;}
        const auto left=increment-std::min(increment,growth);
        return owned+std::min(total-used,!growth && wanted>increment?total:left);
    }
    void account(size_t before,size_t after) {
        if (after>before) growth+=after-before;
        used=used-before+after;
    }
};

// One history per mapped upload page. A range holds only the bytes that
// can differ from zero, even when its backing allocation is much larger.
class UploadRanges {
    struct Range {
        size_t offset{},size{},written{},capacity{};
        std::unique_ptr<unsigned char[]> prefix;
        unsigned cooldown{};
        std::array<unsigned char,4> sample{};
    };
    std::vector<Range> previous;
    size_t next{},reserved{};
public:
    size_t memory() const {return reserved;}
    // Fixed slots never move, so what the unused ones hold stays known.
    void rewind(bool fixed=false) {
        // A pool reset can be followed by a command buffer reset with no
        // intervening writes. Preserve the previous layout in that case.
        if (next && !fixed) {
            for (size_t i=next;i<previous.size();++i) reserved-=previous[i].capacity;
            previous.resize(next);
        }
        next=0;
    }
    bool repeats(size_t offset,size_t size) const {
        return next<previous.size() && previous[next].offset==offset && previous[next].size==size;
    }
    size_t put(unsigned char *page,size_t offset,size_t size,std::span<const unsigned char> data,
               size_t budget=0,size_t *saved=nullptr) {
        const bool same=repeats(offset,size);
        if (next==previous.size()) previous.emplace_back();
        auto &old=previous[next++];
        const auto clearTo=same?old.written:size;
        if (!same || !budget || data.size()!=old.written) old.cooldown=0;
        if (old.cooldown) {
            // Before rebuilding a discarded prefix, see whether distant
            // blocks are still changing together. These probes only defer
            // allocation. They never authorize skipping a byte of upload.
            if (old.cooldown<=2) {
                unsigned changes=0;
                for (size_t i=0;i<old.sample.size();++i) {
                    const auto at=(data.size()*i/old.sample.size())&~size_t(1023);
                    changes+=old.sample[i]!=data[at];
                    old.sample[i]=data[at];
                }
                if (old.cooldown==1 && changes>=3) old.cooldown=32;
            }
            --old.cooldown;
            budget=0;
        }
        bool compare=same && old.prefix;
        const auto needed=std::min(size,(data.size()+4095)&~size_t(4095));
        const bool shrink=old.capacity>needed && old.capacity/4>data.size();
        if (!budget || data.empty() || old.capacity<data.size() || shrink) {
            reserved-=old.capacity;
            old.prefix.reset();
            old.capacity=0;
            compare=false;
            if (needed && reserved<=budget && needed<=budget-reserved) {
                old.prefix.reset(new(std::nothrow) unsigned char[needed]);
                if (old.prefix) {
                    old.capacity=needed;
                    reserved+=needed;
                }
            }
        }
        size_t unchanged=0;
        if (compare) {
            // Never read a write-combined GPU mapping. A growing tail is
            // always written, even if it once matched a now-unused region.
            constexpr size_t block=1024;
            // Upload consecutive changed blocks together. When every block
            // changed, the mirror will be discarded without copying to it.
            size_t start=0;
            auto flush=[&](size_t end,bool retain) {
                if (end==start) return;
                std::memcpy(page+offset+start,data.data()+start,end-start);
                if (retain) std::memcpy(old.prefix.get()+start,data.data()+start,end-start);
            };
            for (size_t pos=0;pos<data.size();pos+=block) {
                const auto n=std::min(block,data.size()-pos);
                if (pos+n>old.written || std::memcmp(old.prefix.get()+pos,data.data()+pos,n)) continue;
                flush(pos,true);
                unchanged+=n;
                start=pos+n;
            }
            // A fully animated stream would copy each block twice every
            // frame. Release its prefix and periodically try again.
            const bool discard=data.size()>=4096 && unchanged<data.size()/8;
            flush(data.size(),!discard);
            if (discard) {
                old.cooldown=32;
                reserved-=old.capacity;
                old.capacity=0;
                old.prefix.reset();
            }
        } else if (!data.empty()) {
            std::memcpy(page+offset,data.data(),data.size());
            if (old.prefix) std::memcpy(old.prefix.get(),data.data(),data.size());
        }
        if (clearTo>data.size()) std::memset(page+offset+data.size(),0,clearTo-data.size());
        old.offset=offset;old.size=size;old.written=data.size();
        if (saved) *saved=unchanged;
        return std::max(data.size(),clearTo)-unchanged;
    }
};
}
