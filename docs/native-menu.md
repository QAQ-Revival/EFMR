# Native outfit menus

See [Native colour palette](native-palette.md) for a hue wheel, strength slider, target buttons and author-defined colour actions.

## Publishing menu state to other scripts

Add `menu-state` alongside `menu` in the manifest to publish any of these optional outputs from a native menu. Use a distinct nonpersistent variable for each output. Existing script consumers can keep their original namespace.

```ini
[NativeMenuWardrobe]
state_open = $in_menu
state_page = $page
state_held = $dragging
state_pad = $using_pad
state_pad_x = $pad_x
state_pad_y = $pad_y
```

The controller publishes once after all menus have processed keys, page changes, pointer capture and focus transfers. Ordinary `[Present]` lines read the previous update. Use `post run = CommandListPalette` to consume the new values on the same frame. Only the final owner reports an open menu. Closing, deactivation or focus loss clears all six outputs. Reopening restores the controller's selected page.

`state_held` follows an active slider or drag control. `state_pad` indicates that the controller cursor drives hit testing. The cursor coordinates are in design units and remain available while the menu is open. Mouse movement returns control to the mouse. These outputs never save or restore an outfit.

## Declaring controls

Declare `menu` alongside `base-textures` in the package manifest. A native menu uses EFMI variables and ordinary texture resources. The runtime supplies the control logic and quad shaders. This example expects an existing `outfit.dds` in the same directory as the entry.

```ini
[Constants]
global $active = 1
global persist $outfit = 0
global persist $tint = 0.5
global persist $saved_tint = 0.5

[ResourceOutfit]
filename=outfit.dds

[NativeMenuWardrobe]
active=$active
design=1000,500
toggle=f7,xb_start
cursor=120,120
move=-20,0,xb_dpad_left
move=20,0,xb_dpad_right
move=0,-20,xb_dpad_up
move=0,20,xb_dpad_down
accept=xb_a
alternate=xb_x
close=escape,xb_b
panel=*,60,60,350,220,none
button=1,90,90,70,70,ResourceOutfit,NativeActionNext
slider=1,90,180,290,24,none,$tint,0,1
button=1,90,220,290,30,none,NativeActionLoad,NativeActionSave

[NativeActionNext]
cycle=$outfit,3

[NativeActionSave]
copy=$saved_tint,$tint

[NativeActionLoad]
copy=$tint,$saved_tint
```

The `active` expression is required. Bind it to the actual outfit's availability. An optional `character` expression gates shortcuts and the closed-menu opener. A menu releases its input focus when disabled, hidden or unfocused. A currently focused legacy modular menu takes priority.

* `design` specifies the coordinate units. `canvas=x,y,width,height` places that region in normalized window coordinates. Control rectangles use top-left design coordinates. A page of `*` displays the control on all pages. Page 1 opens first unless the section specifies another `page`.
* A `panel`, `button` or `slider` starts with page, x, y, width, height and image resource. Use `none` for the built-in background. Buttons append a primary and optional secondary action. Sliders append the destination variable, start and end values, with an optional fractional edge inset below 0.5.
* An `opener` takes x, y, width, height and an image. A `shortcut` takes the destination page followed by keys. A `move` takes a horizontal and vertical step before the keys. Key lists contain alternatives. Each alternative can be a chord. Mouse actions default to left and right buttons.
* Native actions run ordered assignments. `set` takes a variable and number. `cycle` takes a variable and count. `copy` takes destination and source, optionally gain and offset, then an optional low and high clamp. `wheel` and `unwheel` take a destination, source, radius and centre variable. `page` changes the page and `close=1` dismisses the menu.
* Presets save, load and reset only fields explicitly assigned by their actions. Declare the values to keep as `global persist`. The native runtime reads the existing values and saves its own changes in `efmr-user.ini`.

## Conditional actions

Add `menu-actions` to the manifest alongside `menu` to call a scalar command list from the last line of a native action.

```ini
[NativeActionEars]
cycle=$ears,2
run=CommandListChoose

[CommandListChoose]
if $ears
    $hat=0
endif
```

The callback sees the edited values before the page changes and before the frame's `Present post` commands. A callback may use arithmetic, local variables, conditions, pointer coordinates, time and static calls to other unique command lists in the same native package. Local declarations without an initializer start at zero. The loader checks all branches and nested targets, including those defined in later entries. Resource operations, rendering, compute dispatches and recursion are invalid. A runtime conflict or invalid assignment rolls the edit group back, including pending persistence changes.

## Pointer pads and independent shortcuts

Declare `menu-input` along with `menu` to use the following fields.

```ini
active_shortcut=2,ctrl b
cursor_bounds=150,100,850,400
drag=2,100,50,200,200,ResourceWheel,$x,$y,$held,NativeActionMove,NativeActionReset
```

