#pragma once
#include <array>
#include <atomic>

namespace ef::world {
// CameraManager.TailLateTick runs once per frame of the game world, on the
// game's main thread, after the game's own late tick. One hook serves every
// module that works there. Each listener runs after the game's tick, in
// slot order, whichever module installed the hook first.
enum Slot : unsigned {Camera,Squad,SlotCount};
using Listener=void (*)(void *manager,float dt);
using Original=void (*)(void *,float,const void *);

struct Dispatch {
    std::atomic<Original> original{};
    std::array<std::atomic<Listener>,SlotCount> listeners{};
    void run(void *self,float dt,const void *method) const {
        if (const auto tick=original.load(std::memory_order_acquire)) tick(self,dt,method);
        for (const auto &listener:listeners)
            if (const auto f=listener.load(std::memory_order_acquire)) f(self,dt);
    }
};

// Hooks the generated entry of TailLateTick once, then registers the
// listener of the slot. Returns whether the hook is enabled on that entry.
// Any thread; modules connect on threads of their own.
bool attach(void *entry,Slot slot,Listener listener);
}
