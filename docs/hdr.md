# HDR10 output

Version 0.1.0.227 can present the game in HDR10 (A2B10G10R10 with the ST 2084 transfer function and BT.2020 primaries). The game still renders its usual SDR picture. The runtime encodes that picture for the display and adds highlights from the game's scene colour before tone mapping.

Settings live in the optional `efmr-hdr.ini` beside the runtime DLL. Without the file, HDR output is off and the runtime behaves exactly as earlier versions. Use UTF-8 and at most 4096 bytes, including any BOM. These are the defaults. Keys can be omitted.

```ini
[hdr]
enabled=off
paper_white=203
peak=auto
highlights=1
curve=gamma22
```

* `enabled` takes `on` or `off`. It applies when the game creates its swapchain, normally at startup and when the window, resolution or frame generation changes. Restart the game after changing it. With `off`, or without the file, the runtime installs no additional hooks and passes the game's swapchain request through unchanged.
* `paper_white` is the brightness of SDR white, including the game interface and the native menu, in nits. Range 80 to 500.
* `peak` is the brightest output in nits, 400 to 10000. `auto` uses the maximum luminance that Windows reports for the display showing the game, or 1000 if none is reported. Highlights roll off smoothly from half this value.
* `highlights` scales the extra brightness above the SDR picture, from 0 to 2. 0 shows the SDR picture at paper white. 1 follows the extended tone curve. Values in between compress highlights.
* `curve` selects how SDR values are decoded: `gamma22` (the usual monitor response, darker shadows) or `srgb` (the piecewise sRGB curve).

All keys except `enabled` take effect at the next frame after F10. A malformed file leaves the last valid selection in effect.

## Requirements

* Windows HDR must be on for the display. The runtime enables HDR output only when the display offers A2B10G10R10 with HDR10 ST 2084 to Vulkan. Otherwise the game stays SDR for that swapchain.
* With DLSS frame generation, the runtime asks Streamline for an HDR10 swapchain. Generated frames are interpolated from the encoded picture.
* If the runtime cannot set up HDR output, it keeps the game in SDR for the rest of the session. Restart the game or set `enabled=off`.

## How it works

The game draws into runtime images in its own SDR format. At each game present, a full-screen pass reads that picture and writes HDR10 into the swapchain image, or into the image Streamline uses for frame generation.

* Hue and saturation always come from the game's own grading. Midtones and shadows are identical to SDR. Only pixels that the game's tone curve compressed into its shoulder gain brightness.
* The game interface keeps its SDR appearance at paper white. Highlights fade out under translucent interface elements. Where world-space labels cover the scene, the SDR picture is shown.
* The native menu and text are drawn before encoding, also at paper white. With frame generation they are interpolated together with the game interface.
* Frames without a scene colour show only the SDR picture at paper white.
* Screenshots and photos taken by the game still read the SDR picture.

## Which pictures have highlights

The highlights come from a second run of the game's final post-processing program (HGRP/PostProcessing/UberPost). After the game's pass ends, the runtime draws the same full-screen triangle with the same inputs into its own 16-bit floating-point image. The program is changed to write the scene colour that it would pass to the grading LUT, after exposure, bloom and vignette. The game's own picture is not changed.

* With highlights: the open world, dialogue, cutscenes and character screens drawn through the UberPost pass, including chromatic aberration, vignette and the radial blur. When `radial_blur=off` removes the blur from the game's picture, it is also removed from the highlights.
* SDR picture only:
  * full-screen menus and loading screens, which have no UberPost pass;
  * UberPost variants with a user LUT (USER_LUT), graded through two LUTs;
  * the black-and-white flash (UberPost_BWFlash), which replaces the scene with a two-tone image;
  * the UI composite and fisheye passes, which have no LogC grading.
* If `enabled` is switched on with F10 after startup, frames stay SDR-only until the game restarts. The second programs are prepared only when the game creates its pipelines.

The runtime recognises the program from its code, not from its hash, so game updates that keep the structure keep working. If any step fails, that frame shows the SDR picture; the game's own picture is never affected.
## Log

At startup and F10 the log shows `HDR settings` with the values read. With frame generation available it also shows `Streamline swapchain hooks installed`. At each swapchain creation the log shows `HDR output on` with the display's reported peak and the Windows HDR state, or `HDR output off` with the reason, followed by `HDR swapchain` with the number of images. `HDR output failed` means the session continues in SDR. The interval report adds `HDR encoded=` (encoded presents), `scene=` (with highlights), `sdrOnly=` (SDR picture only) and `failed=`. Captures name the game's images as `swap` images in the game's own format.

The highlight source writes these lines:

* `HDR scene twin ready` once, when the first UberPost pipeline has its second program. `HDR scene twin unavailable` means one could not be created.
* `HDR scene image WxH` when the runtime creates or resizes its scene image, the size of the game's final pass.
* `HDR scene blit scale=x,y bias=x,y flip=x,y` at the first frame and whenever the game's final copy to the screen image changes its mapping. Typical values are scale 1,1, bias 0,0 and one flipped axis.
* `HDR scene skipped reason=…` once per reason when a frame falls back to SDR only. `pipeline`: the UberPost pipeline has state that cannot be replayed; the line names it, for example `dynamic=<VkDynamicState number>`, `layout=pushConstantsOrUnknown`, `renderPass=none` or `colours=<mask>`. Depth, stencil, line width and blend-constant state is accepted. `twin`: no second program for this pipeline. `sets`, `vertices`, `indices`, `viewport`, `scissor`, `lut`, `target`: an input of the draw was not tracked. `restore-not-primary`, `restore-query`, `restore-unbound(<fn>)`, `restore-dynamic-after`, `restore-pipeline`, `restore-vertices`, `restore-index`, `restore-viewport`, `restore-scissor`: the game's bindings after the pass could not be restored, so nothing was added. `dynamic`: the pipeline bound at the end of the pass keeps a depth, stencil, blend-constant or other state dynamic that the UberPost pipeline does not. `area`: the pass does not start at the image origin. `image`: the scene image could not be created. `blit-blocks`, `blit-unmapped`, `blit-values`: the final copy's mapping could not be read or is not a plain copy.
