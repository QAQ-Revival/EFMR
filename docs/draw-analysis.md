# Inspecting draws

Run `python tools/draw_report.py efmr.log --all --ib fa04a7b6` to filter the existing two-frame samples by an example EFMI index hash. Each sampled line aggregates matching draws. The two counts refer to consecutive game frames, which may have several presentations. From 1.1.0.278 the runtime takes these samples with the first three interval reports, then once a minute, on a change of focus or frame generation, and once for each mesh whose depth and colour passes use different poses.

## Optional capture

The runtime reads `efmr-hunting.ini` beside the active native DLL at launch and on reload. There is no capture by default. The instructions below use the default keys. From 1.1.0.260, [keyboard shortcuts](visibility.md#keyboard-shortcuts) in `efmr-options.ini` select the reload, capture and skip keys. A minimal hunting file looks like this.

```ini
[hunting]
enabled=1
frames=1
```

The log is rewritten at every launch. From 0.1.0.215, while this file exists, a previous `efmr.log` that holds a capture first moves to the next free `efmr-capture-1.log` to `-99.log` beside it. Pass such a file to the tools in place of the live log. Remove the copies together with the settings file.

Press **Ctrl+F8** while the game has focus to record the next one to four game frames. A frame has a limit of 4,096 records or approximately 4 MiB. Check `dropped` in the frame header before drawing conclusions. Opaque GPU-generated indirect commands remain on the original path. The capture describes the game's incoming draw bindings, before Mod substitutions. It contains no screen images, text strings, raw vertex data or GPU addresses.

To narrow the capture, add any combination of `ib`, `vs`, `ps` (hexadecimal CRC32C) and `count`, `first`, `start` (decimal). The last field is the first instance. An exact filter using either `ib` + `count` + `first` or `vs` + `ps` + `count` also enables a temporary skip. Hold **Ctrl+F9** to omit matching draws while focused. Release the keys to restore normal drawing on the next game frame. Set `enabled=0` or remove the file and press F10 to disable hunting.

### Single-use metadata capture

Image declarations with known dimensions also include `psdimS.B` or `vsdimS.B` for set S and binding B, using the script resource dimension numbers. For instance 4 denotes a 2D image and 8 a volume. Missing images and descriptor arrays that cannot be resolved to a single view use `-`. A missing input cannot prove a scene-colour dependency.

To collect exactly one unfiltered frame, use the following file beside the native runtime. Release the shortcut after startup or F10, then press **Ctrl+F8** in the foreground. A held key cannot start a second capture.

```ini
[hunting]
enabled=1
frames=1
temporary=1
```

The runtime disarms the request as soon as it finishes the frame. It removes the file only after flushing the log and checking that the same file is still present, unchanged and unlinked elsewhere. A cancelled frame on focus loss requires a fresh press. Filters, argument readback and draw suppression are unavailable in this mode. The log contains draw metadata and resource identifiers. It contains no image pixels, label text or buffer contents. Ordinary hunting files remain in place.

### GPU-generated argument samples

For a manual capture, add `arguments=1` under `[hunting]` and use **Ctrl+F8**. The default is off. View the samples separately from draw decisions.

```powershell
python tools/draw_report.py efmr.log --arguments --all --html arguments.html
python tools/draw_report.py efmr.log --arguments --frame 42 --buffers
```

For an unresolved indirect call the runtime can copy its argument fields and optional counter after the render pass. Both source buffers must already allow [transfer reads](https://docs.vulkan.org/spec/latest/chapters/copies.html#vkCmdCopyBuffer). The recording must be a one-time primary command buffer with a supported pass boundary. An index hash filter excludes these samples because the exact index range was unknown while recording.

Each frame can sample up to 256 records, with at most 32 per call. Each sampled recording has an 8 KiB staging buffer. Up to 64 may remain outstanding. The CPU checks a GPU-written marker when the command buffer is [recorded again](https://docs.vulkan.org/refpages/latest/refpages/source/vkBeginCommandBuffer.html), reset or released. Discarded recordings produce no rows. No extra queue submission or fence wait is needed. Sampling adds transfer work and barriers, so leave it disabled for timing comparisons.

`observed=passEnd` describes the values at that boundary. They can differ from the values at draw time. Rows can arrive after the frame closes. The sample sequence follows log order. Group records by frame, recording, pass and batch. A zero counter emits one empty batch marker. For nonempty batches the indirect ordinal is zero-based and respects stride. Filters apply to the sampled fields. These observations never trigger overrides or decrease `unresolvedIndirect`.

### Luminance summaries

From 0.1.0.211, add `luminance=1` to summarise the colour images that small screen passes read. A candidate draw has at most six vertices or indices and one instance. Its fragment program must read a single-sample 2D image that was created as a render target or storage image. Uploaded artwork, descriptor arrays, attachments of the same pass and swapchain images are left out.

```ini
[hunting]
enabled=1
frames=1
luminance=1
shaders=1
```

After the pass ends, the runtime appends one compute dispatch per image to the same recording and then rebinds the game's compute program and descriptor sets in their original order. Each row arrives when the recording is next reset, begun or released.

```text
hunt luminance frame=8 recording=50 pass=1 seq=2 slot=pst0.6 image=i43/64x32/10/0/0/0 texels=2048 lumaBelow=60 lumaAbove=0 channelBelow=60 channelAbove=0 negative=2 nonfinite=2 top=40 luma=20:1024,2,0,0,384,512 channel=20:1024,0,2,0,0,512
```

`seq` names the consuming `hunt draw` row of that frame. `luma` is a histogram of Rec. 709 weighted values and `channel` of the largest colour component. Bucket *i* covers values from 2^(*i*/2 − 12) up to the next half stop, so bucket 24 starts at 1.0. The text gives the first nonzero bucket, then consecutive counts. `top` is the largest finite component. From 0.1.0.216, `alphaZero` and `alphaOne` count texels whose alpha is at most 0 or at least 1. Formats without alpha read as 1. The values are those the view returns, in the image's own encoding and before any exposure the consumer applies. The rows hold counts only, with no positions or pixels.

A frame measures at most 192 images, and a recording at most 96. A row with `skipped=` names why an image has no counts.

| Reason | Meaning |
| --- | --- |
| `recording` | The recording began before capture was configured. |
| `pass`, `parent` | The pass is suspended, or the executing recording cannot host the dispatch. |
| `bindings` | Compute state included push descriptors, descriptor buffers or an unknown set layout. |
| `layout`, `feedback` | The image is not in a plain read layout, or is also an attachment of the pass. |
| `limit`, `capacity`, `resources`, `stale` | A budget was reached, an allocation failed or the view was destroyed. |
| `discarded`, `unfinished`, `unadopted` | The recording never ran, was reset inside the pass, or was never executed by a parent. |

`shaders=1` also writes the fragment program of each candidate draw to `ShaderCache/EFMR/hunting/<psHash>.frag.spv` beside the active DLL, once per program. Programs already rewritten for visibility are left out. Use `python tools/hdr/luminance.py efmr.log --text` to [review the rows](../tools/hdr/README.md#measured-luminance). Neither option works with `temporary=1`. Both add work to the captured frame, so leave them off for timing comparisons.

### Compute dispatches

From 0.1.0.216, add `dispatches=1` to record the game's compute work in the same capture. Each dispatch adds a row between the draws it was recorded among. `after=` names the last draw considered before it.

```text
hunt dispatch after=1497 kind=direct groups=240x135x1 recording=40486 cs=1a2b3c4d csHash=0123456789abcdef cst0.0=i16483/3840x2160/10/0/0/0 csu0.1=i16639/3840x2160/28/0/0/0 csb0.2=b195/1198272/1312
```

`groups=` gives the group counts. An indirect dispatch gives `args=` instead, the buffer range holding them. `cst` is a sampled image, `csu` a storage image, `csb` a buffer read and `csw` a writable storage buffer, all by set and binding. `bindings=untracked` means the recording began before capture was configured. `bindings=partial` means it also used push descriptors, descriptor buffers or a set the runtime could not follow. The header adds `computed=` and `computeDropped=`. A frame keeps at most 8,192 dispatch rows.

With `shaders=1`, the program of each recorded dispatch is saved once as `<csHash>.comp.spv` beside the fragment programs. Programs created before the settings file was read are not kept. Restart the game after adding the option.

The same option records image copies, blits, resolves and clears as `hunt transfer after=… kind=copy|blit|resolve|clear src=… dst=…`, including writes to swapchain images. Images are named by their image, not a view: `i<serial>/WxH/format` or `swap<id>/WxH/vkFormat`. The header adds `transfers=`.

Draw rows also give the blend equation of each blended colour slot, for example `blend0=1,7,0,1,7,0,15`. The values are the Vulkan source and destination factors and the operation for colour, then for alpha, then the write mask. A slot without blending that does not write all four channels shows `mask<n>=`.

`python tools/draw_report.py efmr.log --dispatches` keeps dispatch and transfer rows in the output, and `--kind dispatch` selects only them. `--trace` always includes them, so an image written only by compute or by a copy, such as an upscaler output or the swapchain image, now has a producer.

`uniforms=1312,784` prints, for each listed size, the first uniform range of that size bound by a recorded draw in the frame, as `hunt uniform frame=… block=b<serial>/<offset>/<size> floats=…`. Up to four sizes, each a multiple of 4 between 16 and 65536. The values are read from host-visible memory when the frame ends. A range in device-local memory shows `unmapped`. Use it for per-frame camera or lighting blocks, never for buffers holding text or account data.

`streamline=1` also observes the game's calls into NVIDIA Streamline (`sl.interposer.dll`), which sits above the runtime when DLSS frame generation is used. The hooks are installed once, at device creation or F10, and only log: `Streamline app swapchain` for the swapchain the game asks for, `Streamline app images` for the images it receives, `Streamline tag` whenever the image, format or extent of a tagged buffer type changes (2 HUD-less colour, 23 UI colour and alpha, 53 back buffer), and `Streamline DLSS-G` when the frame generation options change. At most 256 such lines are written per launch. Arguments and results are passed through unchanged, but the hooks do patch Streamline's exported functions in memory, so remove the option when the evidence is collected.

Independently of captures, every swapchain creation logs one `Swapchain create` line with the calling module, the requested format, colour space, usage and present mode, and the format and colour-space pairs that the display offers. The first present from each module logs `Present caller=`. Frame generation presents from its own module.

## Resource bindings

### Checking texture overrides

`CheckTextureOverride` checks the active image on a vertex, pixel or compute texture slot. A named resource or an element of a numeric pool can also be checked. For example, `pre CheckTextureOverride=vs-t[0:2]` visits slots 0, 1 and 2 in order. The pre and post commands for one slot complete before the next slot is checked. Without a phase prefix, checks run in their caller's phase.

Inside the command list, `this` refers to the checked binding. A nested check temporarily selects its own binding. Returning from the nested command restores the outer selection. Pool reads leave the slot lifetime unchanged. A failed draw restores changes made through `this` to a numeric pool.

For 2D images the checks can combine a hash with `match_format`, `match_type=Texture2D`, `match_width`, `match_height`, `match_mips` and the draw range. Dimensions accept integer comparisons, for example `match_width=>=512`. Rules without a hash must specify at least one image property. The rules run in increasing `match_priority` order. A filter-only rule can supply a value to a slot expression without executing a command list.

### Buffer description checks

An explicit `CheckTextureOverride` can also select a buffer by its description. The following rule matches a 64-byte resource with a 16-byte stride. It can run from a command such as `pre CheckTextureOverride=vs-t0`.

```ini
[TextureOverrideRows]
match_type=Buffer
match_stride=16
match_byte_width=64
filter_index=11
$window=this->size
```

`match_byte_width` uses the full resource size. A REF window keeps its parent's size, while COPY creates a new allocation. `this->size` reports the checked window. Size and stride can use integer comparisons. An unknown property cannot pass a test. Keep buffer selectors separate from image properties, formats and exact hashes.

Checks accept a named resource, a numeric pool element, IB, VB, a vertex or pixel texture or constant slot, and compute inputs and outputs. IB and VB checks keep geometry dispatch separate so that the same hash cannot fire twice. An IB-only ShaderRegex callback without a pattern or filter can be omitted when there are no buffer commands.

### Capture filters

From 0.1.0.208 each frame header includes `filtered=1` if a selector limited its draws, even if the selector specified zero. The frame count and optional argument readback do not filter draws. Use an unfiltered capture for [scene-colour review](../tools/hdr/README.md).

For every bound colour target, `rgb0` through `rgb7` report the original pipeline's static RGB write state. Values are `direct`, `blend`, `partial`, `disabled`, `logic` and `unknown`. An alpha-only attachment has RGB disabled. Unresolved dynamic write state stays unknown. The value alone cannot prove that a draw covered the entire target. No colour values or screen images are saved.

Additional capture filters include `kind=indexed` or `kind=direct`, signed `base` for indexed draws, and decimal `instances`, `width`, `height` and `outputs`. The last is a colour attachment bit mask, so 3 selects slots 0 and 1. All filters must match. Unknown dimensions never match a size filter. Only the original exact filter combinations above permit manual suppression.

Indexed and non-indexed indirect draws can use inline updates, fills or copies of known bytes in the same recording. A later overwrite of a copy source does not affect the copy. The same rule covers read-only vertex and uniform buffers. Padding between commands can remain unknown.

In a legacy package, `draw_type` distinguishes direct vertex draws (3), direct indexed draws (4), decoded indirect vertex draws (5) and decoded indirect indexed draws (6). A package with an active `ef-vulkan.mod` keeps the expanded draw type (3 or 4) in its native entries and shared INI helpers. A nested package that falls back to legacy scripts uses 5 and 6 for indirect calls. Both formats can read `source_draw_type` for the original type. The calling draw's actual counts, offsets and instance range remain available.

`draw=auto` emits one non-indexed instance starting at vertex zero. Its count is the number of whole vertices in the current VB0 byte window. A missing stride or empty range cancels that script transaction. `draw=from_caller` keeps the caller's draw kind and range.

### Indirect commands in a script

The following commands each read one record. The second argument is a byte offset from the start of the selected buffer window. It must be a multiple of four. Each record uses 32-bit words.

| Command | Words in order |
| --- | --- |
| `drawindexedinstancedindirect=ResourceArgs,4` | Index count, instance count, first index, signed base vertex, first instance |
| `drawinstancedindirect=ResourceArgs,24` | Vertex count, instance count, first vertex, first instance |
| `dispatchindirect=ResourceArgs,40` | Group counts X, Y, Z |

The VM reads the record when the command executes. A private compute result can supply arguments to the next command. Vertex draws also work in Present. An unbound source or a zero count emits no work. An invalid offset, a short record, a writable game buffer or inaccessible data cancels the draw transaction. The runtime never waits for a game queue to read these arguments. Existing draw filters and variables continue to describe the incoming call.

### Indirect commands from the game

A mixed batch can be split only when the command count is known, the argument buffer is safe to inspect, the program cannot observe the draw index and at least one known command is a script candidate. Complete records can use the normal override path. Unresolved ranges normally execute from the original indirect buffer in order, with their original offset and stride. A shader that needs the draw index, a GPU-writable argument buffer or an unknown counter normally keeps the entire call intact. No CPU wait or forced readback is involved.

One exception is an exact [ShaderOverride](shader-regex.md#selection) whose only commands are unconditional skips. With Mods enabled it can suppress a whole indirect call or opaque records of a mixed batch. `shaderSkips` counts whole calls and `shaderRecords` counts omitted records inside split batches. A condition, a command-list call, a post command or any other operation rules out this shortcut.

Use `--vs-hash` or `--ps-hash` to find an exact Vulkan module hash in the report. The capture configuration continues to accept the shorter `vs` and `ps` fingerprints.

In each `indirect calls` interval, `known`, `partial` and `unresolved` count calls. The unresolved categories are missing recording or buffer state, an unknown count, writable arguments, unsupported usage, no recorded writes and incomplete bytes. `expandedDraws` and `preserved` count individual commands only in batches that were split. A preserved command can still draw normally.

```powershell
python tools/draw_report.py efmr.log --resources
python tools/draw_report.py efmr.log --frame 102 --image i55
python tools/draw_report.py efmr.log --image swap9 --trace --json
python tools/draw_report.py efmr.log --buffer b1 --buffers
python tools/draw_report.py efmr.log --recording 17 --pass 1 --passes
python tools/draw_report.py efmr.log --action fallback --failure vertex
python tools/draw_report.py efmr.log --html frame.html
```

* `target0` through `target7` identify colour attachments. `target8` identifies depth or stencil.
* Typed buffer views use the same buffer serial, byte offset and range as the other buffer entries. `vsfmt0.2` and `psfmt0.2` give the Vulkan texel format for a view at set 0, binding 2.
* `pst1.5` identifies a fragment image at descriptor set 1, binding 5. `vsb0.2` identifies a vertex buffer descriptor at set 0, binding 2. The first descriptor in each binding is shown.
* Image entries use the order `image/extent/DXGI-format/mip/array-layer/hash`. A missing format or hash is shown as zero. Unresolved image views use a capture-local view number. Buffers use `buffer/offset/length`, followed by stride for vertex inputs.
* The frame header in JSON can include `presents`. Each entry identifies the swapchain generation, image, index, extent, Vulkan format, colour space and driver result. A `groupResult` applies to the whole present call and cannot confirm success for an individual chain. A missing entry leaves the final image unconfirmed.
* `--trace` walks back to the latest observed writer for each input in recording order, matching the reported base mip and array layer. Specify `--mip` and `--layer` to select a view. Skipped draws cannot supply an image. This cannot establish submission order, load and blend dependencies, unseen writes, or the brightness of pixel values. An FP16 attachment alone cannot establish native HDR support.
* `--buffers` shows the bound range and, when known, the byte window for index or direct vertex reads. Indexed vertex ranges require the index data and remain unspecified. The interactive HTML report can filter on a binding by clicking its serial number. It is self-contained and includes only the selected records.
* `indirect` is the zero-based command index. Known arguments from unsplit indirect calls are recorded as `preserved` and cannot be suppressed. The runtime inspects up to 8,192 such arguments per frame. The frame header counts additional arguments in `uninspected` and unreadable calls in `unresolvedIndirect` before filtering. Neither contributes invented draws.

## Reading decisions

The `action` field distinguishes an original draw, an explicit skip, a manual suppression, a replacement, an appended batch, a conditional pose and a whole-draw fallback. Check `failure` and the zero-based `packet` on a failed batch. A missing decision can occur at a frame boundary. Counts describe recorded packets. Pose and translucency can still be decided later in the recording.

| Filter | Meaning |
| --- | --- |
| `--route game` | A Mod packet uses the existing game pipeline. |
| `--route variant` | A Mod packet uses a derived pipeline for material, state or layout changes. |
| `--route custom` | The authored graphics pass was accepted. |
| `--route retained` | A vertex override was rejected, but the verified Mod mesh remains with the game's vertex program. |
| `--action fallback` | The batch was abandoned and the original draw was left in place. |

For ordinary two-frame samples, use `--all --custom-vs --html outlines.html` to inspect every explicit vertex decision. These samples preserve repeated `customVS` entries, script requests and planned packet counts. They cannot establish whole-draw outcomes or resource dependencies.

## Typed buffer references

An HLSL `Buffer<T>` can be backed by a Vulkan uniform texel buffer. For a read-only reference within the same shader stage, the runtime rechecks the active descriptor, view and buffer generations. An exact reference reuses the view. An aligned region or an explicit compatible format creates a private view of the same allocation. Both paths work with unmapped device memory. A Mod buffer with its own data is uploaded separately.

The runtime checks element size, device limits, format support and the shader's numeric type. An invalid or stale replacement leaves the original draw available. A GPU-only reference does not make the bytes available to CPU-side `copy` commands. Writable storage texel buffers are excluded from this path.

## Emission and auxiliary passes

`glowAuxiliary` counts explicit Mod packets whose shaders and bindings identify a non-material pass. The runtime keeps the mesh and skips copying unused emission parameters. A dual output or a particular bone buffer alone cannot identify such a pass. `glowAuxPS` lists up to four contributing fragment programs.

`glowMissingUV` counts emission failures with no supported UV0, including failures that exceed the detailed log budget. `glowOtherUV` is the subset with a direct 2D sample at a different location. The `glowInputs` masks report candidate vector locations and direct samples. A sampled vector alone cannot determine which coordinates an emission texture should use.

## Redirected render targets

A custom pass can save and rebind the game's current colour and depth views without ending the render pass. The following draw keeps colour slot 0, temporarily disables the other outputs and restores the original bindings when the custom pass returns.

```ini
[TextureOverrideExample]
hash=1234abcd
match_index_count=6
ResourceSavedColour=ref o0
handling=skip
run=CustomShaderColour

[ResourceSavedColour]

[CustomShaderColour]
run=BuiltInCommandListUnbindAllRenderTargets
o0=ref ResourceSavedColour
draw=from_caller
```

To keep more outputs, save each view and bind it to the same slot. The renderer compares the slot, view generation, format and extent. `set_viewport` requires a verified full-size viewport. The runtime can use zero write masks for unbound colour slots and disable depth and stencil tests for an unbound depth slot. A stale view, a sampled alias of an attachment, a different destination or an unsupported pipeline state keeps the original draw. This path never reads the contents of the attachments on the CPU.

### Private colour images before a game draw

A draw override can render one or more colour images and use them in the same invocation. This example draws a full-screen triangle into an 8 × 8 image and supplies the result to the original mesh. The vertex shader generates positions from `SV_VertexID`. The pixel shader writes one colour.

```ini
[ShaderOverrideExample]
hash=0123456789abcdef
handling=skip
clear=ResourceMask
run=CustomShaderMakeMask
ps-t0=ref ResourceMask
draw=from_caller

[ResourceMask]
type=Texture2D
width=8
height=8
array=1
mips=1
msaa=1
format=R16G16B16A16_FLOAT
bind_flags=render_target shader_resource

[CustomShaderMakeMask]
vs=triangle.hlsl
ps=mask.hlsl
run=BuiltInCommandListUnbindAllRenderTargets
o0=set_viewport ResourceMask
topology=triangle_list
cull=none
blend=disable
depth_enable=false
draw=3,0
```

Clear each destination before writing. A later pass can sample an earlier image, for example with `ps-t1=ref ResourceMask`. Finish the private passes before the first game draw. Each batch can use up to eight single-layer, single-sample, single-mip images and 64 clears and draws combined. The allocation budget is 96 MiB per set. Older recordings pin their own images. If more than 96 MiB is already pinned, the caller keeps its original draw.

### Clear values

`clear=ResourceMask` clears to zero. Supply one to four space-separated values to fill a private colour image or a script buffer. The last value repeats across the remaining channels. For example, `clear=ResourceMask 2 0.5 1` fills RGBA with (2, 0.5, 1, 1). Floating-point colour images can retain values above one. A cleared colour image can be sampled immediately, even without a subsequent writer.

For buffers, hexadecimal words or the `int` modifier select integer clears. For example, `clear=ResourceIndices 0xffffffff` fills a 32-bit index buffer with the exact sentinel. Structured buffers repeat the first word. Typed buffers use their channel widths. A range of slots is checked before any writes. A recorded draw keeps its snapshot when the source buffer is cleared again. This command cannot clear a live game attachment. The dedicated depth-copy compositor requires zero clears.

The private shaders support generated vertices, script parameters and up to eight sampled file or intermediate textures. A missing input, a feedback loop, a game attachment, a depth target or an unsupported shader cancels the script transaction and leaves the original draw available.

At device creation the runtime can reserve a graphics-capable queue for these passes and compute work. Check `privatePasses` and `privateGraphics` in the startup log. If the first such Mod is added on F10 and the reserved queue only supports compute, restart the game to request a graphics queue. A cache miss submits the private passes together and waits for their fence. An identical consecutive batch reuses the result. The `private passes` interval reports submissions, reuse, rejections and total wait time in milliseconds.

### Depth-copy composition

Run `redirect_tests.exe` for the synthetic scope and rollback cases. Pass the directory containing the EFM TTL script as its only argument to verify the eight resource-target passes against the compiled VM. This optional probe uses a temporary caller, synthetic input pixels and a CPU reference compositor. It checks clear order, layer reuse, rejection, depth-view identity and retirement without changing the installed scripts.

A recording owner can supply an `ef::RedirectBatch` for a synchronous transaction. The ordered commands use `beforeDraw` to preserve their position among normal draws. The receiver must reserve the complete batch before accepting it. The post-copy entry additionally checks the frame, dimensions and exact attachment view generations. A rejected transaction restores the previous bindings and keeps the original draw available.

For [native translucent draws](materials.md#translucent-geometry) and recognised EFM TTL 0.57 passes, the live renderer records an opaque indirect draw for each eligible lit layer. It captures the layer's bindings and watches the next pass on the same primary command buffer for a depth copy. The copy must read the same D32 view and write a matching R32 target. Once that pass ends, the renderer reserves all layers, records the composite into the original R11G11B10 scene and restores the game's graphics state. Only then does it zero the pending opaque instance counts, before submission.

A changed image, a missing copy, a recording reset, an unverified binding or insufficient memory preserves the opaque draws. The first request can warm up state tracking. This path does not accept arbitrary redirected shaders. [Present shaders](native-menu.md#private-colour-passes-in-present) can also composite private colour images into the back buffer.

The `TTL replay` line counts armed draws, completed layers (`composed`) and armed draws retained on retirement (`opaque`). The `ineligible`, `pipeline` and `resources` fields count failures before arming. Retirement can occur in a later reporting interval. Use `ttl_live_tests` for lifetime checks and `ttl_replay_tests --gpu` for matched and mismatched depth views, sample counts, pixel coverage and state restoration.

## Replaying a group of Mods

Build `ef_audit` with GPU tests enabled. The scene probe loads the active script tree once and selects distinct index ranges from the given subdirectories in argument order. It dispatches the scripts' compute programs on a separate Vulkan device. Use a trusted Mod library.

```powershell
ef_audit.exe <Mods> --scene-probe --steady=240 <folder1> <folder2>
ef_audit.exe <Mods> --scene-probe --indirect --steady=240 <folder1> <folder2>
ef_audit.exe <Mods> --scene-probe --vertices --steady=240 <folder1>
ef_audit.exe <Mods> --scene-probe --motion=96 <folder1> <folder2>
ef_audit.exe <Mods> --text-probe
```

The scene uses synthetic 3840×2160 inputs, including colour, shadow, depth and single-target passes, paired instances in both orders, solo intervals, the slash menu toggle and focus changes. The actual reload worker rebuilds the script tree between two identical runs. No settings are saved. A failed draw, a missing texture, a group with no solo packets or a different frame summary after reload fails the check.

Each summary includes packet ranges, selected material metadata, script decisions and overlay counts. The optional steady interval measures script and compute wall time, including the cost of collecting the summaries. Its percentiles exclude game rendering, presentation and frame generation. The final untimed step names any remaining GPU dispatches or CPU result copies. File image bytes cover only the runtime's file texture cache.

For deterministic single-output computations, `hostReplays` counts hits verified directly against CPU data before staging. `hostCopy` counts the bytes restored from the cached result, including any unchanged bytes in the same 256-byte blocks. More than 16 separate runs use a full copy. The interval log reports this work as `replayCopyKB/frame`. It excludes any allocation copies needed to preserve older snapshots. A hit still requires the complete initial output and all relevant inputs to match. Mapped, padded or repacked data follows the existing staging path.

`--frames` prints a `Frame` line with its digest for every steady or motion frame, not only the warm-up frames and the last one, so two runs (for example before and after editing a pack) can be compared frame by frame.

`--vertices` gives each selected index range its own stable 4096-vertex VB0 with a game-view identity, as each native mesh has its own buffer in the game. The stride is 16 bytes. Use `--vertices=40` for the 40-byte layout of CPU-posed parts such as brows, or `--vertices=24` to exercise a script's 24-byte branch. Without it scripts see no VB0, so caches keyed by `@vb0` and the copies behind them never run. Compare `hostReplays` and `GPU` on the steady line, and the final `Dispatch` lines, to find work that a script repeats every frame.

`--indirect` replays the same synthetic scene with decoded indirect arguments. Compare the frame summaries with the ordinary run to detect scripts that deliberately or accidentally exclude indirect calls. This mode does not fabricate arguments for unreadable game buffers.

`--motion=N` replaces the steady interval with N animated frames. A 96-frame cycle includes two instances swapping order, single-instance intervals, four missed frames per group and a focus change. The simulation moves roots and supplies matching current and previous matrix translations. Each frame visits the selected ranges in four passes, with output masks 0, 31, 1 and 3. These model depth-only drawing, a 2048-square target, a half-size colour target and the full 4K colour target. Each pass has a distinct pose identifier.

The report counts callers left visible, suppressed calls with no packets, emitted packets, 256-byte private vertex configurations and sampled current and history matrices. It includes the configuration bytes and first referenced matrices in the digest, without logging their contents. Unavailable, implicit and game-owned inputs provide no matrix sample. It checks every frame across the reload. The timing includes generating motion and calculating the digest. A matching digest covers only the sampled data.

The text probe compares the recognised EFMI text layout with the installed HLSL program using the same font atlas. It checks line offsets, counts and coordinates for all alignments, short and long text, line breaks, wrapping and DPI changes. The CPU path uses advances from the immutable uploaded atlas. Unknown programs, unsupported formats, rewritten images or layouts that cannot be represented use the compute shader.

Some small compute programs run on the CPU without a queue round trip. The runtime recognises the expanded shader source, ignoring whitespace and line comments. Unrecognised programs run on Vulkan. CPU implementations include text layout, weighted bones, position and sparse position deltas, face and owner records, hiding, height scaling and head morphs.

The head programs include the 16- and 40-byte grid morphs, Kay's posed streams and the owner-selected variants used by Laevatain. Estella's posed variant applies its neck adjustment after the head weight, even at zero weight. It accepts up to 8192 vertices to cover the 6520-vertex fur stream. The other grid morphs accept up to 4096. Unsupported inputs fall back to Vulkan.

Mimino's `Brow40.hlsl` moves positions only. `Brow16.hlsl` runs on the CPU only with a zero head weight. With any other weight it also re-encodes the packed normal frame, and those 10-bit codes can differ from Vulkan's at sign and fold boundaries, so it stays on Vulkan. `Brow.hlsl` uses Vulkan with [structured buffer repacking](#structured-buffer-records). The interval counters `cpuHead` and `gpuHead` cover only recognised head programs. Check the per-shader entries for other programs. Their times include the CPU wait for completion.

`ef_audit.exe <folder> --brow-probe` compares the CPU brow programs with the HLSL in that folder on Vulkan. Each shader is copied with one added declaration, so its fingerprint no longer selects the CPU path. The inputs cover zero, positive and negative head weights, skinned and posed vertices, two palette scales and a missing head pose. It checks that positions are within 1e-6 and that untouched words are identical.

## Structured buffer records

A compute shader's structured buffer uses the Vulkan layout, where a `float3` is aligned to 16 bytes. Script data is tightly packed at its own stride. If the only difference is padding at the end of each record, for example `{float3}` (16 bytes) or `{float3; uint rest[7]}` (48 bytes), the runtime expands each record before the dispatch and packs it again afterwards.

For two 32-bit three-component vectors at offsets 0 and 16, the runtime expands each 24-byte script record to 32 bytes and reverses the conversion on readback. The shader sees the original record count. A 32-byte input already has the shader layout. Other interior gaps still require matching script data. A mismatch is logged once per shader and slot and again after reloading. For example, an incompatible stride of 20 would produce the following line.

```
Compute record layout mismatch Brow.hlsl binding=197 dataStride=20 shaderStride=32 unpadded=24
```

`binding` uses the runtime numbering, with u0 at 192. `ef_audit.exe <Mods> --layout-probe` compiles every compute shader that the loaded scripts dispatch and lists each binding with padding between fields. `repack=1` means the runtime supports the reported tight stride. For other layouts, use `float4` fields or pad the script data to the shader's stride. Graphics passes bind structured buffers without repacking.

## Unprovided variables

At startup and after each F10 reload, the load summary line ends with `unprovided=N`. It is followed by one line for each `$` variable that an expression reads but nothing in the loaded scripts can set. Such a variable always reads as zero, which usually means a misspelt or removed name.

```
Unprovided variable $\local\tangtang\lod\component_id first read Mods\汤汤\Tangtang_Modular\BodyAdjustHeight.efvk:252
```

The name is the fully qualified, lower-case variable, so a variable without an explicit namespace is shown in its file's namespace. The location is the first read in load order, relative to the folder that contains `Mods`. For a native entry with parts, the location names the `.efpart` file and its own line. A read inside a generated section, such as a shader rule's actions, can show the section's first line or line 0. Pool elements (`$Pool[...]`) are not checked.

The following count as providing a value: a `global`, `local` or `persist` declaration, any assignment (including one to another namespace, such as `$\Other\name = 1`), `store`, a key or preset step, a native menu field or `state_*` output, the fields of a `palette.layout` or `palette.draw` namespace, a `follow` result, the slot and record of an actor route or identity query, and the legacy UID flags. Values in `efmr-user.ini` and the bridge files apply only to declared persistent variables. A saved value alone does not provide one. `ef_audit.exe <Mods>` prints the same lines after its program summary.

## Interval timings

Every ten seconds the log reports the CPU cost of the runtime. `python tools/frame_report.py efmr.log` collects these lines in a table. The times on the `game frames=` line are milliseconds per game frame, not per presented frame. They cover all command recording under the runtime's lock, but not the wait for that lock, which `draw lock waits` lists.

| Field | Covers |
|---|---|
| `hash` | Reading and hashing index ranges to find the draws that a script selects |
| `inputs` | From 1.1.0.281, collecting targets, shader declarations and bound images before a script runs |
| `script` | The script itself, including the operations marked `(included)` |
| `binding` | Uploading its results, building descriptor sets and recording the replacement draws |
| `shader(included)` | Compute programs that a script dispatches |
| `vertices(included)` | From 1.1.0.281, copying the game's vertex windows of 8 KiB or more and applying head shapes to them |

`scripts=` counts the draws that ran a script in the whole interval. `replaced=` counts those that issued at least one draw of their own, not the number of draws issued. To compare two scenes, divide `script` by `scripts` per frame.

Several passes usually copy the same vertex window in one frame. Only the first reads it from the game and shapes it. `native vertex totals reads=` counts those reads since the scripts were loaded and `shared=` the reuses. `MiB=` is the amount read from the game's memory, which is slow when the game keeps it on the graphics card.

## Pipeline cache

For native character draws with a rolling bone buffer, EFMR can prepare the wide-index and wide-index glow pipelines on one lower-priority worker. Each job uses the captured state of one pipeline. The worker only reads owned shader words, layout and render-pass replicas. It never runs script rules. The first draw claims a finished handle, waits for that specific build if already running, or takes over a queued job immediately. Failed builds retry through the ordinary draw path.

The `prewarm` line reports queued jobs, ready hits, in-progress waits and their total milliseconds, queued jobs taken over by a draw, and consumed failures. Queueing and first use can fall in different intervals. A pipeline discarded without a draw need never appear as a hit or miss.

The worker queues up to 24 jobs and tracks up to 64 unclaimed predictions. When all slots are occupied, completed predictions become eligible for replacement 1,200 game frames after queueing. The worker retires the old handle before building the replacement. `evicted` counts those replacements and `late` counts later draws that had to rebuild their own retired variant. `throttled` counts requests deferred by the retention policy, while `queueFull` counts requests that found the worker queue full.

## Game frame timing

`gameLow1Fps` divides the count of the slowest 1% of game intervals (rounded up) by their combined seconds. It excludes extra presents and is local to one report window. The `refreshed` count is the subset of menu replays that update uniform values for a later game frame. The menu wait and submission costs are included in `menuCPU`, in milliseconds per game frame.

SDR menus without private targets can record into a second command pool and upload page per swapchain image while the first is in use. The presentation semaphore stays with the image. `spare` counts successful submissions on the second recording and `saturated` counts occasions when both fences were busy.

`queue driver` reports the number of game intervals measured, the number ending in focus, counts at or above 20 and 50 ms and the focused subset at or above 20 ms. Submit (including Submit2) and Present totals and maxima measure CPU time inside the original Vulkan calls. A call crossing a frame boundary contributes its full duration when it returns. A generated present contributes a call without advancing the game clock. EFMR's own menu submissions are measured separately.

The six longest intervals of at least 20 ms per window appear as `slow frame` rows. The boundary can be a present (P), the next scripted draw (D) or a Reflex marker (R). `thread` is the thread observing that boundary. When consecutive boundaries run on the same thread, `threadMcycles` gives its CPU cycle delta in millions. `drawThread` identifies the first scripted draw and the two script timestamps are entry offsets from the previous boundary. These observations cover the render path only. Thread activity can overlap. Shader work can run inside scripts, input and VM work inside UI, menu waits inside menu rendering, and prewarm waits inside first use. Avoid adding those figures together. The JSON output of `tools/frame_report.py` retains each sample in its window's `slow_frames` list.

## Pipeline cache storage

The runtime saves its private graphics pipeline cache under `ShaderCache/EFMR/graphics.vkcache` beside the active DLL. If the cache was used, a background worker can save it during a reporting interval, at most once every 30 seconds. An orderly shutdown waits for that worker and saves any further changes. The payload is limited to 64 MiB. Larger caches use the subset returned by [vkGetPipelineCacheData](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPipelineCacheData.html). An unchanged payload leaves the file untouched.

`Graphics cache load=restored` records the bytes the driver accepted at startup. Individual pipeline hits depend on the driver. A changed device, driver or cache UUID, a malformed file, or rejected data starts with an empty cache. The runtime never saves an application-supplied handle. F10 keeps the device cache alive.

For an ordinary creation call where every pipeline uses a fragment shader rewritten for visibility, the runtime can use its own cache even when the game supplies a cache. Mixed batches, custom allocators, creation flags, feedback requests, unverified extensions and busy registries preserve the caller's selection. The slowest-frame line counts the actual cache selected. `editedPrivate` is the subset of `privateCache` with a verified visibility edit. These counts describe routing, not cache hits.
