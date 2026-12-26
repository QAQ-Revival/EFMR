# Native merged skeletons

A native pack can declare `requires=base-textures,skeleton` in its `ef-vulkan.mod`. Keep the existing legacy entries for earlier runtimes. A missing remap, invalid component range, overlapping components or an undeclared capability rejects the native group. This feature is independent of the legacy Core script files.

```ini
[NativeSkeletonBody]
bones=2
instances=2
component=0,2,ResourceRemap,identity

[ResourceRemap]
type=Buffer
format=R16_UINT
filename=reverse.buf

[TextureOverrideBody]
hash=12340000
match_index_count=3
handling=skip
skeleton=NativeSkeletonBody,0,0,$slot,0,vs-cb2,vs-t0,1
vs-cb2=ref skeleton.config
vs-t0=ref skeleton.palette
drawindexed=3,0,0
```

Each `component` gives an offset and count in bones, followed by one mapping per LOD starting at zero. Use `identity` for sequential indices. The map contains one unsigned 8-, 16- or 32-bit source bone index per destination bone. Multiple components may reuse the same source table.

The `skeleton` command takes the layout, zero-based component, source LOD, resolved instance slot, draw record index, input configuration, matrix source and an optional scale. The example assumes the owner already set `$slot` for the selected actor. Use a negative value for unknown identity. An unresolved identity, invalid LOD or invalid matrix range leaves the original draw in place.

* For a rolling source, bind `skeleton.config` to the chosen instance CB and `skeleton.palette` to the matrix stream. The config describes one selected record. Emit that instance with a zero-based instance index.
  When the vertex and pixel shaders share both bindings and the instance uses direction matrices, EFMR preserves the three original rows before each pose in a private draw buffer. The bound config addresses that buffer. Script reads of `skeleton.palette`, `skeleton.current` and `skeleton.history` keep their original row numbering, including for head adjustments.
* For an inline source, use `constant` in place of `vs-t0` in the command. Supply the selected CB region and use draw record index zero. Bind `skeleton.config` to the same CB slot to provide four header rows followed by the merged current pose.
* `skeleton.current` and `skeleton.history` expose row offsets in float4 rows. `skeleton.lod` reports the most detailed LOD selected for either pose. Current and history are tracked independently for each component, slot and frame. A later pass can fill a missing pose or improve its LOD without replacing a better pose on the other side.

Keep identity resolution, outfit state and mesh selection separate. This feature does not force an LOD or select a character from a buffer hash alone.

## Weighted rolling palettes

Declare `weighted-bones` alongside `base-textures,skeleton` for a layout whose components can write non-contiguous destinations. Use a separate layout for each independent palette. The caller supplies the instance slot. The runtime keeps each slot's current and history poses separate.

```ini
[NativeSkeletonVariant]
bones=3
instances=2
mesh_scale=1.2
weighted=0,0,2,2,ResourceNearWeights
weighted=1,0,bind

[ResourceNearWeights]
type=Buffer
format=R32_FLOAT
filename=near.buf

[TextureOverrideVariant]
hash=12340001
match_index_count=6
handling=skip
skeleton=NativeSkeletonVariant,0,0,$slot,$record,vs-cb2,vs-t0,$bodyScale
vs-cb2=ref skeleton.config
vs-t0=ref skeleton.palette
drawindexed=6,0,0
```

The fields after `weighted=` select a component and LOD, then give the row count, source bone count and table resource. Each row starts with a zero-based target bone stored as a float. The remaining floats are weights in source bone order. Only positive weights contribute. They keep their authored magnitudes. A table with two source bones uses twelve bytes per row. Each target has one supplier at a given LOD. Another LOD may assign it to a different component.

Use `bind` in place of the final three fields to select existing matrices without importing any. The component and LOD must be declared. The script can pass a complete configuration array and its record index or a single 256-byte record and index zero. Both cases preserve the original configuration and remap only the active matrix offsets in the private copy.

The runtime chooses the lowest available LOD number per target bone and pose in a frame. `mesh_scale` defaults to one and affects only the matrix basis. The final import argument scales the whole matrix, including translation. Use the same positive body scale throughout a slot in a frame. The compatibility default for a non-positive body scale is one.

