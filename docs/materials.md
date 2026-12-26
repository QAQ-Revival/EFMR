# Native material entries

Version 1 supports diffuse, light and normal textures with optional emission, cutout and rain maps. The runtime reads `ef-vulkan.mod` in an enabled Mod directory. Keep the existing scripts beside their native counterparts when distributing a Mod for multiple backends.

```ini
version = 1
requires = base-textures
entry = body.ini
entry = misc/face.ini
```

This example selects `body.efvk` and `misc/face.efvk` together. An entry keeps the logical INI name for implicit namespaces, explicit includes and ordering. Its assets stay relative to the script directory. A native-only package may omit the corresponding INIs.

The loader compiles all named scripts before selecting them. Missing or disabled files, duplicate entries, unsupported capabilities and compilation errors leave the group on the legacy path. The usual sibling `.vkini` takes priority over `.ini` there. Other INIs still load, including shared helpers and the scripts of other characters. A nested manifest owns its own directory. See `nativeEntries`, `fallbackPacks` and warnings in `efmr.log` after startup or F10.

## Translucent geometry

Declare `translucent-draws` alongside `base-textures` in the manifest and use the command in place of the indexed draw. Native packs need only the mask texture. The runtime supplies the opacity and composition shaders.

```ini
[TextureOverrideFabric]
hash=11223344
handling=skip
drawindexed.translucent=96,0,0,1,ResourceOpacity,3,0
drawindexed.translucent=24,96,0,0.5

[ResourceOpacity]
filename=textures/opacity.dds
```

The first four arguments are index count, first index, signed base vertex and opacity. Each accepts a scalar expression. Opacity at or below zero omits the draw. Values above one clamp to one. A full opacity draw without a mask is an ordinary indexed draw.

The optional group specifies a named texture, a literal RGBA channel from 0 through 3 and a literal inversion flag of 0 or 1. The mask multiplies opacity for this draw only. Any bound material cutout still applies. Use `handling=skip` at the owning override to replace the original mesh once.

