# Squad outline

From version 1.1.0.256 the runtime can outline the four characters of the squad with the outline effect of the game's own photo mode. No shader is replaced or added: the game draws its own effect material on the characters' renderers.

## Settings

The outline is set in `efmr-options.ini`, see [Native feature settings](visibility.md#native-feature-settings). These are the defaults; every key can be omitted:

```ini
[native]
outline=off
outline_key=off
outline_color=FFFFFF
outline_width=0.06
```

* `outline`: `on` outlines every member of the squad. With `off`, the runtime loads nothing, creates nothing and does not look at the squad.
* Set `outline_key` to a [single key](visibility.md#keyboard-shortcuts) to hide the outline on one press and show it on the next. `off` (default) binds no key. A press with Shift, Ctrl or Alt is ignored, and holding the key does not repeat. Reload, scripts, enabled menus, `hud_key` and `mods_key` take precedence. The log then shows `Outline shortcut conflict key=f8`, otherwise `Outline shortcut toggle key=f8`. While the outline is on, the free camera gives up the same toggle or hold key. Reloading shows the outline again.
* `outline_color`: six hexadecimal digits, red, green and blue. The effect keeps its own opacity.
* `outline_width`: the effect's `_OutlineWidth`, above 0 and up to 1. 0.06 is the game's own width.

### Per-slot colour and width

From 1.1.0.262, append a squad position from 1 to 4 to either setting to override it in that slot. Omit a setting or use `inherit` to follow its global value. Colour and width inherit separately. The following example makes the first slot blue at the global width and gives the fourth slot a wider outline in the global colour.

```ini
[native]
outline=on
outline_color=FFFFFF
outline_width=0.06
outline_color_1=4080FF
outline_width_1=inherit
outline_color_4=inherit
outline_width_4=0.10
```

Reload to apply changes. The style belongs to the squad position. When a new character takes that position, its private material receives the same style. `outline_key` still toggles the entire squad. Invalid settings retain the last accepted configuration.

## How it works

The runtime needs the game world. Once `outline=on` it connects to the game code and, on the game's main thread after `CameraManager.TailLateTick` (shared with the free camera, which runs first), checks the squad about four times a second:

* It loads the game's photo-mode outline effect, `p_fxgp_common_char_outline_01_nofade_asset`, once, and keeps the effect's material.
* For each slot of the squad bar with a member, it makes a private copy of that material, sets the colour and width, and adds the copy to the member's renderers through the member's `EntityRenderHelperMaterialController.AddMaterialToAllRenderer`, with the renderer mask the effect itself uses. It keeps the handle that the game returns.
* When a member leaves a slot, the squad is loading, the world is gone (a map load, the title screen), the outline is hidden or switched off, or F10 changes the settings, it removes exactly its own handles with `RemoveMaterialFromAllRenderer` and destroys its copies. Other effects of the game on the same characters, including the photo-mode outline itself, keep their handles. If a character's renderers are already gone, there is nothing to remove and the copy is destroyed. If a removal fails, the copy is left to the game, not destroyed.
* Switching the outline off also releases the effect. If the game unloads the effect between maps, it is loaded once more.

A missing game class, method, field or enum value after a game update leaves the outline unavailable as a whole; the report lists what is missing. From version 1.1.0.257, what only the outline needs leaves the [squad wetness](squad-wetness.md) working, and the outline line then shows `active` with `missing=` and attaches nothing. A failed load of the effect is reported once with the step that failed and not retried until F10.

The runtime is never unloaded while the game runs; closing the game ends everything.

## Report

The runtime log contains a `Squad outline` line when the state or a counter changes, at most once per statistics interval.

* `active`, `waiting for Unity`, `starting`, `unavailable` or `off`; `(switched off)` when `outline=off`. `missing=` lists what the game lacks.
* `asset` is `none`, `loading`, `ready` or `failed`. A failure names its step in parentheses: `load error` (the game's loader reported an error), `load timeout` (not loaded after 30 seconds), `load call` or `load state` (the loader threw), `no asset`, `asset type`, `no effect data` or `no material`.
* `slots` lists the game's handle for each of the four slots, `-` for none. A number means the outline is attached to that slot.
* `hidden` is 1 while `outline_key` hides the outline.
* `loads` counts the loads of the effect, `attaches` the outlines added, `removals` the outlines removed, `refusals` the adds the game refused (a negative handle; not retried for the same character), and `failures` the errors from the game code that the runtime caught.

## Known uncertainties

These need a check in the game. The runtime does nothing about them yet:

* Characters of a Mod: the outline is a draw of the game's own mesh with the effect's shader. Whether it follows the Mod's mesh or the original body depends on how the Mod's native entries treat that extra draw.
* Together with the photo mode's own outline on the selected character, both outlines are drawn.
* The effect may not write motion vectors; a moving outline may smear slightly with DLSS or frame generation.
* That the four slots match the squad bar from left to right.
