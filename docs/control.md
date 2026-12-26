# Manager control pipe

From version 1.1.0.248, QAQR and other tools on the same computer can operate the loaded mods through a named pipe instead of sending keys to the game window. The pipe works while the game is in the background. Every request gets a reply that says whether it took effect. A tool can reload the scripts, hide and show all mods, list the controls that mods declare, and use those controls. The pipe cannot read or write files, run code or read memory.

## Connecting

The pipe is `\\.\pipe\EFMR.Control.<pid>`, where `<pid>` is the process id of `Endfield.exe` as reported in `loader-status.json`. The runtime creates the pipe when it starts. The log records `Control pipe EFMR.Control.<pid>`, or `Control pipe unavailable error=<code>` with a Win32 error.

1. Open the pipe with `CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)`.
2. Call `SetNamedPipeHandleState` with `PIPE_READMODE_MESSAGE`.
3. Check that `GetNamedPipeServerProcessId` returns the game's process id.

The pipe serves one client at a time. Opening it while another client is connected fails with `ERROR_PIPE_BUSY` (231). Wait with `WaitNamedPipeW` and try again. The runtime closes a connection that sends no request for 30 seconds, and one that does not read its reply within 5 seconds. Connect for a batch of requests rather than keeping the pipe open.

### Who can connect

* The pipe accepts only local clients.
* Its access list admits SYSTEM and the user account that runs the game. When the game runs elevated, it also admits elevated administrators.
* Its integrity label equals the game's own level and forbids reading and writing from below it. A process that is not elevated cannot connect to an elevated game. QAQR must run elevated, as the loader already requires.
* The runtime creates the pipe as the first instance of its name. If another process already holds the name, the runtime does not serve and logs error 5, or 231 when that process allows only one instance. A client that checks the server's process id cannot be deceived by such a process.

## Messages

Each request is one pipe message of at most 1024 bytes. Each reply is one pipe message of UTF-8 JSON, at most 1 MiB. Send the next request only after reading the reply.

```
efmr/1 <id> <command> [<argument> ...]
```

* A request consists of printable ASCII words separated by single spaces. One final LF or CRLF is allowed.
* `efmr/1` is the protocol version. A different number returns the `version` error.
* `<id>` is chosen by the client and returned in the reply. It has 1 to 64 characters from `A-Z`, `a-z`, `0-9`, `.`, `_` and `-`.
* A number is a decimal integer from 0 to 4294967295 without a sign or leading zeros.
* A slider value is a finite decimal number of at most 32 characters, for example `0.5`, `-2` or `1.5e-1`.

Every reply has these fields.

