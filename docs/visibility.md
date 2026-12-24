# Profile visibility

Settings apply when the native Vulkan runtime loads and on F10. The files live beside the runtime DLL. Leave a file absent to inherit the existing behaviour of that group. Use UTF-8 and at most 4096 bytes per file, including any BOM.

The existing `efmr-uid.ini` controls the numeric labels.

```ini
[uid]
watermark=hide
menu=inherit
card=inherit
```

Version 0.1.0.204 adds `efmr-names.ini`. Keeping the files separate allows earlier versions to read their original settings.

```ini
[names]
menu=hide
card=show
```

Each file needs all the keys shown for its section. A malformed file leaves the last valid selection for that group in effect. The other group can still reload.

* `inherit` releases changes made by the runtime and leaves legacy rules in effect.
* `hide` hides the identified label. A page can reuse its component. The runtime restores the saved visibility when ownership changes.
* `show` releases the runtime's hide and suppresses a matching legacy skip while the label is confirmed. Other mods or the game can still hide the label.

The runtime identifies nicknames through their page hierarchy. A personal profile takes priority over its enclosing pause menu. Unknown labels and the latency display stay untouched. The runtime reads node names and visibility state only. Verify each page before sharing a recording.

The numeric masks in `UID controls` assign 1 to the watermark, 2 to the pause menu UID, 4 to the card UID, 8 to the menu nickname and 16 to the card nickname. `confirmed` is the latest active set. `seen`, `hiddenReadback` and `restored` accumulate across page transitions with the same selection.

Version 1.1.0.238 extends `watermark=hide` to the panels named `WaterMarkGridPanel`, `WaterMarkCell` and `BottomNodeWatermarkUI`. These panels repeat the UID and have no single label to hide, so the runtime deactivates the active panels with these names. It searches again every 2 seconds and hides a panel that a page has reactivated. `show`, `inherit` and reloading reactivate only the panels that the runtime deactivated. `panels` in `UID controls` is the number of panels currently held hidden.

## Native feature settings

The runtime reads the optional `efmr-options.ini` file at startup and reload. The same byte limit applies. Omitted options use their defaults. An invalid file retains the entire previous selection.

```ini
[native]
reload_key=f10
capture_key=ctrl f8
skip_key=ctrl f9
hud_key=off
mods_key=f11
outline_key=off
menu=on
glow=on
rain=on
translucency=on
```

### Keyboard shortcuts

From 1.1.0.260, the six shortcuts above accept the following lower-case key names.

* Letters `a` through `z`, digits `0` through `9` and function keys `f1` through `f24`. Only `reload_key` can use `f10`.
* `left`, `right`, `up`, `down`, `home`, `end`, `insert`, `delete`, `prior` (Page Up) and `next` (Page Down).
* `numpad0` through `numpad9`, `add`, `subtract`, `multiply`, `divide`, `decimal` and `numpad_enter`.