## Spatial identity

An entry with both `skeleton` and `spatial-identity` can set `identify=3,0.125,3,1,255` in its skeleton section. In order, the fields specify the number of distinct component bits, spatial cell width, search radius in cells, expiry in missing game frames and identification timeout in frames. Use a layout with enough components to meet the threshold. The default layout supports up to 32 slots.

Pass `auto` in place of the explicit slot for every import on this layout. For example, `skeleton=NativeSkeletonBody,0,0,auto,0,ResourceOriginalConfig,ResourceOriginalMatrices` selects the first record. Retain both original source views until all instances have been emitted. Read `skeleton.slot` to address per-instance data. For a rolling input the runtime considers all positions in the incoming batch before selecting any one record. A constant input represents a single instance.

The first observation stays on the original path. Insufficient evidence, overlapping instances, equal-distance matches and full pools also keep the entire original draw. On slot reuse the runtime clears both poses before emitting a new snapshot. No positions are written to the diagnostics log.

When the inline matrix buffer and the instance record are separate, declare `identity-config` alongside `skeleton` and `spatial-identity`. Use `auto` and pass the original instance view after the scale.

```ini
skeleton=NativeSkeletonBody,0,0,auto,0,vs-cb4,constant,1,vs-cb2
vs-cb4=ref skeleton.config
```

This reads the three position coordinates at byte 48 of each 256-byte record relative to the selected view. The matrix buffer retains its own header. A missing or truncated identity view keeps the original draw. Omitting the ninth field keeps the existing single-source behaviour.

### Identifying an actor without a pose

Rigid components can declare `identity-only` in addition to `skeleton` and `spatial-identity`. Use `identify` in place of the matrix source. The lookup shares the layout's instance pool with the parts that supply poses.

```ini
skeleton=NativeSkeletonBody,0,0,auto,0,vs-cb2,identify
$outfit_slot=skeleton.slot
```

If a rigid part has no bones in the palette, include `identity-components` in the manifest along with `skeleton`, `spatial-identity` and `identity-only`. In the existing skeleton section declare one additional ID and LOD count per rigid part.

```ini
identity_component = 6,4
identity_component = 7,4
```

With six pose components numbered 0 through 5, this adds independent identity evidence for IDs 6 and 7 at LODs 0 through 3. These IDs only work with the `auto` and `identify` form. Each ID consumes one evidence bit regardless of how many LODs are seen. Duplicate, overlapping or out-of-range declarations invalidate the native pack. Pose component numbers, palette size and bind corrections are unchanged. Undeclared parts, invalid LODs and unresolved instances keep the original draw for the whole batch.

### Larger identity pools

Add `wide-identity` to the manifest and `identity_bits = 64` to a spatial skeleton section to support up to 64 slots and 64 independent component IDs (0 through 63). Keep the actual `instances` count. For example, a layout with 40 slots can use `instances = 40`. Both pose components and rigid-only components contribute distinct evidence, including IDs 0 and 16. The setting applies per layout. Without it, the original 32-slot limit and low-four-bit component counting remain in effect.

### Auxiliary geometry and shared draws

Add `identity-query` with `skeleton` and `spatial-identity`. These commands query an existing spatial layout. They always inspect the original vertex constant buffer, even after a script rebinds it. The second argument accepts a direct slot such as `vs-cb2` or a dynamic slot such as `vs-cb[$config]`.

```ini
skeleton.lookup = NativeSkeletonBody,vs-cb2,$record,$actor
```

The lookup takes a zero-based record index in the incoming instance array. It writes a confirmed slot or `-1` to a nonpersistent variable. It adds no evidence, does not move or refresh a track, and does not change the current pose or suppress a draw. It compares all records to reject overlapping claims.

### Importing a single confirmed record

When a script already draws another form in the same batch, add `identity-confirmed` alongside `identity-query` and select `confirmed` in place of `auto`. The script owns the other records and the decision to skip or keep the caller.

