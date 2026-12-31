# Wolfenstein: The Old Blood (2015) DLAA and Super Resolution

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/wolfoldblood-v0.1.0)

**Pre-release 0.1.0.** DLAA and DLSS Super Resolution for the OpenGL game, as one
ReShade add-on. Development builds were played at 2560x1440 on an NVIDIA RTX card; the
exact release file has not been played. See [INSTALL.txt](INSTALL.txt) and
[RELEASE_NOTES.md](RELEASE_NOTES.md) for setup and tested limits.

## Install

Requires the Windows x64 Steam version of **Wolfenstein: The Old Blood**, an NVIDIA RTX
GPU, [ReShade with full add-on support](https://reshade.me) installed for **OpenGL**,
the x64 Microsoft Visual C++ Redistributable, and `nvngx_dlss.dll` from
[NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel). ReShade and
the DLSS runtime are not included.

With the game closed, remove any other DLSS add-on for this game, extract the release
ZIP next to `WolfOldBlood_x64.exe` and place `nvngx_dlss.dll` there too. Open ReShade
with Home, then **Wolfenstein TOB DLSS**. F8 toggles the add-on. Settings save to
`wobdlaa.ini`.

## How it works

A port of [the New Order add-on](../wolfneworder): the game draws with OpenGL, and DLSS
runs on a private D3D11 device that shares textures with the game through
`WGL_NV_DX_interop2`.

| DLSS input | Source |
|---|---|
| Colour | Scene colour before the colour grade (8-bit) |
| Depth | Scene depth (forward z) |
| Motion | Camera reprojection from depth, with the matrix of the first world draw (the reflections pass is only the fallback); moved meshes are drawn over it with the game's vertex shaders on this frame's and last frame's constants and bones |
| Jitter | Fractional viewport offset on every camera-transformed scene draw (Halton 2,3) |

Super Resolution uses the engine's own resolution scale (`rs_*`). DLSS runs on the
render area, and the add-on draws the grade and haze flare again at full size. The
character shadow pass is corrected for the jitter, and lens flares get the average of
their last 9 visibility counts.

The video cutscenes (1920x1080) go through NVIDIA RTX Video Super Resolution.
Findings: [docs/wolfenstein-tob.md](../docs/wolfenstein-tob.md).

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
| OptiScaler menu window | Only with OptiScaler installed; untested in this game |
| RTX Video Super Resolution for videos | Upscales the video cutscenes, also with DLAA off (on by default) |
| VSR quality | Low, Medium (default), High, Ultra |
| Enable hotkeys | Turns off every add-on shortcut |

## Known limits

- Frame rate cost is not measured.
- Super Resolution has met one of the three versions of the grade pass (`cf541362`). The
  others may keep their constants in different places, which would show as wrong
  brightness or blur.
- Smoke, fire, glass and other draws that do not write depth use camera motion only and
  can leave slight trails.
- MSAA is turned off while DLSS is on. The game's 60 fps cap is untouched.
- Untested: long sessions, other resolutions, HDR, OptiScaler, AMD and Intel cards.

## Build

`build_release.bat` builds the single `build\release\wobdlss.addon64`;
`tools\package_release.py` checks it and makes the ZIP. `build_dev.bat` builds the
development loader and the hot-swappable core (see [AGENTS.md](AGENTS.md)). `SDK` must
point at the ReShade, ImGui and NGX files. `RTX_VIDEO_SDK` must point at the `sdk`
folder of the RTX Video SDK 1.1; without it the add-on builds without the video
upscaling, and the package script stops.

`nvngx_vsr.dll` in the release ZIP is NVIDIA's, under the licence next to it. This
software contains source code provided by NVIDIA Corporation.

Play offline. Not affiliated with MachineGames, Bethesda or NVIDIA.