Use one key per binding, with no leading zeros or `vk_` prefix. All except `reload_key` also accept `off`. Only `capture_key` and `skip_key` accept a `ctrl ` prefix with one space, for example `ctrl end`. Those two shortcuts require [hunting](draw-analysis.md#optional-capture) to be enabled. Skip also needs an exact draw filter.

Use the current reload key to apply a new one. References to F10 in this guide and the existing reload log lines refer to that operation. The default F10 works with or without modifiers. Other single keys require Shift, Ctrl and Alt to be up. After loading or returning to the game, release any held shortcut before using it. Hold the skip chord to keep skipping draws.

Reload always works, even if a script shares the key. For other single keys the first claimant wins in this order: script or enabled menu, HUD, mods, outline, capture, skip. `outline_key` takes part with the outline off as well (from 1.1.0.278). A Ctrl chord can share its main key with a single-key binding. If both hunting chords are identical, capture wins. Check the [hotkeys reply](control.md#hotkeys) for the actual conflicts. A mod's own chord can still respond alongside a Ctrl chord.

### HUD and mod visibility

`hud_key` hides the game interface on one press and restores it on the next. Holding the key does not repeat. Escape and reloading restore the interface. Focus loss keeps the selection.

The runtime adds its own entry, `EFMR.HideHUD`, with an empty mask to the game's list of UI camera culling masks (`CameraManager.AddUICamCullingMaskConfig`) and removes it to restore the interface. The UI camera uses the mask of the most recent entry. An entry that the game adds later therefore takes precedence until the game removes it, and the game's own fades continue unchanged underneath. Menus opened while the interface is hidden are also invisible. Input is unchanged. While hidden, the runtime adds the entry again every 0.5 seconds, because a new game session starts with an empty list. The runtime omits its own overlay while the entry is applied. `HUD camera` in the runtime report shows `hidden`, `restored`, `pending` after a failed call, or `unavailable` before the game has created its camera manager.

From version 1.1.0.246, `mods_key` hides every mod for a comparison with the unmodified game. A conflicting script, enabled menu or the HUD shortcut takes precedence, and the free camera gives up the same toggle or hold key. A press shows the game's original draws and the next press restores the mods. Holding, modifiers and focus behave as for the HUD shortcut. While hidden, no draw reaches the scripts, so replacements, skips, shader overrides, follow scaling and private passes all stop, and the native menus are neither painted nor given input. Mod scripts keep running each frame and saving their state, but their keys and menus see no keys pressed, so a selection cannot change out of sight. A held key is released as on focus loss. HDR output, the free camera, UID and HUD hiding, LOD0 lock and the radial blur switch are unaffected. F10 shows the mods again. The log records `Mods hidden`, `Mods shown` and `Mods shown after reload`.

From version 1.1.0.248, `menu_only` accepts `off` (default) or `on`. On, the keys of script `[Key…]` sections no longer respond, so only native menus and the [control pipe](control.md) change a mod's state. This also silences legacy script menus that are built from `[Key…]` sections. The runtime's own keys keep working: F10, `mods_key`, `hud_key`, the free camera and the keys that native menus declare, including their toggles and shortcuts. A script binding then no longer takes precedence over `mods_key`, `hud_key` or a free camera key. Presets that draws trigger are unaffected. The setting takes effect after F10.

The other switches affect native commands. Turning off the menu also disables its shortcuts and palette. Glow and rain can be disabled independently. Turning off translucency keeps nonzero draws opaque and preserves material cutouts. Legacy material and menu scripts retain their own controls.

Version 0.1.0.209 also accepts `proportions=on` (default) or `proportions=off`. Off selects [author-defined height and head defaults](skeleton.md#author-defaults) in participating packs without changing saved slider values.

Version 0.1.0.212 accepts `no_fade=on` (default) or `no_fade=off`. It is the default for the [per-draw fade rule](materials.md#camera-fade) of native materials. Off restores the game's instance fade on Mod draws whose shaders the module-wide edit leaves alone. A pack's own `material.no_fade` value and a legacy switch still take precedence. Earlier versions reject a file containing this key.

Version 0.1.0.216 accepts `radial_blur=on` (default) or `radial_blur=off`. Off removes the radial blur that skills and dashes add to the final image. The runtime recognises that variant of the game's last post-processing program when it is created and builds one extra pipeline without the blur taps. Every other step of that program, including grading, bloom and vignette, is unchanged. The switch takes effect at the next frame after F10. The log reports `Postfx radial_blur ready` once the variant has been seen. Depth of field and the game's own motion blur run as compute work and have no switch yet.

From version 1.1.0.244, `texture_max_size` accepts `off` (default), `1024`, `2048` or `4096`. It limits the longest edge of Mod textures that replace a material view of the game's own pixel shader. Such a DDS file starts at its first stored mip level that fits, so a 4096 texture with a full mip chain uploads from its 1024 level at `1024`. Nothing is decoded or resampled. Block-compressed levels keep at least 4x4 texels. A file whose own levels cannot reach the limit, a PNG or JPG, and an integer format load unchanged. Textures of custom passes, vertex views, compute dispatches, menus, overlays, glow, cutout and rain effects are always full size, since these may read texels by position. Scripts and texture checks keep seeing the file's own width, height and mip count. The reduced copy is cached separately, so a file also used in one of those places is uploaded twice. The setting takes effect after F10. `reducedImages` in the setup line of the log counts reduced uploads.

From version 1.1.0.256, `outline`, `outline_key`, `outline_color` and `outline_width` outline the squad with the game's own photo-mode effect. See [Squad outline](squad-outline.md).

From version 1.1.0.257, `squad_rain`, `squad_wet` and `squad_snow` control material effects on the four squad members. Version 1.1.0.263 adds `squad_wet_global`, a separate wetness channel on those same materials. Each defaults to `off`. The separate `rain` switch controls Mod rain maps. See [Squad material weather](squad-wetness.md).