```ini
skeleton.lookup = NativeSkeletonBody,vs-cb2,$record,$actor
if $actor >= 0
    skeleton = NativeSkeletonBody,0,0,confirmed,$record,vs-cb2,vs-t0
    vs-cb2 = ref skeleton.config
    vs-t0 = ref skeleton.palette
    drawindexed = 6,0,0
endif
```

The most recent lookup in this draw must have succeeded for the same layout and ordinal. A new lookup replaces the previous result even if it fails. The VM checks the original buffer generation, byte window, root position, slot generation and competing claims again. Editing `$actor` cannot select a different slot. The import adds no evidence for any record. A failed ordinary import cancels the entire override, including any earlier draws. The single-record inline CB3/4 rules below also apply.

### Routing a shared mesh

For one index range shared between packages, register one callback per eligible layout in the pre phase. Leave the original draw and skip decisions to the router. Use the same source slot in all participants.

```ini
[TextureOverrideShared]
hash = 1234abcd
match_index_count = 9
if $enabled
    skeleton.route = NativeSkeletonBody,vs-cb2,$record,$actor,CommandListPart
endif

[CommandListPart]
draw = from_caller
```

After matching the pre lists, the runtime resolves ownership for each record. Only the unique owner gets its callback. The two temporary variables receive the record index and the confirmed slot, then recover their previous values. The callback starts with original draw bindings. `draw = from_caller` draws just that record with its original first-instance offset. Use a one-instance replacement for a private configuration or `handling = skip` in the callback to hide that record. An empty callback declines ownership.

Unclaimed and conflicting records draw once each, before any replacements. If none are handled, the original batch remains intact. Existing explicit draws or skips outside the callbacks take precedence, so migrate all participants together. This mechanism applies to indexed draws and does not accept nested routes.

An owner callback can import the pose of its own record. Keep `auto` and pass the callback's record index and the original VS constant buffer.

```ini
[CommandListPart]
skeleton=NativeSkeletonBody,0,0,auto,$record,vs-cb2,vs-t0
vs-cb2=ref skeleton.config
vs-t0=ref skeleton.palette
drawindexed=6,0,0
```

The route supplies the confirmed slot and its generation for the duration of this callback. An import must agree on layout, record, original buffer window and root position. A direct reference with the original source identity is valid. A copy, subrange or different slot cannot borrow the claim. Editing the script's slot variable cannot redirect the import. The import adds no identity evidence and does not refresh any track. Outside the callback, normal automatic imports still require the whole batch to resolve.

For exactly one incoming record, a separate inline pose can use the original VS CB3 or CB4 while the route reads identity from CB2. Add `identity-config` to the manifest and explicitly name CB2 in the last field. For example, `skeleton=NativeSkeletonBody,0,0,auto,$record,vs-cb4,constant,1,vs-cb2` reads bones from CB4 and position from CB2. Replaced, copied or overlapping windows, and multi-record constant poses keep the original draw.

`skeleton.lookup` only writes its result variable. It leaves the current pose and stored matrices untouched.

## Pose availability and hidden components

Add `pose-status` to the manifest alongside `skeleton`. Keep the other capabilities required by the layout. A hidden mesh can supply matrices without drawing itself. Use `skeleton.observe` with the same operands as a regular import in the hidden mesh's command list.

```ini
[TextureOverrideHiddenSource]
hash=12340011
match_index_count=120
skeleton.observe=NativeSkeletonBody,0,0,auto,0,vs-cb2,vs-t0
```

Observation requests suppression of the original draw and emits no geometry. An unresolved actor stays hidden. Its slot is -1 and its pose mask is zero. The command clears earlier palette and constant bindings in the interpreter's pose selection. It does not provide a drawable palette or cancel explicit draws in other command lists. Use a regular import on the visible component.

```ini
skeleton=NativeSkeletonBody,1,0,auto,0,vs-cb2,vs-t0
if skeleton.pose_mask(0) & 1
    vs-cb2=ref skeleton.config
    vs-t0=ref skeleton.palette
    drawindexed=3,0,0
    handling=skip
endif
```

