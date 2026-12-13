# The Evil Within 2 (2017) - DLAA and DLSS Super Resolution

A ReShade add-on that replaces the game's TAA with NVIDIA DLAA at native
resolution, or DLSS Super Resolution from a lower render resolution. Windows x64,
Direct3D 11, `TEW2.exe` (tested on the Steam version). Not for the first game.

Version 0.1.0 is a test version (pre-release).

## Requirements

- NVIDIA RTX graphics card and a current driver.
- [ReShade](https://reshade.me) **with full add-on support** (tested with 6.8.0).
- `nvngx_dlss.dll` from
  [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel),
  not included.
- [Microsoft Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe).

## Install

1. Close the game.
2. Install ReShade with full add-on support for `TEW2.exe` (Direct3D 10/11/12).
3. Put `tew2dlss.addon64` and `nvngx_dlss.dll` next to `TEW2.exe`.
4. In the game's graphics options set anti-aliasing to **TAA**.
5. Press Home, open **The Evil Within 2 DLSS** and choose a mode.

## Settings

| Setting | Default | What it does |
|---|---|---|
| DLSS / DLAA (F8) | on | Off shows the game's TAA at the same render resolution. |
| Mode | DLAA | DLAA, Quality, Balanced, Performance or Ultra Performance. Changes the game's render resolution; leave the display resolution at your output size. |
| DLSS model | Default | Default leaves the choice to DLSS. |
| Sharpening | 0% | Sharpens the DLSS output; the HUD is not affected. |
| Keep sparks bright | on | Gives back small bright particles that DLSS dims. |
| Extra jitter / strength | on, 100% | Extra sampling for finer detail. |
| Enable hotkeys | on | Off disables F8; the overlay keeps working. |

Settings are saved in `tew2dlss.ini`; the log is `tew2dlss.log`.

## Known limits

- **Speed:** at high frame rates the cost is large. On an RTX 5060 Laptop at
  1440p, Performance mode, one scene ran at 200 FPS with TAA and 108 FPS with
  DLSS from the same render resolution. DLSS itself took 2.2 ms of that.
- **Brighter shading with Extra jitter:** with the game's SSAO on, some objects
  near the screen edges look a little brighter than with TAA. Turning off SSAO or
  Extra jitter avoids it.
- Tested on one PC at 1440p. Balanced and Ultra Performance, and flames and smoke,
  have not been rechecked since the last changes.
- Render scaling works only on a game version the add-on recognises; on another
  one it says scaling is unavailable.

## Uninstall

Close the game and delete `tew2dlss.addon64` (optionally `tew2dlss.ini` and
`tew2dlss*.log`). ReShade is separate.

## Building

`SDK` points to a folder with `reshade/include`, `imgui` (1.92.5) and `ngx`.

```powershell
.\build_release.bat                 # build\release\tew2dlss.addon64
python tools\check_shaders.py
python tools\package_release.py
```

Development uses a loader that reloads the core while the game runs:

```powershell
.\build.bat
.\tools\install_dev.ps1 -Game '<game folder>'
.\build.bat core
.\tools\install_dev.ps1 -CoreOnly -Game '<game folder>'
```

The development build adds F11 captures (`tew2capture/`, never commit them) and
F10, a flicker and ambient occlusion comparison read by `tools/flicker.py`.
How the game renders and what was tried is in
[docs/evilwithin2.md](../docs/evilwithin2.md).

Play offline. Not affiliated with Tango Gameworks, Bethesda or NVIDIA.
