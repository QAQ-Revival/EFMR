# Free camera

Version 0.1.0.225 added a free camera. From version 0.1.0.228 it uses the game's ordinary controls. Version 0.1.0.231 keeps nearby characters visible. Version 1.1.0.235 reads the mouse from Unity. When the free camera is on, the keyboard, mouse, wheel and gamepad fly the game's own main camera instead of moving the character. The game then culls and renders from the new view, and computes the previous-frame matrices and DLSS motion vectors itself.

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
```

The feature stays off unless the file names a `toggle` key or leaves `pad_toggle=on`.

Key names are the same as in script key bindings: `a` to `z`, `0` to `9`, other single characters on the current keyboard layout, `f1` to `f24` except `f10`, `numpad0` to `numpad9`, `add`, `subtract`, `multiply`, `divide`, `decimal`, `up`, `down`, `left`, `right`, `prior` (Page Up), `next` (Page Down), `home`, `end`, `insert`, `delete`, `space`, `return`, `back`, `tab`, `escape`, `shift`, `control`, `alt`, `oem_2`, `oem_5` and the mouse buttons `lbutton`, `rbutton`, `mbutton`, `xbutton1` and `xbutton2`. A `vk_` prefix is accepted. Each action takes one key, not a combination. A character that has no key on the current layout is rejected. `off` unbinds an action. Two actions cannot share a key. If a script or the enabled menu uses the `toggle` or `hold` key alone, the script takes precedence. The runtime then disables that key and writes, for example, `Free camera hold conflict key=f6` to the log. The hold function, or the keyboard switch, is then unavailable. To get it back, set the key to one that no script uses alone, for example `hold=f8` or `hold=end`, and press F10. The key names of version 0.1.0.225 (`yaw_left`, `lock`, `zoom_in`, `faster`, `zoom_speed` and the others) are no longer accepted. A file that still contains them is invalid.

## Switching

* Press `toggle`, or press both sticks of a gamepad together, to switch the free camera on or off. Set `pad_toggle=off` to disable the gamepad switch.
* The camera starts where the game camera is and stays there until moved. It no longer follows the character.
* Press `hold` to leave the camera in place and give the controls back to the character. This lets you play from a fixed viewpoint. Press `hold` again to fly the camera again.
* Switching off returns the view to the game camera.
* The free camera cannot be switched on while the game's photo mode is open. Opening photo mode switches it off.

## Controls

While the free camera flies, the character ignores movement, jumps, skills and attacks, and the game camera ignores turns and zoom. Menus and other interface shortcuts still work.

| | Keyboard and mouse | Gamepad |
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

The mouse turns the camera while the game hides the cursor. Each frame the runtime reads Unity's `Mouse X` and `Mouse Y` axes, which report the movement of the mouse itself. It never reads or moves the cursor, which the game holds in place while hidden. Moving right turns right and moving up looks up. While the game shows the cursor, for example in a menu, the mouse does not turn the camera. The right stick adds its own turn.

The game fades characters, weapons and NPCs that come close to the camera or stand between the camera and its target. While the free camera is on, including while it is held, the runtime pauses this fade and restores anything already faded. Switching off resumes the game's behaviour.

## Speeds

* `move_speed`: metres per second, up to 1000.
* `turn_speed`: right-stick degrees per second, up to 720.
* `roll_speed`: degrees per second, up to 720.
* `wheel_zoom`: magnification per wheel notch, from just above 1 to 10. A held d-pad zooms by ten notches a second.
* `mouse_turn`: degrees per count of mouse movement, up to 10. A count is the smallest step the mouse reports, so Windows pointer speed and acceleration do not apply. The game's own mouse sensitivity does not apply.

A frame never advances by more than 0.1 seconds.

## Report

The runtime log contains a `Free camera` line when the state or a counter changes, at most once per statistics interval.

* `hooks` counts the installed engine hooks, at most 5.
* `on` shows the switch. `mode` is `free` or `held`.
* `blocked` shows whether the character's controls are blocked. `reblocks` counts how often the block had to be applied again.
* `mouseFrames` counts the frames in which the mouse turned the camera. `wheelFrames` counts the frames in which the wheel zoomed.
* `zooms` counts the game zoom requests taken over.
* `fadeClears` counts how often the runtime restored faded characters when the free camera took over.
* `overlays` counts the frames in which the runtime changed the camera.
* `failures` counts errors from the game code that the runtime caught.
* An `unavailable` line lists the missing game methods. Notes in parentheses list optional inputs that are not available.
