#pragma once
#include "close_view.h"
#include "il2cpp.h"

namespace ef::camera::close_view {
// Bind once on the attached discovery thread. All Unity calls and weak
// handle changes in update() run on the existing main camera callback.
bool connect(const uid::UnityApi &api,const il2cpp::Fields &fields,HMODULE game,void *domain);
void update(void *player,Vec3 camera);
void report(std::ostream &log);
}