The optional argument is a zero-based component index in the selected actor's layout. Without an argument, the fields describe the last import in this draw.

| Field | Value |
|---|---|
| `skeleton.pose_mask` | Bit 0 indicates a current pose, bit 1 indicates history. 3 means both were imported this frame. |
| `skeleton.current_lod` | Selected LOD for the current pose, or -1 when absent. |
| `skeleton.history_lod` | Selected LOD for history, or -1 when absent. |

Ordinary draws retain their snapshots. The mask excludes stale rows, cleared slots, implicit rolling offsets and duplicated inline history.

When a finer rolling buffer is short on one side, a complete pair already imported for the same actor, component, frame and scale can supply the missing side. The other side can still improve. The retained side keeps its earlier LOD so a subsequent valid import can upgrade it. A failed remap, two unavailable sides or a missing pair still leaves the original draw in place.

The rig counter `retained` counts imports that used this rule. For rejected source ranges the interval log includes the draw hash, part, LOD, input kind, row capacity, previous pose mask and a `short` bit mask using the same bits as `pose_mask`.

### Pass identity for legacy helpers

To share an INI with DX11 and the bridge, declare the following nonpersistent variable in the helper's own namespace.

```ini
[Constants]
global $efvk_pass_id = 0
```

During a native Vulkan draw, the declared variable is read-only and has the same value as `skeleton.pass_id`. Pair a nonzero value with `FRAME_NUMBER`. The identifier is local to the frame. It is zero outside draws and when no pass can be identified. DX11 and the bridge keep the ordinary zero initialiser, so the INI can retain its existing fallback there. Do not assign to the variable.

This declaration leaves `@o0`, `@od` and other resource identities unchanged. An attachment can be used in several passes. Other namespaces and ordinary variables with a nonzero initialiser are unaffected. Native entries continue to use `skeleton.pass_id` with the `pose-pass` capability.

## Cross-component poses

Declare `skeleton,pose-dependencies` when a replacement uses bones supplied by another component. After selecting the actor and before binding the buffers, request the source component by its zero-based declaration index.

```ini
handling=skip
skeleton=NativeSkeletonBody,0,$lod,$slot,$record,vs-cb2,vs-t0,$scale
skeleton.require=1
vs-cb2=ref skeleton.config
vs-t0=ref skeleton.palette
drawindexed=auto
```

The optional second argument is the required lane mask. Rolling inputs default to both lanes (3). Inline inputs consume the current lane (1) through `skeleton.config`. For rolling inputs the requested configuration offsets select the merged rows even if the two lanes were imported at different LODs. The game CB is unchanged. The selected component must already have the requested lanes at the specified scale.

When the other component has already supplied those lanes this frame, drawing proceeds immediately. Otherwise the original indexed draw and all replacements keep their positions in the pass. The replacements start disabled. Only new imports for the same VM, frame, actor generation, scale and component in that recording and render pass can fill the missing rows. They may come from `skeleton.observe`. The whole batch switches together once its dependencies are satisfied. If a lane never arrives the original draws once with its original instance count. Earlier unrelated snapshots stay fixed. Keep a single owner for shared mesh parts to avoid drawing them again on the supplier.

Late resolution needs a direct reference to the full native palette or inline configuration. CPU calculations and copies performed by the script see the snapshot available at that instruction. Pending batches require a single inline render pass or ordinary dynamic rendering, indexed draws with first instance zero, and no translucent replay. An unsupported pending batch keeps the original.

Declare `pose-pass` to read `skeleton.pass_id`. Combine it with `FRAME_NUMBER` and the actor slot when counting paired draws. The positive ID is stable within a render pass, distinct across passes and command buffers in the same frame, and readable before the first import. Zero means the recording cannot coordinate late poses. Keep the independent draw in that case. IDs can repeat in later frames.

## Per-LOD bind correction

For meshes whose authored bind basis differs by LOD, declare `skeleton` and `bind-correction`. Associate a table with a zero-based component and LOD. Several LODs may share the same table.

