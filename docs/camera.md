# Free camera

Version 0.1.0.225 added a free camera. From version 0.1.0.228 it uses the game's ordinary controls. Version 0.1.0.231 keeps nearby characters visible. Version 1.1.0.235 reads the mouse from Unity. When the free camera is on, the keyboard, mouse, wheel and gamepad fly the game's own main camera instead of moving the character. The game then culls and renders from the new view, and computes the previous-frame matrices and DLSS motion vectors itself.

From version 1.1.0.241 the free camera gives way to loading screens, cutscenes and videos, lowers the near plane for close views, keeps moving while the game is paused, and can follow the main character. The same file can also set the field of view of the game camera. From version 1.1.0.254 the free camera can blur the scene in front of and behind a focus distance, see [Depth of field](#depth-of-field). From version 1.1.0.255 it can record keyframes and fly through them, see [Keyframes](#keyframes).

The runtime reads the optional `efmr-camera.ini` file beside the runtime DLL at startup and on F10. Leave the file absent to keep the feature off. The runtime then neither connects to the game code nor installs hooks. Use UTF-8 and at most 4096 bytes, including any BOM. An invalid file retains the previous selection.

The file needs the `[camera]` section. Every key can be omitted. These are the defaults. `toggle` has no default; the example uses `f7`.

```ini
[camera]
enabled=on
toggle=f7
pad_toggle=on
hold=f6
forward=w
back=s
left=a
right=d
up=space
down=control
roll_left=q
roll_right=e
fast=shift
reset=home
move_speed=3
turn_speed=120
roll_speed=45
wheel_zoom=1.1
mouse_turn=0.1
follow=off
fov=off
```

The free camera stays off unless the file names a `toggle` key or leaves `pad_toggle=on`. The camera module can also connect for a global field of view or close-up protection. `enabled=off` disables all three.

Key names are the same as in script key bindings: `a` to `z`, `0` to `9`, other single characters on the current keyboard layout, `f1` to `f24` except `f10`, `numpad0` to `numpad9`, `add`, `subtract`, `multiply`, `divide`, `decimal`, `up`, `down`, `left`, `right`, `prior` (Page Up), `next` (Page Down), `home`, `end`, `insert`, `delete`, `space`, `return`, `back`, `tab`, `escape`, `shift`, `control`, `alt`, `oem_2`, `oem_5` and the mouse buttons `lbutton`, `rbutton`, `mbutton`, `xbutton1` and `xbutton2`. A `vk_` prefix is accepted. Each action takes one key, not a combination. A character that has no key on the current layout is rejected. `off` unbinds an action. Two actions cannot share a key. If a script or the enabled menu uses the `toggle` or `hold` key alone, the script takes precedence. From version 1.1.0.256 the same holds for `outline_key` in `efmr-options.ini` while `outline=on`; see [Squad outline](squad-outline.md). The runtime then disables that key and writes, for example, `Free camera hold conflict key=f6` to the log. The hold function, or the keyboard switch, is then unavailable. To get it back, set the key to one that no script uses alone, for example `hold=f8` or `hold=end`, and press F10. The key names of version 0.1.0.225 (`yaw_left`, `lock`, `zoom_in`, `faster`, `zoom_speed` and the others) are no longer accepted. A file that still contains them is invalid.

## Switching

* Press `toggle` or the [gamepad chord](#gamepad-bindings) to switch the free camera on or off. The default chord is both stick clicks together. Set `pad_toggle=off` to disable the gamepad switch.
* The camera starts where the game camera is and stays there until moved. It no longer follows the character.
* Press `hold` to leave the camera in place and give the controls back to the character. This lets you play from a fixed viewpoint. Press `hold` again to fly the camera again.
* Switching off returns the view to the game camera. Only what the free camera last set is returned: anything the game camera has changed since stays as the game set it.
* The free camera cannot be switched on while the game's photo mode is open. Opening photo mode switches it off.
* The free camera also gives way to the game while it loads a map (the loading screen and its video included), plays a cutscene or a timeline dialogue, including the fades before and after, or plays a full-screen video. Any of these switches it off, and it cannot be switched on until they end. It stays off afterwards; press `toggle` to fly again.
* With `follow=on`, the camera moves with the main character while it is on, held included. Turning stays free. Switching to another character does not move the camera; it then follows the new one. Hold together with `follow=on` gives a camera that keeps its offset while you play.
* The free camera keeps working while the game is paused, for example when something sets the game's time scale to 0. Movement uses real time, not game time.

## Controls

While the free camera flies, the character ignores movement, jumps, skills and attacks, and the game camera ignores turns and zoom. Menus and other interface shortcuts still work.

| | Keyboard and mouse | Gamepad defaults |
|---|---|---|
| Move forward, back, left, right | `forward`, `back`, `left`, `right` | Left stick |
| Up, down | `up`, `down` | Right trigger, left trigger |
| Turn | Mouse | Right stick |
| Roll | `roll_left`, `roll_right` | LB, RB |
| Zoom | Wheel | D-pad up and down |
| Four times faster | Hold `fast` | Press the left stick |
| Reset | `reset` | Press the right stick |

Movement follows the camera's own view. Up and down follow the world vertical. Turning left and right rotates about the world vertical. Looking up and down stops 1 degree short of vertical. The view stays between 1 and 150 degrees. Reset returns to the game camera's position and direction, levels the roll and restores the game's field of view.

The runtime reads gamepads through the game, so every gamepad the game supports works. The runtime reads the keyboard keys above directly, whatever the game's key bindings are. Keys only respond while the game window has focus.

The mouse turns the camera while the game hides the cursor. Each frame the runtime reads Unity's `Mouse X` and `Mouse Y` axes, which report the movement of the mouse itself. It never reads or moves the cursor, which the game holds in place while hidden. Moving right turns right and moving up looks up. While the game shows the cursor, for example in a menu, the mouse does not turn the camera. The selected turn stick adds its own turn.

The game fades characters, weapons and NPCs that come close to the camera or stand between the camera and its target, and fades the main character when the camera looks steeply up or down. While the free camera is on, including while it is held, the runtime pauses these fades and restores anything already faded. Switching off resumes the game's behaviour.

The free camera lowers the near plane to at most 0.001 metres and disables physical lens mode while it controls the view. The projection still needs a positive near plane.

With the camera module enabled and the native `no_fade` option on, the regular world camera also gets the close near plane. Both camera modes protect nearby squad members from having individual meshes dropped before the main colour passes. Within 1.5 metres horizontally of a member, the runtime expands the local visibility bounds of active mesh renderers and opts those meshes out of dynamic occlusion culling. Depth testing and actual mesh positions stay unchanged. Hidden meshes and shadow-only proxies stay under game control. The runtime releases the overrides beyond 1.9 metres, when the member leaves the squad, on a scene handoff or when disabled. The log reports affected renderers under `Close view`.

## Gamepad bindings

From 1.1.0.261 the following entries are optional under `[camera]`. Omit them to keep the defaults shown here. Earlier runtimes reject unknown entries.

```ini
pad_chord=l3+r3
pad_move=left
pad_turn=right
pad_rise=rt
pad_sink=lt
pad_roll_left=lb
pad_roll_right=rb
pad_zoom_in=up
pad_zoom_out=down
pad_fast=l3
pad_reset=r3
```

* `pad_move` and `pad_turn` each take `left`, `right` or `off`. To exchange the sticks, change both lines together. Two actions cannot share an enabled stick.
* The eight single actions from `pad_rise` through `pad_reset` accept `off` or one button by Xbox position. The names are `a`, `b`, `x`, `y`, `lb`, `rb`, `lt`, `rt`, `l3`, `r3`, `up`, `down`, `left` and `right`. Here `left` and `right` mean the D-pad. Each button may serve one single action. Triggers keep their analogue travel for rise and sink. As buttons they engage at half travel.
* `pad_chord` takes two distinct buttons joined by `+` without spaces. The pair may share buttons with single actions. Pressing both toggles once and suppresses those actions until release. A button held during reload or on returning to the game must first be released. Set `pad_toggle=off` to use the single actions alone.

## Field of view

`fov` sets the vertical field of view of the game camera in degrees, from just above 10 to 150. `off` leaves it to the game. The value replaces the game's own field of view, including its changes while aiming or using skills. Cutscenes, timeline dialogues, videos, loading screens and photo mode keep the game's value. The free camera starts from this value and zooms from it. Reset returns to it.

## Speeds

* `move_speed`: metres per second, up to 1000.
* `turn_speed`: right-stick degrees per second, up to 720.
* `roll_speed`: degrees per second, up to 720.
* `wheel_zoom`: magnification per wheel notch, from just above 1 to 10. A held d-pad zooms by ten notches a second.
* `mouse_turn`: degrees per count of mouse movement, up to 10. A count is the smallest step the mouse reports, so Windows pointer speed and acceleration do not apply. The game's own mouse sensitivity does not apply.

A frame never advances by more than 0.1 seconds.

## Depth of field

Off by default. With `dof=off` or without the key, the runtime neither reads nor writes the game's depth of field, and the four keys below are unbound and free for other actions. These are the defaults once `dof=on`:

```ini
[camera]
dof=on
dof_focus=auto
dof_near=0
dof_far=4
dof_band=0.25
focus_closer=prior
focus_farther=next
blur_less=subtract
blur_more=add
```

* `dof_focus`: `auto` focuses on the main character at its current distance from the camera. A number fixes the focus distance in metres, from 0.1 to 1000.
* `dof_near`, `dof_far`: blur in front of and behind the focus, from 0 (none) to 10, the largest the game allows.
* `dof_band`: the share of the focus distance that stays sharp, above 0 and up to 1.
* `focus_closer`, `focus_farther`: while held, halve or double the focus distance each second. In `auto` mode a press fixes the focus at the current distance and moves it from there.
* `blur_less`, `blur_more`: while held, halve or double both blur amounts each second, from a sixteenth to sixteen times the configured values, at most 10.

The focus and blur keys respond only while the free camera flies, not while it is held. They follow the key rules of the free camera: each takes one key, two actions cannot share a key, and a script, the HUD shortcut or the mods shortcut that uses the key alone takes precedence, which the log reports as, for example, `Free camera focus_closer conflict key=prior`. A key already used by another action, for example `up=prior`, has to be moved first, otherwise the file is invalid. Switching the free camera on, and F10, start again from `dof_focus` and the configured blur.

The depth of field applies only while the free camera is on, held included. It gives way with the free camera to loading screens, cutscenes, videos and the game's photo mode, so these keep the game's own depth of field. Each frame, after Cinemachine has pushed the game's camera state, the runtime asks the game's `HGDepthOfField.CalcDataByDistance` for the near and far ranges at the focus distance and writes them, with `enable` on and the manual focus mode, into the main camera's depth of field component. A new calculation runs only when the focus distance, a blur amount or the band changes. Switching off, `dof=off` with F10, or a new component writes back once the game's values wherever the component still holds the runtime's own; anything the game changed since stays. The free camera has the camera's physical lens off, so the physical focus mode cannot apply.

The depth of field needs the brain hook (`PushStateToUnityCamera`). Without it, or if a field or `CalcDataByDistance` is missing after a game update, the report notes `no depth of field` and the setting has no effect.

## Keyframes

Off by default. With `path=off` or without the key, the three keys below are unbound and free for other actions, and the free camera behaves as before. These are the defaults once `path=on`:

```ini
[camera]
path=on
path_segment=3
path_loop=off
path_ease=on
path_add=insert
path_play=end
path_clear=delete
```

* `path_add` records the current view of the free camera, its position, direction, roll and field of view, as the next keyframe. Up to 64 keyframes are kept; further presses are ignored. Recording stops a playback.
* `path_play` flies from the first keyframe through every keyframe to the last, and a second press stops it. Normal playback needs two keyframes. [Dolly zoom](#dolly-zoom) can use a single keyframe.
* `path_clear` stops a playback and forgets all keyframes.
* `path_segment`: seconds from one keyframe to the next, from 0.2 to 60.
* `path_loop`: `on` starts again from the first keyframe after the last.
* `path_ease`: `on` starts and ends each pass slowly. The middle keeps its pace. `off` keeps an even pace throughout.

Each key acts once per press and only while the free camera flies, not while it is held. The key rules of the free camera apply, as for the [depth of field](#depth-of-field) keys: one key each, no key shared with another action, the depth of field keys included, and a script, the HUD shortcut or the mods shortcut that uses the key alone takes precedence (`Free camera path_play conflict key=end`).

The path runs through the keyframe positions on a smooth curve. The direction turns the shorter way from one keyframe to the next, and the field of view changes evenly. Playback runs on real time, so it also plays while the game is paused, and a frame never advances it by more than 0.1 seconds. While it plays, movement, turning and zoom are ignored. Holding the camera lets the character play while the path goes on; the keys respond again after resuming. Keyframes are in world space: with `follow=on` the camera does not follow the character during playback, and following resumes from where playback stopped. With the depth of field on, `dof_focus=auto` keeps focusing on the main character along the path.

When normal playback ends or is stopped, the free camera stays at the last pose played and flies on from there. Reset (`reset` or the right stick by default) stops a playback and returns to the game camera. Switching the free camera off, any load, cutscene, video or the game's photo mode, and reloading stop a playback. The keyframes stay in memory until `path_clear` or until the game closes.

Starting a playback moves the camera to the first keyframe at once, and so does each new pass of a loop. The game may then show one frame of smearing from the jump. The report counts these jumps.

### Dolly zoom

From 1.1.0.262, `path_mode` accepts `normal` (default) or `dolly_zoom`. A dolly zoom moves the camera and changes its field of view together to keep the apparent size of a stationary subject steady while the background changes perspective.

```ini
[camera]
path=on
path_mode=dolly_zoom
path_subject_distance=5
path_target_fov=35
path_segment=3
path_ease=on
```

1. Set `path_subject_distance` to the approximate distance in metres to the subject, from 0.1 to 1000. The default is 5. The reference point lies straight ahead of the first recorded camera. It stays fixed in the world, independently of depth of field.
2. Fly the camera to the start of the shot and centre the subject. Clear old keys with `path_clear` (Delete), then record one key with `path_add` (Insert).
3. Press `path_play` (End). With one key, the camera travels along its viewing axis over one segment. A narrower `path_target_fov` pulls back, a wider one pushes in. The target is a vertical angle from 1 to 150 degrees, default 35. Travel stops at the distance limits if the full target angle is unreachable. The generated end pose takes no keyframe slot.

With two or more keys, the camera uses the recorded positions and rotations. It replaces the later field-of-view values during playback, leaving the recorded keys intact. `path_target_fov` applies only to the single-key shot. Keep the subject in view along the path. The runtime preserves the product of the reference point's depth along the current viewing axis and the tangent of half the vertical field of view. It does not pan to track a moving subject.

The usual timing, ease and loop settings apply. A completed shot stays on its final pose. Pressing play again during the shot, clearing keys, losing focus or reloading restores the pre-shot free view and zoom. Recording during the shot captures the current view before cancelling. Reset still returns to the game view. If the path takes the reference point behind the camera, outside the distance range or beyond the lens limits, playback stops and restores the pre-shot view. The report counts these stops in `dollyStops`.

## Report

The runtime log contains a `Free camera` line when the state or a counter changes, at most once per statistics interval.

* `hooks` counts the installed engine hooks, at most 6.
* `on` shows the switch. `mode` is `free` or `held`.
* `blocked` shows whether the character's controls are blocked. `reblocks` counts how often the block had to be applied again.
* `mouseFrames` counts the frames in which the mouse turned the camera. `wheelFrames` counts the frames in which the wheel zoomed.
* `zooms` counts the game zoom requests taken over.
* `fadeClears` counts how often the runtime restored faded characters when the free camera took over.
* `yields` counts how often the free camera switched off for a load, cutscene or video. `lastYield` is `loading`, `cutscene`, `video` or `none`.
* `untickedFrames` counts the frames the runtime drove itself because the game did not update its camera, for example while paused.
* `fovPushes` counts the frames in which `fov` replaced the game's field of view.
* `overlays` counts the frames in which the runtime changed the camera.
* `failures` counts errors from the game code that the runtime caught.
* With `dof=on` the line goes on with the depth of field:
  * `dofFrames` counts the frames in which the runtime wrote it.
  * `dofRewrites` counts the frames in which the component no longer held what the runtime wrote the frame before, so the game or its camera state set it in between. Close to `dofFrames`, the game sets it on every frame and the runtime's write after the push decides; a few now and then come from the game's own depth of field changes.
  * `dofActive` is the component's own `IsActive()` after the write, `dofManual` its `manualEnable`, and `dofQuality` the main camera's `HGCamera.enableDepthOfField`, which the graphics settings can turn off. Each reads `1`, `0`, or `unread` before the first write or when the method is missing. With `dofActive=0` or `dofQuality=0` the game does not draw the blur whatever the runtime writes.
  * `dofFocus` is the focus distance in metres. `dofNear` and `dofFar` show the written range as start..end@radius.
* With `path=on` the line goes on with the keyframes: `keyframes` is the number recorded, `playing` is 1 during playback, `plays` counts the playbacks started and `jumps` counts the jumps to the first keyframe, at each start and each new pass of a loop.
* An `unavailable` line lists the missing game methods. Notes in parentheses list optional inputs that are not available.
* A note such as `TailLateTick entry shared with Foo` means that another method of the same game class starts at the same code, so the hook also receives its calls.

After a game update a hooked method can stay installed but no longer run, because the game inlined it into its callers or stopped using it. The log then shows once, for example, `Free camera hook never called: CameraManager.TailLateTick after 3600 calls of CameraManager.OnInput and CameraMono.EvaluateAllTouchedEntities`. Only methods that the game runs on every frame are checked. `HGRenderPipeline.Render` is checked after 3600 focused frames with the hooks active. `TailLateTick` and `PushStateToUnityCamera` run only in the game world, so they are checked against the calls of other world methods. `EvaluateAllTouchedEntities` is not checked: a long cutscene can pass without one call. The title screen and loading screens therefore produce no such line. The same check writes `LOD0 lock hook never called: HGRenderPipeline.CheckGloablSetting` and `UID controls hook never called: Canvas.SendWillRenderCanvases`.
