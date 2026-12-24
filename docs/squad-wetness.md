# Squad material weather

EFMR applies these effects only to the four positions on the squad bar. Each member has its own material state. The map, other characters and UI models are outside the squad scan.

## Settings

The following keys belong in `efmr-options.ini`. Each defaults to `off` and may be omitted. `squad_wet_global` requires 1.1.0.263 or later. Leave that key out on older versions.

```ini
[native]
squad_rain=off
squad_wet=off
squad_wet_global=off
squad_snow=off
```

| Key | Material channel | Byte shift |
|---|---|---|
| `squad_rain` | `RainEffectIntensity` | 0 |
| `squad_wet` | `WetEffectIntensity` | 8 |
| `squad_wet_global` | `WetEffectGlobalIntensity` | 16 |
| `squad_snow` | `SnowEffectIntensity` | 24 |

Each channel takes a strength from 0 to 1 or `off`. Zero forces the channel to zero. `off` hands it back to the game. “Global” is the name of the second wetness channel on each member's material. It has the same four-member scope. The separate `rain` switch controls whether Mod [rain maps](materials.md#cutout-and-rain) participate. The [squad outline](squad-outline.md) also works independently.

## How the four channels combine

The character shaders (`HGRP/CharacterNPR`, its skin and hair variants) read one byte per channel, so the settings never overwrite each other. On screen they are not four separate effects:

* The two wetness channels give one value, the higher of them. `squad_wet` only counts below the character's water line (`WetEffectWorldSpaceHeight`, faded over 0.35 m), `squad_wet_global` counts everywhere.
* Rain and wetness draw one layer of water drops with the higher of the two strengths. Any rain above 0.01 makes the drops run; wetness alone leaves them still. With `squad_rain=1`, wetness makes no visible difference except a darker tone below the water line.
* Snow is drawn on top of that layer. It replaces the surface normal of the drops for diffuse light on the whole surface, and colour and roughness where snow has settled. Only the highlights of the drops remain.
* Each of the two layers is skipped below 0.01. Rain or wetness and snow together cost the character shader both.

Set the one channel for the look you want: `squad_rain` for rain, `squad_wet_global` for soaked characters, `squad_snow` for snow.

## The game's own writes

`WaterSensorComponent` ticks a rain, a snow and two wetness controllers for each character. Each writes its channel on every frame in which its own smoothed value changes, which rain and shelter keep doing. Up to version 1.1.0.277 the runtime restored its value four times a second, so the game's value showed on the frames in between and the drops changed between running and still.

From 1.1.0.278 the runtime hooks `EntityRenderHelperMaterialController.SetFloatToCustomPerDraw`, where all these writes end. For a channel that is set here, on a member of the squad, the game's write carries the setting instead. One write per member and channel and check goes through, so that renderers added meanwhile get the value; the others are dropped, as nothing would change. The value the game wanted is kept for the hand-back. Every other character and channel passes through unchanged. If the hook cannot be installed, the report shows `(game writes not held)` and the check four times a second remains.

## Observation and hand-back

The existing main-thread squad check runs about every 250 milliseconds after `CameraManager.TailLateTick`. It reads the selected members' environment words. Each channel is an unsigned normalized byte. EFMR checks its enum against the corresponding `CustomPerDrawDataChannelUtils` constant and subtracts `CHARACTER_PARAMS_CHANNEL_BIT_BIAS` (8) to verify the shift above. A missing or incompatible channel is skipped independently. A missing shared setter, mask or readable environment field disables the weather overrides.

* The runtime uses the helper's own `SetFloatToCustomPerDraw` for a single named channel and reads back the material controller. It skips values already in place. An unexpected byte change or failed readback suspends writes to that channel for the tracked member. It never writes the packed word directly.
* The first verified change retains the previous byte. The game's later writes to that channel replace it. If the byte changes in any other way, such as a reset of the material controller, the next check takes the newly observed value as its baseline before applying the override again. Changes to other channels do not invalidate this baseline. Reloading identical settings and moving the same member between slots retain the observations.
* Switching a channel off, leaving the squad or unloading a map releases only the affected overrides. The runtime restores the last value of the game only while the original helper and material controller are still available and the current byte matches the verified write. A different byte is left alone. If the value cannot be checked, the runtime skips the restore.
* Without the hook, observations are sampled: a change between checks can be missed, and a game write identical to the override cannot be distinguished.

## Report

The existing `Squad wetness` log line updates when state or counters change, at most once per ten-second statistics interval.

* `packed` shows the last readable environment word in hexadecimal per slot, or `-` without a reading. `pushes` counts member updates with a verified override write, `rewrites` counts updates that observed drift, and `returns` counts hand-backs that restored or retained a value. `failures` counts errors shared with the outline module.
* Each of `rain`, `wet`, `wetGlobal` and `snow` reports `off`, `pending`, `unavailable` or two slot masks. In each mask the four positions have weights 1, 2, 4 and 8. `slots:5` means slots 1 and 3 matched the requested packed value. `unavailable:2` indicates a missing or unverified reading on slot 2.
* Per-channel counters record the game's writes that carried or were covered by the setting (`held`, from 1.1.0.278), changes that bypassed them (`drift`, expected to stay near 0 from then on), verified restores (`restored`), newer values preserved at release (`kept`) and unverified hand-backs (`missed`). The line names missing interfaces and incompatible channels.

A matching material byte confirms only the readback. Actual appearance and texture availability in dry weather still require in-game checks.