```ini
[NativeSkeletonBody]
bones=18
instances=2
component=0,18,identity,identity,identity
bind_correction=0,1,ResourceBind
bind_correction=0,2,ResourceBind

[ResourceBind]
type=StructuredBuffer
stride=16
filename=bind.buf
```

The file holds one row-major 4×4 float matrix per component bone in destination order, exactly 64 bytes each. Each newly imported pose row is multiplied on the right by the corresponding matrix after remapping and scaling. The corrected version is available to subsequent draws for the same actor and to `skeleton.config` for inline poses. Reusing a pose does not repeat the correction. A more detailed import uses its own table, with no correction for a LOD without a table. Earlier snapshots and unrelated slots stay unchanged.

When replacing an existing compute correction, remove the redundant dispatch only from the corresponding native entry. Preserve the source tables and the legacy correction for the other backends.

## LOD0 lock

The runtime asks the game to keep characters, NPCs, enemies and weapons at LOD0. The game selects, poses and simulates the model with its full skeleton, cloth and faces. A native character pack can supply just its LOD0 sections, remaps and resources.

Weapons can load after the character and reattach when entering or leaving combat. EFMR applies the part's own `ForceSetLod(0)` after `WeaponModelViewPart.PostDealLoadedModel` and `_AppearOnNodeUnsafe`. The interval log shows how many of these two hooks are installed (`weaponHooks`), their call counts (`weaponLoaded` and `weaponAttached`) and how often they requested LOD0 (`weaponRequests`). Verify the sword mesh index buffers in a frame capture during a distance change. A recognised Weapon tag or a successful request alone cannot confirm which meshes the game drew. Keep weapon scaling consistent across levels in case a transition still draws more than one.

`lod0=off` in `efmr-options.ini` returns the game to its own LOD selection after F10. Packs that only have LOD0 sections then show the game's own models at a distance. The lock stays off while `hide_uid.dll` or `EFMI-ForceLOD0.dll` is loaded, because those plugins pin the same game methods. The interval line `LOD0 lock` reports its state and the number of hooked methods. `tags=` counts the art tags whose distance bias it sets, and `distanceBias=0` is followed in brackets by the signatures the game offers when its bias method does not match. `shared=(Method=Other)` lists hooked methods whose code another game method shares, so the hook also receives its calls. `LOD0 lock hook never called: HGRenderPipeline.CheckGloablSetting` means that the per-frame entry did not run in 3600 focused frames, so F10 switches wait for newly loaded models. The 0.1.0.216 to 0.1.0.219 `lod-fill`, `lod0-lock`, `fill=` and `lod_alias=` interfaces have been removed. A pack that declares them falls back to the original game draw.

## Position shape keys

Use [script animation tracks](animation.md) to pause a weighted pose, adjust playback speed or select one animation from a group.

Declare `shape-keys` in the package capabilities for weighted full-position targets. The buffers use a 16-byte stride containing three float coordinates and one packed attribute. The following native command creates a new output from the base and accumulates both weighted differences in order.

```ini
shape=ResourceResult,ResourceBase,ResourceTargetA,$amountA,ResourceTargetB,$amountB
vb0=ref ResourceResult
```

Declare the base and targets as resources in the package. Keep the output separate from those sources. The command preserves the fourth word, skips zero weights and reuses a result only while the active source ranges, their revisions and the weights remain unchanged. A failed target leaves the original draw in place.

### Quantized shape batches

Declare `shape-keys` and `quantized-shape-keys` to reuse EFMI's existing batch tables without an external Core script. Give the result, base position stream, batch config, vertex ID stream and offset stream, followed by literal key numbers and weight expressions.

```ini
shape.quantized = ResourceResult,ResourcePosition,ResourceBatchConfigs,ResourceVertexIds,ResourceVertexOffsets,0,$head,1,$width
vb0 = ref ResourceResult
vb3 = ref ResourceResult
```

Keys are numbered across batches of 127. Key 127 starts the second batch. IDs are R16_UINT or R32_UINT. Offsets are three R16_FLOAT or R32_FLOAT values per entry. The config uses R32G32B32A32_UINT records with two scale rows and 33 rows per batch. Keep the original position stride. The command rounds each weighted contribution to the nearest even integer, accumulates repeated IDs and applies the inverse scales once. Only XYZ changes. Unlisted weights are zero. The all-zero case shares the unmodified base bytes. Reuse depends on weights, ranges and source revisions.

