#pragma once
#include "efmi/resources.h"
#include <unordered_map>

namespace ef {
// CPU-posed meshes bind their previous-frame positions on another binding
// with a copy of the position layout. When a script replaces the current
// positions only, motion vectors would compare the Mod's positions with
// the game's old ones. Supply this mesh's own script result from the last
// frame instead. Without one unambiguous result, keep the game's stream.
struct HistoryStreams {
    struct Key {
        u32 hash{},first{},count{},drawFirst{},drawCount{},stride{};
        int32_t base{};
        bool operator==(const Key &) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key &k) const {
            return crc32c(&k,sizeof(k));
        }
    };
    struct Stream {
        uint64_t serial{},offset{};
        bool operator==(const Stream &) const = default;
    };
    struct Instance {
        Stream position,history;
        bool operator==(const Instance &) const = default;
        // A new instance can be drawn before the returning one. Accept
        // either a stable pair or the game's rotation of vb0 into vb3.
        bool follows(const Instance &prior) const {
            return *this==prior || history==prior.position;
        }
    };
    struct Entry {
        View positions;
        Instance instance;
        bool ambiguous{};
    };
    std::unordered_map<Key,Entry,KeyHash> current,previous;
    u32 frame{};

    // Every attribute of the copy repeats one of the source binding.
    template<class Attributes>
    static bool mirrored(const Attributes &attributes,u32 copy,u32 source) {
        bool any=false;
        for (const auto &a:attributes) {
            if (a.binding!=copy) continue;
            bool found=false;
            for (const auto &b:attributes)
                found|=b.binding==source && b.offset==a.offset && b.format==a.format;
            if (!found) return false;
            any=true;
        }
        return any;
    }
    // Both views read the same version of the same bytes.
    static bool same(const View &a,const View &b) {
        return a.data && b.data && a.data->bytes && a.data->bytes==b.data->bytes &&
            a.offset==b.offset && a.size()==b.size();
    }
    // Records this frame's positions and returns last frame's result for
    // the same mesh, or an empty view. A second game instance of the mesh
    // in either frame makes the history unknown.
    View exchange(u32 now,const Key &key,Instance instance,const View &positions) {
        if (now!=frame) {
            if (now==frame+1) previous=std::move(current);
            else previous.clear();
            current.clear();
            frame=now;
        }
        auto [entry,added]=current.try_emplace(key,Entry{positions,instance});
        if (!added) {
            if (entry->second.instance!=instance) entry->second={{},instance,true};
            else if (!entry->second.ambiguous) entry->second.positions=positions;
        }
        if (entry->second.ambiguous) return {};
        auto found=previous.find(key);
        if (found==previous.end() || found->second.ambiguous || !instance.follows(found->second.instance) ||
            found->second.positions.size()!=positions.size()) return {};
        return found->second.positions;
    }
};
}
