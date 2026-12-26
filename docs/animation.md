# Script animation playback

The [control channel](control.md) lists the animation tracks in the current script generation. A player can pause a track, play it or change its speed from 0.1× to 4×. Pausing holds the current pose. Changing speed preserves the current position. Playing a track resumes its clock and selects it in its group.

## Existing scripts

A script under the Mods directory that reads `time` or `frame_number` in an expression gets one track named after its file. Joined entry parts share their entry's track. Until someone changes playback, those expressions see their ordinary values. Each file has its own clock, including files with the same namespace.

Playback affects every direct read of those two operands in that file. This can include UI timers or other script logic. Framework clocks, key delays, menu tooltips and other files keep their own timing. A counter advanced by an assignment such as `$i=$i+1` still advances on each execution. EFMR does not infer the meaning of such assignments or control the game's animation system.

## Author-defined tracks

Add `animation` to the capabilities in `ef-vulkan.mod`. For example, a pack driving [position shape keys](skeleton.md#position-shape-keys) can use this manifest.

```ini
version=1
requires=base-textures,shape-keys,animation
entry=body.ini
```

Add track sections to `body.efvk`. Declaring tracks leaves the file's ordinary `time` and `frame_number` operands alone. Bind each output to a separate nonpersistent variable in the file's namespace.

```ini
[NativeAnimationIdle]
name=Idle
group=example.outfit.body
active=$idle
time=$idle_seconds

[NativeAnimationStretch]
name=Stretch
group=example.outfit.body
active=$stretch
time=$stretch_seconds
frame=$stretch_frame

[NativeAnimationHair]
name=Hair
time=$hair_seconds
```

Use the activity flags in your animation weights. This example goes in the draw command list, with the base and target buffers already declared.

```ini
$idle_weight=$idle * (1 - abs(($idle_seconds % 2) - 1))
$stretch_weight=$stretch * (1 - abs(($stretch_seconds % 2) - 1))
shape=ResourceOut,ResourceBase,ResourceIdle,$idle_weight,ResourceStretch,$stretch_weight
```

* Each track requires `time`, `frame` or both. The first presented frame starts both at zero. The runtime advances seconds by elapsed time times speed, and frames by speed per presentation. The frame output uses whole frames and retains the fraction internally.
* The runtime publishes the outputs before `[Present]`. They can drive several meshes, shape weights and material parameters. Leave the outputs under runtime control.
* A `group` requires `active`. The first track loaded in a group starts active. Playing another gives it an activity value of 1, sets the old one to 0 and freezes the old clock. Pausing leaves the selected track active. An ungrouped track runs independently.
* Group names are shared across scripts and ignore ASCII letter case. Use a distinctive name to avoid conflicts with other authors. The script decides which outputs to suppress when a track is inactive.
* `name` must be unique within the source file. By default EFMR uses the lowercase section suffix or, for `[NativeAnimation]`, the filename.

F10 preserves playback for tracks with the same relative source path, name and group, including the selected member of a group. If that member disappears, the first remaining member starts active. Untouched automatic clocks continue to follow the runtime's normal reload behaviour. Playback controls last for the current session and do not change saved outfits.