### Sparse position targets

For a compact array of 16-byte target positions, declare both `shape-keys` and `sparse-shape-keys`. Each target has an unsigned 32-bit index map and a weight.

```ini
shape.sparse=ResourceResult,ResourceBase,ResourceTargetA,ResourceMapA,$amountA,ResourceTargetB,ResourceMapB,$amountB
vb0=ref ResourceResult
```

For base vertex `i`, read the target position at `map[i]`. The value `0xffffffff` leaves that vertex untouched for this target. The runtime adds each weighted delta relative to the original base, in declaration order. Negative weights are valid. The fourth word is copied bit for bit. Changing a map invalidates a cached result even when the target and weight stay the same. An active map must cover the base stream, and every non-sentinel index must fit its target.

## Height and head proportions

### Author defaults

Version 0.1.0.209 adds the optional `proportion-controls` capability. It selects rendering reads that should use the author's initial values when the user turns off character proportions. Include this capability alongside any existing ones.

```ini
version=1
requires=base-textures,proportions,proportion-controls
entry=Body.ini
proportion_read=Shared/Model.ini,CommandListRebuild,$\Body\Scale,$\Body\Head
proportion_read=Shared/Model.ini,Present,$\Body\Scale
```

Each `proportion_read` line applies to a single section of an enabled INI or VKINI in the same package. Use the actual shared path, section name without brackets and fully qualified scalar variables. The selection includes that section's post phase and leaves called lists and assignment destinations alone. Select only sections where all reads of the named variables are for rendering.

In EFVK entries and their parts, select individual reads with `proportion($variable)`. This allows saved values and rendering defaults to coexist in the same command list.

```ini
namespace=Body
[Constants]
global persist $scale=0.998
global persist $head=0.95

[CommandListApply]
$display=$scale
$renderScale=proportion($scale)
$headDelta=proportion($head)-0.95
height=ResourceScaledConfig,vs-cb2,$renderScale,1
```

When enabled, a selected read returns the ordinary live value. With `proportions=off` under `[native]` in `efmr-options.ini`, the runtime uses the value after global constants have run and before either user save layer loads. A symbol without an executed global declaration keeps its ordinary value. F10 rebuilds the selection. Mark all dependent cache comparisons, vertex adjustments, configuration and skeleton reads consistently. Leave preset writes, slider display, menu size and mesh calibration unchanged.

### Native transforms

Declare `proportions` for direct transforms. Each operation writes a separate named output, so the input and earlier draw snapshots remain available.

```ini
height=ResourceScaledConfig,vs-cb2,$height,1
head=ResourceScaledHead,ResourcePositions,ResourceField,vs-cb2,vs-t0,$head_row,$bone_scale,$weight
vs-cb2=ref ResourceScaledConfig
vb0=ref ResourceScaledHead
```

`height` takes an output, the original instance configuration, a positive scale and an optional record count. It scales the three basis axes of both poses and preserves their translation, flags, offsets and any untouched records.

`head` takes an output, vertex input, trilinear displacement field, instance configuration, matrix palette, starting matrix row, positive palette scale and weight. A 16- or 40-byte vertex record retains all attributes after xyz. For a merged pose use `skeleton.config`, `skeleton.palette` and `skeleton.current+3*$head_bone` in the corresponding fields. The input field uses four float4 header rows followed by the displacement grid.

### Previous positions on vb3

CPU-posed meshes such as brows and lashes bind the game's previous-frame positions on vb3, a separate copy of the vb0 layout, for motion vectors. GPU-skinned meshes bind one stream to both slots, so vb3 already follows a replaced vb0. When a script replaces vb0 of a CPU-posed mesh with its own data and does not assign vb3, the runtime binds that script's vb0 from the previous frame to vb3. A result reused unchanged shares one stream. A result recomputed every frame binds the previous frame's copy.

