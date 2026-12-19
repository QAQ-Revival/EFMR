#include "world_tick.h"
#include <MinHook.h>
#include <mutex>

namespace ef::world {
namespace {
// The loader pins the runtime for the process lifetime: never destroyed.
Dispatch &dispatch() {static auto *d=new Dispatch;return *d;}
void detour(void *self,float dt,const void *method) {dispatch().run(self,dt,method);}
}

bool attach(void *entry,Slot slot,Listener listener) {
    static std::mutex guard;
    static void *hooked{};
    std::lock_guard lock(guard);
    auto &d=dispatch();
    if (!hooked) {
        if (!entry) return false;
        void *next{};
        if (MH_CreateHook(entry,reinterpret_cast<void *>(&detour),&next)!=MH_OK) return false;
        d.original.store(reinterpret_cast<Original>(next),std::memory_order_release);
        if (MH_EnableHook(entry)!=MH_OK) {
            MH_RemoveHook(entry);
            d.original.store(nullptr,std::memory_order_release);
            return false;
        }
        hooked=entry;
    } else if (entry!=hooked) return false;
    d.listeners[slot].store(listener,std::memory_order_release);
    return true;
}
}
