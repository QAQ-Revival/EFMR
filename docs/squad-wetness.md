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

## Observation and hand-back

The existing main-thread squad check runs about every 250 milliseconds after `CameraManager.TailLateTick`. It reads the selected members' environment words. Each channel is an unsigned normalized byte. EFMR checks its enum against the corresponding `CustomPerDrawDataChannelUtils` constant and subtracts `CHARACTER_PARAMS_CHANNEL_BIT_BIAS` (8) to verify the shift above. A missing or incompatible channel is skipped independently. A missing shared setter, mask or readable environment field disables the weather overrides.

* The runtime uses the helper's own `SetFloatToCustomPerDraw` for a single named channel and reads back the material controller. It skips values already in place. An unexpected byte change or failed readback suspends writes to that channel for the tracked member. It never writes the packed word directly.
* The first verified change retains the previous byte. If the game subsequently changes that channel, the next check takes the newly observed value as its baseline before applying the override again. Changes to other channels do not invalidate this baseline. Reloading identical settings and moving the same member between slots retain the observations.
* Switching a channel off, leaving the squad or unloading a map releases only the affected overrides. The runtime restores the last observed byte only while the original helper and material controller are still available and the current byte matches the verified write. A different byte is left alone. If the value cannot be checked, the runtime skips the restore.
* Observations are sampled. A change between checks can be missed, and a game write identical to the override cannot be distinguished. The saved value is the last observable baseline. The runtime has no independent source for the game's present weather intent.

## Report

The existing `Squad wetness` log line updates when state or counters change, at most once per ten-second statistics interval.

* `packed` shows the last readable environment word in hexadecimal per slot, or `-` without a reading. `pushes` counts member updates with a verified override write, `rewrites` counts updates that observed drift, and `returns` counts hand-backs that restored or retained a value. `failures` counts errors shared with the outline module.
* Each of `rain`, `wet`, `wetGlobal` and `snow` reports `off`, `pending`, `unavailable` or two slot masks. In each mask the four positions have weights 1, 2, 4 and 8. `slots:5` means slots 1 and 3 matched the requested packed value. `unavailable:2` indicates a missing or unverified reading on slot 2.
* Per-channel counters record external changes (`drift`), verified restores (`restored`), newer values preserved at release (`kept`) and unverified hand-backs (`missed`). The line names missing interfaces and incompatible channels.

A matching material byte confirms only the readback. Actual appearance, texture availability in dry weather, the interaction of the two wetness channels and possible flicker from game updates still require in-game checks.