An active shortcut can open a page outside the character screen. Like an explicit character shortcut, it transfers focus between native menus. A focused legacy menu retains priority. The opener still requires the character condition. Cursor bounds are left, top, right and bottom in design units.

A drag starts inside the rectangle and updates the two variables relative to its top-left corner. Its bottom-right corner is (1,1). Coordinates can extend beyond the rectangle during capture so the action can apply a circular limit without losing direction. Use a nonpersistent variable for the held flag. Release, page changes and loss of focus clear it. The move action runs on each captured frame. The optional secondary action can reset the control. Gamepad confirmation does not sample the mouse position.

## Mouse input over menus

While any native menu widget is on screen, including a closed menu's opener and a showing tooltip, the runtime subclasses the game window. A mouse button pressed on a drawn widget does not reach the game, and neither does its release, even when the pointer leaves the widget first. Wheel input over a widget, or during such a press, is also withheld. Presses that start elsewhere, their releases and pointer movement still reach the game. Window messages and raw mouse input are filtered separately, so the game never sees half of a press. Menus still read buttons from the hardware state. Keyboard input is not filtered.

The subclass is installed on the window's own thread when the first widget appears. It is removed after the last widget disappears and no swallowed press is still held. Focus loss forgets held presses. The log records `Menu input filter attached`, then `Menu input filter detached` with the number of swallowed window messages and raw packets. If installation fails, the log reports `Menu input filter unavailable` once and the menu works without filtering.

## Conditional layers and scrolling

Declare `menu-visuals` alongside `menu`. Place each style immediately after the panel, button, slider or drag pad it belongs to.

The menu-level `canvas` can now use expressions for the four normalized coordinates. For example, `canvas=$left,$top,0.5*window_height/window_width,0.8` keeps the width at half the window height. A menu-level `tooltip_default=ResourceLegend,60,430,380,44` draws a legend only while no control tooltip is showing.

For an opener whose position is independent of the panel, add `screen-opener` to the manifest and use `screen_opener=$left,$top,$width,$height,ResourceOpen`. All four expressions are normalized to the game window. Moving or resizing the panel leaves the icon and its hit area at those coordinates. A menu accepts one opener.

```ini
button=1,100,160,80,100,ResourceOutfit,NativeActionNext
offset=0,-$scroll
clip=60,120,380,300
enabled_if=$unlocked
tooltip=ResourceHelp,60,430,380,44,0.25
panel=1,100,160,80,100,ResourceSelected
offset=0,-$scroll
clip=60,120,380,300
visible_if=$outfit == 1
```

The two offset expressions move the control in design pixels. The clip rectangle stays fixed. Only its intersection with the moved control is drawn or accepts new clicks. Sliders and drag pads continue to measure against the complete control. Conditional panels can overlay a button without taking input. A disabled button blocks clicks on controls underneath it. A tooltip specifies an image, an independent destination rectangle and the hover delay in seconds.

## Legacy Present draws

For a `CustomShader` called from `Present`, use `draw=vertices,firstVertex` or `drawinstanced=vertices,instances,firstVertex,firstInstance`. A zero count draws nothing. Vertex and pixel HLSL files can include relative headers. The vertex shader generates positions without a vertex buffer.

Each draw can use up to eight floating-point 2D texture bindings across `vs-t0` through `vs-t127` and `ps-t0` through `ps-t127`. The same register number in the two stages can refer to different textures. Existing shaders can still read the pixel atlas at `t100` in both stages. The renderer provides `IniParams` and the `s0` sampler. A missing required image or an unsupported shader interface skips that draw. F10 reloads the shader files.

## Private colour passes in Present

Clear a private `Texture2D` before its first draw in each Present. You can supply [clear values](draw-analysis.md#clear-values), for example `clear=ResourceLayer 0 0 0 1` for opaque black. Set `o0=set_viewport ResourceLayer` to use the image's dimensions, then reference it in a later shader. Multiple writes can blend into the layer. Use `o0=set_viewport bb` to draw the result onto the window.

```ini
[ResourceLayer]
type=Texture2D
format=R16G16B16A16_FLOAT
width=512
height=256

[Present]
clear=ResourceLayer
run=CustomShaderFill
run=CustomShaderDisplay

[CustomShaderFill]
vs=triangle.hlsl
ps=fill.hlsl
o0=set_viewport ResourceLayer
blend=disable
topology=triangle_list
draw=3,0

[CustomShaderDisplay]
vs=triangle.hlsl
ps=display.hlsl
o0=set_viewport bb
ps-t1=ref ResourceLayer
blend=add src_alpha inv_src_alpha
topology=triangle_list
draw=3,0
ps-t1=null
```

The renderer keeps up to eight private images and 96 MiB per swapchain image. Each pass writes one single-mip colour image. The device must support sampling, linear filtering and blending for its format. Files, imported game attachments, depth and compute-owned images cannot be private targets. A failed shader or a pass that samples its own destination makes that layer unavailable to dependent draws until the next clear. Other window draws continue.