The runtime recognizes the skinned forward passes from their vertex and fragment interfaces. It keeps an opaque draw until [depth-copy validation and composition](draw-analysis.md#depth-copy-composition) succeed. Recognized shadow passes apply the same mask with per-pixel dithering and keep the game's distance fade. Unrecognized passes, unavailable mask resources and unsupported pipelines keep the ordinary mesh. A new manifest can coexist with legacy EFM TTL callers in other packages.

## Splitting large entries

Add `entry-parts` to the manifest to assemble multiple UTF-8 source files under one logical entry. List the parts directly below their entry in reading order.

```ini
version = 1
requires = base-textures, menu, entry-parts
entry = Menu.ini
part = Menu.parts/images.efpart
part = Menu.parts/layout.efpart
part = Menu.parts/actions.efpart
```

The entry file supplies the namespace and asset directory. A part can continue a section on a new line. Parts are never selected independently and cannot cross package boundaries or change the namespace. A missing, disabled, repeated, empty or invalid part leaves the package on its legacy path.

Use `python -B tools/entry_parts.py Menu.efvk preview` to partition a file without modifying it. The inactive manifest fragment only describes the split. Keep the original capabilities and other entries when merging it into a package.

## Applying textures

Immutable textures can share one GPU allocation across hard links and byte-identical copies. The runtime checks file identity first. For independent files up to 512 MiB it samples short windows and compares every byte of a candidate against a verified source. On volumes without a change journal it uses a full SHA-256 digest. This work happens on a cache miss. Explicit colour formats and reduced mip chains keep separate entries. After F10 each path must pass its own validity check. A shader write gets a private texture.

Inside an `.efvk` draw callback, stage the textures for one material and apply them together.

```ini
material.diffuse = ref ResourceOutfitColor
material.lightmap = ref ResourceOutfitLight
material.normal = ref ResourceOutfitNormal
material = textures
drawindexed = 300, 0, 0

material.diffuse = ResourceTrim
material = textures
drawindexed = 60, 300, 0
material = clear
```

All three fields accept a resource, pool element, game pixel texture or `null`. They retain the source view and mip chain. Use sRGB views for colour authored in sRGB and linear views for light and normal data. The renderer resolves the roles on a recognised game pass. An unrecognised role keeps the game binding.

Applying textures replaces the previous selection and empties the pending fields. The second draw above uses just the trim override. An emitted draw keeps its own resource versions. Clearing the material discards pending and active overrides. The caller's next indexed draw starts empty, including after a script failure.

## Emission

Declare `requires = base-textures, glow` for a package that uses emission. Each value accepts a script expression. The following example completes a hue cycle in six seconds and reads the strength from a menu variable.

```ini
material.glow = ResourceEmissive
material.hue = time * 60
material.intensity = $strength
material = effects
drawindexed = 300, 0, 0
material = effects
```

| Field | Default | Meaning |
| --- | --- | --- |
| `glow` | `null` | Colour texture with coverage in alpha |
| `hue` | 0 | Rotation in degrees |
| `saturation`, `value` | 0 | Additive HSV offsets in percentage points |
| `mix` | 1 | Fraction of the three HSV offsets to apply, clamped to 0–1 |
| `intensity` | 1 | Linear emission multiplier |

`material = effects` snapshots the pending map and parameters, then resets them to their defaults. Applying again with no pending map turns emission off. Base textures remain active. A captured packet uses a dedicated SPIR-V variant with a 16-byte parameter block. Legacy draws can still select their own ShaderRegex pipeline in the same scene.

The main two-target pass needs a two- or four-component floating-point UV at location zero and a four-component colour output at location zero. The variant reads the first mip at repeating UVs. On covered pixels it writes the adjusted RGB multiplied by coverage and intensity, preserving game alpha and other outputs. Zero coverage preserves the original pixel. Unsupported shaders keep their original shading. Restart the game when first enabling glow so existing pipelines can acquire the variant.

## Checking a package

Build `ef_audit` with GPU tests enabled and run `ef_audit.exe <Mods> --material-probe` on a trusted fixture. The probe runs compute shaders and counts texture bindings in emitted packets using synthetic main-pass slots. Compare the same fixture with and without its manifest. The per-pass `packetCRC` covers draw ranges, texture names, dimensions, formats and emission parameters. It excludes pixel data. The probe cannot verify the game's slot assignment or final pixels.

## Cutout and rain

From 0.1.0.85, add `cutout` or `rain` to `requires` when using the corresponding maps. A package using all four capabilities declares `requires = base-textures, glow, cutout, rain`.

```ini
material.diffuse = ResourceCoat
material.rain = ResourceCoatWater
material = textures
material.cutout = ResourceCoatMask
material.glow = ResourceCoatLight
material = effects
drawindexed = 300, 0, 0
material = clear-effects
material = clear-textures
```

`material.cutout` follows the FXMap coverage rule. A texel with alpha below 1 discards the fragment before the game's shading, using repeating UV0 and the first mip. A shadow, depth or motion pass can use the same mask without emission. The pass needs a fragment stage with a recognised UV input. Forced early fragment tests cannot reliably discard earlier depth writes and keep the original pipeline. The log counts unsupported cutout draws as `unavailableCutouts`.

`material.rain` applies with the base textures. On a recognised three-plane projection, the runtime replaces the image used exclusively by the three samples. For animated drops, the shader reads the same image twice with different offsets. The native variant redirects the first load only, retaining the game's second lookup and sampler. Unrecognised patterns keep the game texture. The log separates `rainMaps`, `rainSamples` and `unavailableRain`. Check the result in wet weather before migrating a package. From version 1.1.0.257, `squad_wet` and `squad_rain` in `efmr-options.ini` make the squad wet in any weather for this check, see [Squad wetness](squad-wetness.md).

`clear-effects` and `clear-textures` clear the active group while preserving any newly staged values. To clear both groups and their pending values use `material = clear`. Restart after first enabling a capability that changes shader variants. F10 reloads scripts and textures on existing pipelines.

## Reading and restoring materials

Declare `material-state` from 0.1.0.86 for callbacks that read staged fields or temporarily replace another material. Texture reads return the pending view by reference. Numeric reads use the pending value or its default. Applying a group resets its pending fields.

```ini
material.diffuse = ResourceHat
ResourceSavedHat = ref material.diffuse
material = textures
material = save
material.glow = ResourceTrim
material.intensity = 4
material.intensity = material.intensity * $pulse
material = effects
drawindexed = 120, 0, 0
material = restore
drawindexed = 60, 120, 0
```

`save` and `restore` preserve the pending fields and both active groups. Use `save-active` with `restore-active` when a nested command should keep its changes to pending fields. Both forms nest in reverse order within one caller draw, including its post commands. Unpaired or mismatched operations fall back to the original draw. Neither form restores vertex buffers, ordinary game texture slots, or script variables.

## Overriding a single active field

From 0.1.0.88 declare `active-material` when directly reading or changing an applied value. The conditions `material.main` and `material.shadow` select recognised two- and five-target material passes. Both are false on unknown passes. They do not require an external shader filter.

```ini
if material.main
    material = save-active
    material.active.diffuse = ResourceAlternate
    material.active.textures_enabled = 1
    drawindexed = 120, 0, 0
    material = restore-active
endif
```

This example also needs `material-state` for the save and restore pair. The `active.` prefix selects the applied version of any named texture. Updates preserve other slots and pending assignments. The two enable flags `textures_enabled` and `effects_enabled` can suspend an applied group without clearing it. Direct writes leave the current flag alone. Applying a complete group enables it.

The applied numeric fields have already been mixed. `hue_turns` is measured in full rotations and `saturation_offset` and `value_offset` are in units of one, so an offset of 0.1 adds ten percentage points. `intensity` remains a linear multiplier. The `glow`, `rain`, `cutout` and `discard` capability checks still apply to active texture assignments.

## Camera fade

The runtime removes recognized screen-space camera dithering at shader creation, including game draws without a Mod entry. The same code is used for subsequent material and vertex overrides. Texture cutouts, zero alpha and independent discard tests remain active. The interval log reports distance, opacity and coverage edits under `visible modules`.

Declare `camera-fade` in `requires` to request the additional per-draw fade rule. The value can come from a key, a preference or a menu variable.

```ini
material.no_fade = $keep_visible
drawindexed = 300, 0, 0
material = clear
```

Zero leaves the module-wide behavior in effect. A nonzero value additionally suppresses the recognised instance-based dither test on compatible main and shadow passes. Both material save modes preserve this override. Clearing the material restores the default.

Without an explicit value the default comes from an existing RabbitFX switch bound directly to the pass's `w172`, when one is loaded. From 0.1.0.212 the [`no_fade` preference](visibility.md#native-feature-settings) supplies it otherwise, so native packs no longer need RabbitFX for this. The preference covers the same passes as the legacy rules. These are material passes with two or five colour targets, and depth or single-target passes in which the instance fade itself is recognised. Declaring `camera-fade` is only needed to set `material.no_fade`.

The renderer checks the pixel coordinate source, noise calculation, instance parameters and consumers of each dither condition. A separate texture-driven coverage decision retains the zero-coverage test. The interval counter `nativeNoFade` counts additional per-draw variants.

## Face shadow discard

The `discard` capability in 0.1.0.88 enables nonempty `material.discard` bindings. Apply them with `material = textures`. The runtime looks for an exclusive red-channel sample used by the game's five-target face shadow pass and keeps its sampler, bias and threshold. Unsupported passes, including ambiguous screen-space fades, keep the original image. Inspect `discardMaps` in the runtime log. An explicit null in a pending discard field is also supported under the older `material-state` contract.

Run `ef_audit.exe <Mods> --shadow-probe` to check packet selection with synthetic five-target bindings. This verifies script behaviour separately from identifying the actual game shader.
