# Installation and loader

EFMR runs from its own folder. QAQR starts the game through `EFMRLoader.exe`, which loads `efmr.dll` into `Endfield.exe`. XXMI is not involved.

## Folder layout

| Path | Purpose |
|---|---|
| `efmr.dll` | The runtime. It starts only inside `Endfield.exe`. |
| `EFMRLoader.exe` | Starts the game and loads the runtime. |
| `d3dx.ini` | Lists what to load. Only `include`, `include_recursive` and `exclude_recursive` under `[Include]` are read. |
| `Core\EFMI` | The EFMI script library (API, merged skeleton, shape keys, text) that Mods call. Always loaded. It comes from [EFMI-Package](https://github.com/QAQ-Revival/EFMI-Package) under GPL-3.0. |
| `Mods` | Mods, including native packs with `ef-vulkan.mod`. |
| `efmr-*.ini` | Optional settings: `camera`, `hdr`, `hunting`, `names`, `options`, `uid`. See the other documents. |
| `efmr-user.ini` | Values saved by native menus. Written to `efmr-user.ini.tmp`, flushed to disk, then swapped in, so a crash never leaves a partial file. |
| `efmr.log` | Rewritten at every launch. Captures are kept as `efmr-capture-N.log`. |
| `efmr.previous.log` | The log of the previous launch, replaced at every launch. A log kept as a capture does not become this file. |
| `ShaderCache\EFMR` | Pipeline cache and captured programs. |

The default `d3dx.ini` includes `Core\EFMI\main.ini`, scans `Mods` and skips `DISABLED*` and `desktop.ini`.

While the game runs, QAQR can reload, hide and operate the mods through a named pipe. See [Manager control pipe](control.md).

## Loader

```
EFMRLoader.exe --game <Endfield.exe> --dll <efmr.dll> --request <token> [--launch <Games.exe>] [--with <other.dll>]...
               [--process <name.exe>] [--method hook] [--start shell|manual] [--folder <folder>]
               [--before <other.dll>]... [--arg <text>]...
```

All paths are absolute. The token has 1 to 64 characters from `0-9a-f-`. Each `--arg` is appended to the game's command line in order. Each `--with` names a DLL to load after the runtime, in order; QAQR uses it for OptiScaler. Invalid arguments return `ERROR_INVALID_PARAMETER` (87) without writing a status file.

The loader starts the game in its own folder. As soon as `kernel32.dll` is mapped in the new process, a remote thread calls `LoadLibraryW` on the DLL. A game installed by the official launcher starts only with that launcher's `Games.exe` as parent. It looks the parent up about a second after its window appears, some 20 seconds into the start. With `--launch`, the loader first ends a running `Games.exe` with that path. It then starts a suspended, hidden one and creates the game as its child. That `Games.exe` is created through `KernelBase.dll` rather than `kernel32.dll`, so that when the manager runs under Steam, Steam's overlay skips it and follows only the game. It ends that `Games.exe` 30 seconds after the game shows a window, or when the game exits, and stays running until then.

QAQR also starts the 3DMigoto importers of other games with it. These options are for them:

- `--process` names the program that gets the DLLs when the one started only opens it, as `Wuthering Waves.exe` opens `Client-Win64-Shipping.exe`. The loader waits up to 60 seconds for a new process of that name.
- `--method hook` loads the DLL through a desktop-wide CBT hook, 3DMigoto's own way in, instead of a remote thread. The DLL has to export `CBTProc`, and `d3dx.ini` has to name `EFMRLoader.exe` under `[Loader] loader`. The loader reports `loaded` once the DLL is in the game and keeps the hook until the game shows a window, at most another 60 seconds; without the DLL it gives up after 90. Only one 3DMigoto loader can run at a time; with another one the loader reports error 183. `--with` DLLs still come in through a remote thread.
- `--start shell` starts the game through the shell. `--start manual` starts nothing: the loader reports `waiting` and has ten minutes for the game to be started by hand. Neither can be combined with `--launch`.
- `--before` loads a DLL ahead of the runtime, as RenoDX needs it. `--with` loads after it.
- `--folder` is the working folder, in place of the game's own.

Progress is written to `loader-status.json` beside the DLL. Each write replaces the file.

```json
{"request":"<token>","state":"loaded","pid":1234,"error":0}
```

`state` is `starting`, then `loaded` with the game's pid, or `error` with a Win32 error code. With `loaded`, `error` is 0 unless a `--with` DLL did not load; it is then the first such error, and the game runs without that DLL. The exit code is 0 after `loaded` and 1 after `error`. The game requires administrator rights. Started without them, the loader reports error 740.