| Field | Meaning |
|---|---|
| `protocol` | Always `1`. |
| `id` | The request's identifier, or an empty string if it could not be read. |
| `ok` | `true` if the request took effect. |
| `error` | Only when `ok` is `false`. See [Errors](#errors). |

Clients should ignore unknown fields, which future versions may add.

## Commands

| Request | Effect |
|---|---|
| `status` | Reports the runtime version and state. |
| `reload` | Reloads the scripts as F10 does and replies when the reload has settled. |
| `mods hide`, `mods show` | Hides or shows every mod, as `mods_key` does. |
| `hotkeys` | Lists the loaded key bindings, their source files and shortcut conflicts. |
| `files <generation> <offset>` | Lists the current script sources one page at a time. |
| `list` | Lists script keys, native menu controls and available animation tracks. |
| `play <generation> <track>` | Resumes the track and selects it in its group. |
| `pause <generation> <track>` | Holds the active track in place. |
| `speed <generation> <track> <value>` | Sets a finite playback multiplier from 0.1 through 4. |
| `key <generation> <key> [back]` | Uses a script key once. |
| `button <generation> <menu> <control> [secondary]` | Uses a native menu button. |
| `slider <generation> <menu> <control> <value>` | Sets a native menu slider. |

### Animation tracks

When the scripts provide [animation tracks](animation.md), `list` includes an `animations` array. Each entry has an `index`, a relative `source` path, a display `name`, a `group` (empty for an independent track), `active`, `paused` and `speed`. Send the entry's index with the generation from the same reply. After switching groups, read the list again to see which tracks are active. An old generation returns `stale`, hidden Mods return `mods_hidden` and an inactive track cannot be paused.

### status

The pipe answers `status` itself, even before the game's first frame or while the game presents no frames.

```json
{"protocol":1,"id":"s1","ok":true,"version":"1.1.0.250 1a2b3c4d5e6f","ready":true,"generation":4,"hidden":false,"menuOnly":false,"reloading":false,"scripts":31,"nativeEntries":26,"fallbackPacks":0,"failures":0}
```

| Field | Meaning |
|---|---|
| `version` | Runtime version and build, as in the log's first line. |
| `ready` | Frames are running. Every other command returns `not_ready` while this is `false`. |
| `generation` | Identifies the loaded script set. See [Generations](#generations). |
| `hidden` | All mods are hidden. |
| `menuOnly` | The `menu_only` setting is on. |
| `reloading` | A reload is in progress. |
| `scripts`, `nativeEntries`, `fallbackPacks` | Loaded script files, native entries and native packs that fell back to their legacy scripts. |
| `failures` | Loading faults of the current script set. |

`status` is published after each frame. A field can lag a change by one frame.

### reload

`reload` starts the same background reload as F10. The reply arrives when the reload has settled, which can take several seconds. A reload requested while another is in progress replaces it, and both requests receive the result of the last one.

```json
{"protocol":1,"id":"r1","ok":true,"generation":5,"scripts":31,"nativeEntries":26,"fallbackPacks":0,"shaderConflicts":0,"failures":0,"unprovided":0,"ms":42.7}
```

`unprovided` counts variables that some expression reads but no declaration, assignment or runtime output provides. They always read as zero. The log names each one; see [Unprovided variables](draw-analysis.md#unprovided-variables). `ms` is the time the render thread spent switching to the new scripts. If the runtime keeps the current scripts, the reply has `"error":"reload_failed"` and a `reason`.

| `reason` | Cause |
|---|---|
| `loading` | The new scripts could not be read or compiled. |
| `save` | Pending menu values could not be saved before the switch. |
| `initialize` | The new scripts failed to start. |

### mods

`mods hide` shows the game's original draws, and `mods show` restores the mods. It works even when `mods_key` is `off`.

```json
{"protocol":1,"id":"m1","ok":true,"hidden":true,"changed":true}
```

`changed` is `false` if the mods were already in the requested state. A reload shows the mods again.

### hotkeys

Send `efmr/1 h hotkeys` to inspect the current bindings. Older runtimes return `unknown_command`. A client can still use their `list` for script keys, subject to its size limit.

The reply carries `generation`, `hidden`, `menuOnly`, `menu` and `outline` from the running game. From 1.1.0.278, `outline` follows `outline_key` at once. `camera` contains the switches `present`, `enabled`, `padToggle`, `dof` and `path`. From 1.1.0.261, `camera.pad` contains the eleven [gamepad bindings](camera.md#gamepad-bindings) as strings under their original `pad_` names, including defaults for omitted fields. The chord stays in the reply when `padToggle` is false. Changes to files on disk enter this snapshot only when the runtime loads them. This request never builds the menu control list, reads script variables or executes expressions.

| Field | Meaning |
|---|---|
| `files` | Deduplicated UTF-8 paths relative to the runtime folder, with backslashes. Only files declaring a loaded key or menu appear. The path identifies the actual source of the section header, including a selected `.vkini`, `.efvk` or joined `.efpart`. |
| `keys` | Script keys in the same order and format as the full `list`, with `file` in place of `variables`. |
| `menus` | Each menu's `index`, `file`, `scope`, `section`, `active`, `open`, current `page` and `bindings` in runtime order. |
| `shortcuts` | Framework shortcuts and, when the camera settings are present, its keyboard bindings. |

`file` is a zero-based index into `files`, or `null` if the source cannot be reported safely. Group by file even when several packages use the same namespace. An absolute or parent-relative scope becomes an empty string.

Each binding has `event`, `chords` and `enabled`. The events are `toggle`, `open_at`, `primary`, `secondary`, `hold`, `accept`, `alternate`, `close`, `move`, `shortcut` and `active_shortcut`. The last two have a numeric target `page`, including zero. Movement has `dx` and `dy` in design pixels. The runtime includes default bindings and expands controller alternatives for both menus and script keys.

`active` reports the menu input state at its last update, including focus and viewport checks. `enabled` applies the binding's active, character or open condition and the global hide switch. A press can still require a fresh edge, menu focus or a hit on a particular control. A closed or inactive menu can reserve a key for the entire generation.

Each shortcut gives its `id`, selected `key` (`"off"` when unbound) and `disabledBy`. The original framework ids are `framework:hud_key`, `framework:mods_key` and `framework:outline_key`. From 1.1.0.260, `framework:reload`, `framework:capture` and `framework:skip` report the [selected keyboard shortcuts](visibility.md#keyboard-shortcuts). The top-level boolean `hunting` reports whether capture is enabled, even for temporary captures. Both hunting rows remain present while disabled. Skip also requires a specific draw filter.

Camera ids use `camera:` followed by the action name from `efmr-camera.ini`. A non-null `disabledBy` means configuration cleared that binding after a conflict. For example, these rows show a script, a menu and a framework shortcut taking priority.

```json
[
  {"id":"framework:hud_key","key":"f6","disabledBy":{"key":0}},
  {"id":"framework:mods_key","key":"f7","disabledBy":{"menu":0,"binding":1}},
  {"id":"framework:outline_key","key":"f9","disabledBy":null},
  {"id":"camera:toggle","key":"f9","disabledBy":{"row":"framework:outline_key"}}
]
```

Indices refer to this reply's `keys`, `menus` and the selected menu's `bindings`, starting at zero. Where several script or menu bindings claim the same single key, the first match in runtime order identifies the winner. A null result means no conflict disabled the shortcut. Feature switches still apply.

### files

Take `generation` from `status` or `hotkeys` and start at offset `0`. For example, `efmr/1 f files 5 0` can return a single page.

```json
{"protocol":1,"id":"f","ok":true,"generation":5,"files":["Mods\\Pack\\main.efvk","Mods\\Pack\\menu.efpart"],"next":null}
```

Use each non-null `next` as the next request's offset with the same generation. Treat it as an opaque, strictly increasing integer. Pages contain up to 512 paths and may end earlier to fit the 1 MiB reply limit. `null` ends the listing, including an empty first page. A nonzero offset at or beyond the end returns `range`. On `stale`, discard the pages and restart with the new generation. Older runtimes return `unknown_command`.

The runtime indexes the active compiler's source records on the first request of a generation. Queries work while mods are hidden and never scan the disk. Each path is relative to the runtime folder. The list includes selected scripts without key bindings, explicit includes, and each joined `.efpart` after its entry. On native package fallback it lists only the scripts actually selected. The bootstrap `d3dx.ini`, manifests, assets and skipped files are outside this list. Joined parts can make the path count exceed the `scripts` count from `status`. Indices from `hotkeys` refer only to that reply's own file table.

### list

`list` returns the controls of the current generation.

```json
{"protocol":1,"id":"l1","ok":true,"generation":5,
 "keys":[
  {"index":0,"scope":"mods\\outfits\\coat.ini","section":"keycoat","type":"cycle","keys":["f8"],"back":["f6"],"steps":3,"current":1,"on":true,
   "variables":[{"name":"$\\mods\\outfits\\coat.ini\\coat","value":1}]}],
 "menus":[
  {"index":0,"scope":"panel","section":"nativemenuwardrobe","active":true,"open":false,"page":1,
   "controls":[
    {"id":1,"kind":"button","page":1,"image":"resource\\panel\\outfit","enabled":true,
     "primary":{"writes":[{"variable":"$\\panel\\outfit","kind":"cycle","operand":3,"value":0}],"page":null,"close":false,"run":false},
     "secondary":null},
    {"id":2,"kind":"slider","page":1,"image":null,"enabled":true,"variable":"$\\panel\\tint","value":0.5,"min":0,"max":1}]}]}
```

The reply is a single line. It is wrapped here for reading.

When the full reply would exceed 1 MiB, the runtime returns a subset with `"truncated":true`, `totalKeys`, `totalMenus` and `totalControls`. The totals count entries before filtering. The subset keeps keys with forward chords that can be pressed remotely, enabled sliders and enabled buttons that write values or run commands in active menus. Whole entries can be omitted to stay within the limit. A partial list can be empty. Always address actions by the returned `index` and `id` fields, which keep their original values even when there are gaps. A complete reply omits the four extra fields.

`keys` lists every `[Key…]` section of the loaded scripts in load order. Presets are not listed.

| Field | Meaning |
|---|---|
| `index` | The `<key>` argument of `key`. |
| `scope` | The file's `namespace`, or else its path below the runtime folder, in lower case. Files of one mod share a folder prefix. |
| `section` | The section name in lower case. |
| `type` | `activate`, `hold`, `toggle` or `cycle`. |
| `keys`, `back` | The compiled chords that use the key and step a cycle back, including controller alternatives. |
| `steps` | Number of steps. A cycle has one step for each column. |
| `current` | The step last used, or `null`. |
| `on` | A toggle or held key is in effect. |
| `variables` | Every variable that the key's steps assign, with its current value. |

`menus` lists every native menu in load order.

| Field | Meaning |
|---|---|
| `index` | The `<menu>` argument of `button` and `slider`. |
| `scope`, `section` | As for keys. |
| `active` | The menu's `active` expression is nonzero and the `menu` setting is on. Controls of an inactive menu cannot be used. |
| `open` | The menu is open on screen. |
| `page` | The menu's current page. A button can change it. |
| `controls` | Buttons and sliders. Panels and drag pads are omitted. |

Each control has these fields.

| Field | Meaning |
|---|---|
| `id` | The `<control>` argument. It is the control's position among all controls of the section, from 1, so the ids of a menu can have gaps. |
| `kind` | `button` or `slider`. |
| `page` | The page that shows the control, or `null` for every page. |
| `image` | The image resource, or `null` for the built-in background. Use it to recognise a control. |
| `enabled` | The control is visible and enabled now. Only enabled controls can be used. |

A button has `primary` and `secondary`, each `null` or an action.

| Field | Meaning |
|---|---|
| `writes` | Assignments in order. `variable` and its current `value`. `kind` is `set` with `operand` as the assigned value, `cycle` with `operand` as the count, `copy`, or `other`. |
| `page` | The page that the action opens, or `null`. |
| `close` | The action closes the menu. |
| `run` | The action calls a command list. |

A button whose action sets a variable to a fixed value, together with the current value of that variable, tells whether the corresponding choice is selected.

A slider has `variable`, its current `value`, and `min` and `max`, the range of values the slider can produce.

### key

`key <generation> <key>` acts as a short press of the key. `back` steps a cycle backwards. The key runs its conditions, transitions and command lists exactly as for a real press, without its `delay`. An `activate` or `cycle` key is released on the next frame, which runs its release commands, unless the player is holding it. A `toggle` key changes state. A `hold` key cannot be used and returns `unsupported`.

```json
{"protocol":1,"id":"k1","ok":true}
```

The result `unavailable` means that the step's condition is false, or that a cycle without wrapping is already at its end. Nothing changes in that case.

### button and slider

`button <generation> <menu> <control>` runs the button's primary action, and `secondary` runs its secondary action. `slider <generation> <menu> <control> <value>` sets the slider's variable to the value. The value must lie between `min` and `max`, inclusive.

The menu does not need to be open, the control does not need to be on the current page, and the game window does not need focus. The control must be enabled and its menu active. The action applies as a click would. It assigns its variables, runs its command list, changes the page or closes the menu, and the runtime saves persistent values to `efmr-user.ini` as for a click.

```json
{"protocol":1,"id":"b1","ok":true}
```

## Generations

`generation` changes whenever another script set takes over, after a reload or when the game recreates its device. Indices of keys and menus are valid only within the generation that `list` reported. A `key`, `button` or `slider` request with any other generation returns `stale`. List again before retrying.

## Errors

| `error` | Meaning |
|---|---|
| `malformed` | The request does not follow the format. |
| `version` | The protocol version is not `1`. |
| `too_long` | The request exceeds 1024 bytes. |
| `unknown_command` | The command is not known. |
| `not_ready` | No frames are running, or the game's device closed while the request waited. |
| `stale` | The generation does not match. |
| `not_found` | No key, menu or control has that index. |
| `unsupported` | A `hold` key, `back` on a key that is not a cycle, a slider used as a button or the reverse, or a button without that action. |
| `inactive` | The menu's `active` expression is zero. |
| `unavailable` | The control is hidden or disabled, or the key did nothing. |
| `range` | The slider value is outside `min` and `max` or the file cursor is out of bounds. |
| `menu_disabled` | `menu=off` in `efmr-options.ini`. |
| `mods_hidden` | All mods are hidden. Keys and controls do not change while hidden. |
| `failed` | A script fault stopped the action. A menu action is rolled back. The log's fault summary counts the fault. |
| `reload_failed` | The reload kept the current scripts. See `reason`. |
| `too_large` | The complete `hotkeys` snapshot or a single file entry cannot fit in a reply. Older runtimes also return this error for an oversized `list`. |
| `timeout` | The game did not handle the request in time. |
| `closing` | The runtime is shutting down. |

## Timing

* The pipe has its own thread. `status` never waits for the game.
* Every other request runs on the render thread at the next presented frame, where the scripts run. `reload`, `mods`, `hotkeys`, `files` and `list` run before the scripts. Keys apply where pressed script keys apply, and buttons and sliders where native menus handle input, both after the `[Present]` commands and before the `post` commands of that frame. The next frame draws with the result.
* A reply to `key`, `button` or `slider` is sent after that frame's scripts. The next `list` shows the new values.
* A menu takes at most one button or slider request per frame. Further requests for the same menu run on the following frames in order.
* If the game presents no frames, for example while minimised, a request waits up to 10 seconds and a reload up to 120 seconds, then returns `timeout`. A request that had not started by then never runs. A reload that had started still completes. Its result appears in the log and in `status`.
* While no request is waiting, each frame only reads one flag and compares the published status.

## Diagnostics

From 1.1.0.296, `efmr/1 <id> diagnostics` reads the log settings at the next frame boundary.
Append `hunting` to also reload the capture file and its shortcuts, or `probe` to check the UI marker
and start another series if enabled. A change to the master switch always refreshes both.
The reply is the usual success acknowledgement or an error. No scripts reload and the generation stays the same.

`efmr-diagnostics.ini` beside the runtime contains a single `[diagnostics]` section.
Each of these optional entries accepts `on` (default) or `off`. Startup and F10 also read this file.
Invalid files leave the current choices in effect.

| Entry | Records |
| --- | --- |
| `enabled` | Local log and all captures. Off preserves the files and their settings. Resuming within a session appends to its log. |
| `statistics` | Ten-second frame, script, graphics and memory totals |
| `slow` | Driver timings and slow frame breakdowns |
| `features` | Periodic UID, LOD, camera, squad, upload block and HDR reports |
| `samples` | Automatic draw samples and frame transitions |
| `menu` | Menu shortcut and following frames |
| `controls` | Individual control requests and outcomes |

The master switch also pauses [manual captures](draw-analysis.md) and sampling requested by
`efmr-ui-probe.flag`. It does not change the game's crash upload policy. Turning off Streamline
observation stops its log output. Shared hooks remain installed until the game exits.

## Log lines

Each settled reload, from F10 or the pipe, writes one line.

```
Reload settled request=<ids> ok=1 generation=<n> scripts=<n> nativeEntries=<n> fallbackPacks=<n> shaderConflicts=<n> failures=<n> unprovided=<n> ms=<ms>
Reload settled request=<ids> ok=0 reason=<reason> generation=<n>
```

`<ids>` joins the identifiers of the `reload` requests that this reload answers with commas. It is empty after F10 alone. A tool that only reads `efmr.log` can wait for the line that contains its own identifier.

The log also records `Control reload request=<id>` when a reload request arrives, and `Control <command> request=<id> result=<ok or error>` for `mods`, `key`, `button` and `slider`.

## Menu-only setting

With `menu_only=on` in `efmr-options.ini`, the keys of script `[Key…]` sections no longer respond. See [Native feature settings](visibility.md#native-feature-settings). The pipe can still use those keys.

To silence just one Mod, leave the global switch off, put an empty `efmr-menu-only.txt` in the Mod's folder and press F10. Remove the file and press F10 to restore its bindings. This covers scripts in that folder and its subfolders. Joined parts follow the location of their entry. A shared script outside that tree keeps its keys.

The `keys` and `back` lists for those sections become empty. The runtime releases the shortcuts for other Mods or the camera. A native menu keeps its own shortcuts. A legacy menu implemented with `[Key…]` stops taking input. Control clients can still trigger supported actions by index after reading the new generation.

## Example

The client connects to `\\.\pipe\EFMR.Control.12345` and sends these messages in turn. Each line after `>` is a request and each line after `<` is the reply.

```
> efmr/1 s1 status
< {"protocol":1,"id":"s1","ok":true,"version":"1.1.0.250 1a2b3c4d5e6f","ready":true,"generation":4,"hidden":false,"menuOnly":false,"reloading":false,"scripts":31,"nativeEntries":26,"fallbackPacks":0,"failures":0}
> efmr/1 r1 reload
< {"protocol":1,"id":"r1","ok":true,"generation":5,"scripts":31,"nativeEntries":26,"fallbackPacks":0,"shaderConflicts":0,"failures":0,"unprovided":0,"ms":42.7}
> efmr/1 l1 list
< {"protocol":1,"id":"l1","ok":true,"generation":5,"keys":[],"menus":[{"index":0,"scope":"panel","section":"nativemenuwardrobe","active":true,"open":false,"page":1,"controls":[{"id":1,"kind":"button","page":1,"image":null,"enabled":true,"primary":{"writes":[{"variable":"$\\panel\\outfit","kind":"cycle","operand":3,"value":0}],"page":null,"close":false,"run":false},"secondary":null},{"id":2,"kind":"slider","page":1,"image":null,"enabled":true,"variable":"$\\panel\\tint","value":0.5,"min":0,"max":1}]}]}
> efmr/1 b1 button 5 0 1
< {"protocol":1,"id":"b1","ok":true}
> efmr/1 t1 slider 5 0 2 0.75
< {"protocol":1,"id":"t1","ok":true}
> efmr/1 t2 slider 5 0 2 1.5
< {"protocol":1,"id":"t2","ok":false,"error":"range"}
> efmr/1 b2 button 4 0 1
< {"protocol":1,"id":"b2","ok":false,"error":"stale"}
```

The log of the game then contains these lines among others.

```
Control reload request=r1
Control reload preparing scripts in background
Reload settled request=r1 ok=1 generation=5 scripts=31 nativeEntries=26 fallbackPacks=0 shaderConflicts=0 failures=0 unprovided=0 ms=42.7
Control button request=b1 result=ok
Control slider request=t1 result=ok
Control slider request=t2 result=range
Control button request=b2 result=stale
```
