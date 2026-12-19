# Squad wetness

From version 1.1.0.257 the runtime can make the four characters of the squad wet, rainy or snowy in any weather, with the game's own character effects. No shader is replaced or added, and the scenery is unchanged.

## Settings

The strengths are set in `efmr-options.ini`, see [Native feature settings](visibility.md#native-feature-settings). These are the defaults; every key can be omitted:

```ini
[native]
squad_wet=off
squad_rain=off
squad_snow=off
```

Each key takes `off` or a strength from 0 to 1:

* `squad_wet`: the wet look of skin, hair and clothes.
* `squad_rain`: the rain running down the characters.
* `squad_snow`: snow settling on the characters.

`off` leaves that effect to the game, which sets it from the weather and from water as usual. A number replaces the game's value for the squad, so `0` keeps the squad dry even in the rain. The three keys are independent, and independent of the [squad outline](squad-outline.md): either one works with the other switched off.

These keys are unrelated to `rain=on|off`, which switches the rain maps of Mod materials (`material.rain`, see [Cutout and rain](materials.md#cutout-and-rain)). `squad_rain` sets how much rain the game shows on the characters; `rain` decides whether a Mod's own rain map takes part in it. With `squad_wet` or `squad_rain` a Mod author can check a Mod's rain map in dry weather.

## How it works

With every key `off`, the runtime calls nothing in the game for this feature. Once a strength is set it connects to the game code and, on the game's main thread after `CameraManager.TailLateTick` (shared with the free camera and the squad outline), checks the squad about four times a second:

* For each slot of the squad bar with a member, it calls the member's own `EntityRenderHelper.SetFloatToCustomPerDraw` with `WetEffectIntensity`, `RainEffectIntensity` or `SnowEffectIntensity` and the strength, for every renderer (`EntityVFXRendererMask.All`). It does so on every check, so a value that the game writes in between lasts at most a quarter of a second.
* When a member leaves its slot, the squad is loading, the world is gone (a map load, the title screen), or F10 changes or switches off a strength, the member gets `0` for each effect the runtime had set, through the same call. The game sets its own value again the next time its weather or water state changes, for example when it starts or stops raining or the character enters water. Until then a character in steady rain may look dry. A member whose renderers are already gone needs nothing.

The effect types and the renderer mask are read by name from the game. A missing game class, method, field or enum value after a game update leaves the wetness unavailable; the report lists what is missing.

## Report

The runtime log contains a `Squad wetness` line when the state or a counter changes, at most once per statistics interval.

* `active`, `waiting for Unity`, `starting`, `unavailable` or `off`; `(switched off)` when every key is `off`. `missing=` lists what the game lacks.
* `packed` shows for each of the four slots, in hexadecimal, the value in which the game's material controller packs the member's rain, wet and snow strengths, as read after the last push; `-` for no member. It changes with the strengths.
* `pushes` counts the members pushed, one per member and check.
* `rewrites` counts the checks that found a member's packed value changed since the runtime's last push, so the game wrote its own value in between. A count that grows about four times a second per member means the game writes every frame and the effect may flicker; a count that grows only when the weather or water changes means it writes on changes.
* `returns` counts the members handed back, and `failures` the errors from the game code that the runtime caught.
* `(no readback: …)` means the packed value cannot be read in this game version; `packed` and `rewrites` then stay empty, the strengths still apply.

## Known uncertainties

These need a check in the game. The runtime does nothing about them yet:

* In dry weather the game may not provide the rain and snow textures that these effects draw with; then `squad_rain` and `squad_snow` may show little or nothing while `packed` changes.
* Whether the game writes its own value every frame (`rewrites` tells).
* `WetEffectGlobalIntensity`, another wetness value of the game, is left to the game.
