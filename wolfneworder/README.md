# Wolfenstein: The New Order (2014) DLAA and Super Resolution

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/wolfneworder-v0.1.2) · [Nexus Mods](https://www.nexusmods.com/wolfensteintheneworder/mods/30)

**Pre-release 0.1.2.** DLAA and DLSS Super Resolution for the OpenGL game, as one
ReShade add-on. Played at 2560x1440 on an NVIDIA RTX card; the last build played differs
from this file only in the sharpening default. See [INSTALL.txt](INSTALL.txt) and
[RELEASE_NOTES.md](RELEASE_NOTES.md) for setup and tested limits.

## Install

Requires the Windows x64 Steam version of **Wolfenstein: The New Order**, an
NVIDIA RTX GPU, [ReShade with full add-on support](https://reshade.me) installed
for **OpenGL**, the x64 Microsoft Visual C++ Redistributable, and `nvngx_dlss.dll`
from [NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel).
ReShade, the DLSS runtime and SDK files are not included.

With the game closed, extract the release ZIP next to `WolfNewOrder_x64.exe` and
place `nvngx_dlss.dll` there too. Keep **Screen Space Reflections** on in the
game's Advanced video options: the camera is read from that pass. Open ReShade
with Home, then **Wolfenstein TNO DLSS**. F8 toggles the add-on. Settings save to
`wnodlaa.ini`.

## How it works

The game draws with OpenGL; NGX needs Direct3D. The add-on runs DLSS on a private
D3D11 device and shares textures with the game's GL context through
`WGL_NV_DX_interop2`.

| DLSS input | Source |
|---|---|
| Colour | Scene colour before the colour grade (8-bit) |
| Depth | Scene depth (forward z, near plane 6) |
| Motion | Camera reprojection from depth, with the SSR pass's world-to-clip matrix inverted in double precision; moved meshes are drawn over it with the game's vertex shaders on this frame's and last frame's constants and bones |
| Jitter | Fractional viewport offset on every camera-transformed scene draw (Halton 2,3) |

Super Resolution uses the engine's own resolution scale (`rs_*`). DLSS runs on the
render area, and the add-on draws the grade and haze flare again at full size.
While scaled, it corrects the virtual-texture LOD, the skin scattering step and
the character shadow resolution caps and lixel scales.

## Controls

| Control | Meaning |
|---|---|
| DLAA (F8) | Add-on on/off |
| Mode | DLAA (100%), Quality (67%), Balanced (58%), Performance (50%), Ultra performance (33%) |
| DLSS model | Default (DLSS decides), or a fixed model |
| Sharpening | 0 to 1, default 0.50 |
| Disable depth of field | `r_postProcessDofMode -1` while ticked |
| Jitter strength | 1.0 is what DLSS expects |
| Object motion vectors | Real motion for characters, hands, weapon, doors and vehicles (on by default) |
| OptiScaler menu window | Only with OptiScaler installed: a window for its menu, minimized once DLSS runs |
| Enable hotkeys | Turns off every add-on shortcut |

## Known limits

- Smoke, fire, glass and other draws that do not write depth use camera motion only and
  can leave slight trails.
- Needs Screen Space Reflections on. MSAA is turned off while DLSS is on.
- OptiScaler with FSR ran on an NVIDIA card only; AMD and Intel cards are untested.
- The game's 60 fps cap is untouched.
- Video cutscenes are not processed. Untested: long sessions, other resolutions,
  HDR.

## Build

`build_release.bat` builds the single `build\release\wnodlss.addon64`;
`tools\package_release.py` checks it and makes the ZIP. `build_dev.bat` builds the
development loader and the hot-swappable core (see [AGENTS.md](AGENTS.md)).
`SDK` must point at the ReShade, ImGui and NGX files.

Play offline. Not affiliated with MachineGames, Bethesda or NVIDIA.