This applies only when every vb3 attribute repeats a vb0 attribute at the same offset and format, both slots have the same stride and the game bound them at different locations. The previous result must come from the immediately preceding frame for the same index range and draw, with the same window size. Both game streams must have kept their allocation serial and byte offset, or the current vb3 must point at the previous vb0. This check also applies to the first draw of a mesh each frame, before a second instance can be observed.

An explicit vb3 replacement takes precedence. The runtime keeps the game's vb3 when the previous result is missing or ambiguous, after a reload, or when the replacement references a game buffer.

The sampled `passes` row adds `history=N` for the draws that received this stream. Their `vb3=` counts then show it as shared or separate.

### Following a scaled owner

Version 0.1.0.224 adds the `follow-scale` capability. Props, weapons and effects that the game places from an unscaled pose can follow the nearest scaled character without a compute dispatch.

```ini
requires=base-textures,follow-scale

[CommandListAnchor]
follow_anchor=$key,ResourceAnchorWindow,$scale

[CommandListDraw]
follow=ResourceFollowed,vs-cb[$slot],$owner,$rin,$rout,$dy,$moved
if $moved > 0
    handling=skip
    vs-cb[$slot]=ref ResourceFollowed
    drawindexedinstanced=from_caller
endif
```

`follow_anchor` takes an integer key from 0 to 255, a window that starts with the owner's 256-byte instance record and its body scale. It stores rows 3 and 9 of the record, which are the current and previous roots. Different actors can share a key when their slot numbers differ by eight. Up to eight distinct current roots per key are kept in a frame. Repeated draws for the same root use the first observation, so shadow and colour passes agree. A scale outside 0.999 to 1.001 marks the frame as scaled for all anchors and for the owner `key/8`. F10 discards every anchor.

`follow` takes an output, the draw's 64 KB instance window, an owner, an inner and outer horizontal radius in metres, a vertical limit and a result variable. Owner -1 uses every anchor. Owners 0 to 31 use only keys `owner*8` to `owner*8+7`, and only while one of them was scaled in this or the last frame. Valid anchors are those written in this or the last frame with a scale between 0.1 and 10. An anchor that has not been written yet in this frame is extrapolated by one frame. Unscaled anchors take part, so an object nearest to an unscaled character stays unchanged.

For each record of the draw, the runtime finds the nearest valid anchor in the horizontal plane within the vertical limit. The weight is `1-smoothstep(inner,outer,distance)` and the scale is `1+weight*(scale-1)`. A moved record has its basis rows 0-2 and 6-8 multiplied by the scale. Row 3 becomes `A+s*(row3-A)`, and row 9 uses the previous root of the anchor. All other rows and lanes, including flags and offsets, keep their bits. The output contains every record of the draw in the original order, so one packet with the caller's arguments draws all instances.

`follow` sets the result to the number of moved records. It leaves the draw alone and returns 0 when another entry already skipped or replaced it, the first instance is not 0, no anchor was scaled in this or the last frame, or every record is outside the outer radius. A record whose position is not finite stays as the game wrote it, as some records carry no pose. More than 256 instances and a short or unreadable window fail the draw, which keeps the game's original.

A native TextureOverride with an exact, nonzero index count and hash can set `condition = follow_scale`. This excludes its draw range from index hashing until a scaled owner is active, while retaining other selectors for the same count. Leave this off selectors that also do work without a scaled owner.

An exact ShaderOverride can declare that it only matters while an anchor is scaled. Without a scaled anchor the runtime skips such sections before it builds the draw input, and pipelines matched only by them add no lookups to other draws, so a large effect list costs nothing for unscaled characters. Non-indexed draws see the gate change at the next frame. Use post commands so that IB entries for weapons, props and characters run first.

```ini
[ShaderOverride_FollowFx_b7f651ebe6809c30]
hash=b7f651ebe6809c30
allow_duplicate_hash=true
only_when=follow_scale
post $owner=-1
post $rin=1.5
post $rout=3
post $dy=3
post run=CommandListDraw
```

`follow_scale` is the only accepted value. The key needs the `follow-scale` capability and is rejected in legacy files.
