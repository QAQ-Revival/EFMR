#include "hud.h"
#include "unity.h"
#include "script/scripts.h"
#include <ostream>

namespace ef::uid {
CameraMask UnityScene::ui_camera_mask(bool hide) {
    if (!methods.cameraManager || !methods.addUiMask || !methods.removeUiMask) return CameraMask::Missing;
    // CameraManager is created per game session. Its UI camera uses the mask of
    // the last entry, so a later game entry still takes precedence over ours.
    auto manager=call(methods.cameraManager,nullptr);
    if (!manager) return CameraMask::Missing;
    auto owner=api.string_new("EFMR.HideHUD");
    if (!owner) return CameraMask::Failed;
    int nothing=0;
    Object args[]{owner,&nothing};
    // False only reports a duplicate add or an absent entry. Either way the
    // requested state holds.
    bool changed{};
    return flag(hide?methods.addUiMask:methods.removeUiMask,manager,changed,args)?CameraMask::Applied:CameraMask::Failed;
}

HudStatus HudVisibility::update(UnityScene &scene,bool hide,std::uint64_t now) {
    if (hide!=wanted) {wanted=hide;checkAt=0;}
    if (now<checkAt) return state;
    // While hidden, add again periodically. A new session starts with an empty list.
    checkAt=now+500;
    const auto result=scene.ui_camera_mask(hide);
    if (result==CameraMask::Applied) added=hide;
    if (hide) state=result==CameraMask::Applied?HudStatus::Hidden:
                    result==CameraMask::Missing?HudStatus::Unavailable:HudStatus::Pending;
    else state=result==CameraMask::Applied?HudStatus::Restored:HudStatus::Pending;
    return state;
}

void HudShortcut::configure(const Scripts &scripts,std::ostream &log) {
    cancel();
    reported=HudStatus::Idle;
    status.store(HudStatus::Idle);
    const auto &options=scripts.options();
    if (!options.valid) log<<"Native options unrecognised, keeping previous selection\n";
    key=options.hudKey;
    if (!enabled()) return;
    if (options.reloadKey==key || scripts.uses_single_key(key)) {
        log<<"HUD shortcut conflict key="<<key<<'\n';
        key.clear();
    } else log<<"HUD shortcut toggle key="<<key<<'\n';
}

void HudShortcut::sample(const Frame &input) {
    if (!enabled()) return;
    // Require a fresh press after focus returns.
    if (!input.focused || !input.pressed) {held=true;return;}
    if (input.pressed("escape")) hide.store(false);
    const bool down=input.pressed(key);
    // One chord, so modifiers count as they were when the key went down.
    if (down && !held && input.pressed(key+" no_modifiers") && !input.pressed("escape")) hide.store(!hide.load());
    held=down;
}

void HudShortcut::canvas(UnityScene &scene,std::uint64_t now) {
    const bool wanted=hide.load();
    if (wanted || visibility.owned()) status.store(visibility.update(scene,wanted,now));
}

void HudShortcut::report(std::ostream &log,bool unavailable) {
    if (!enabled()) return;
    const auto current=unavailable?HudStatus::Unavailable:status.load();
    if (current==reported) return;
    reported=current;
    constexpr const char *values[]={"idle","hidden","unavailable","restored","pending"};
    log<<"HUD camera "<<values[unsigned(current)]<<'\n';
}
} // namespace ef::uid
