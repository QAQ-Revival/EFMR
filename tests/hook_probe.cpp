#include "game/il2cpp.h"
#include <sstream>
#include <string>

namespace {
using namespace ef::il2cpp;

int decide() {
    // Only a hook without a single call counts, and only once the witness reached the limit.
    if (never_called(0,quietLimit-1) || !never_called(0,quietLimit) || never_called(1,quietLimit*10)) return 1;
    return 0;
}

int once() {
    // A probe whose hook was never enabled stays silent.
    Probe idle{"A.Idle"};
    if (idle.quiet(quietLimit)) return 10;
    Probe p{"A.Tick"};
    p.hooked.store(true);
    if (p.quiet(quietLimit-1)) return 11;
    if (!p.quiet(quietLimit)) return 12;
    if (p.quiet(quietLimit*2)) return 13;
    Probe called{"A.Called"};
    called.hooked.store(true);
    called.hit();
    if (called.quiet(quietLimit*2) || called.count()!=1) return 14;
    return 0;
}

int report() {
    Probe p{"CameraManager.TailLateTick"};
    p.hooked.store(true);
    std::ostringstream log;
    report_quiet(log,"Free camera",p,quietLimit-1,"frames");
    if (!log.str().empty()) return 20;
    report_quiet(log,"Free camera",p,quietLimit,"frames");
    report_quiet(log,"Free camera",p,quietLimit+1,"frames");
    if (log.str()!="Free camera hook never called: CameraManager.TailLateTick after "+std::to_string(quietLimit)+" frames\n")
        return 21;
    return 0;
}
}

int main() {
    if (const int r=decide()) return r;
    if (const int r=once()) return r;
    return report();
}
