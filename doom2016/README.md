# DOOM (2016) DLAA and Super Resolution

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/doom2016-v0.1.0)

**Pre-release 0.1.0.** DLAA and DLSS Super Resolution as one ReShade add-on for both
renderers, OpenGL and Vulkan. The add-on finds out by itself which one the game runs.
Development builds were played at 2560x1440 on one PC (RTX 5060 Laptop); the exact
release file has not been played. See [INSTALL.txt](INSTALL.txt) and
[RELEASE_NOTES.md](RELEASE_NOTES.md) for setup and tested limits.

This is an image quality mod. On the test PC the frame rate was lower with DLSS on in
every mode, Super Resolution included.

## Install

Requires the Windows x64 Steam version of **DOOM (2016)**, an NVIDIA RTX GPU,
[ReShade with full add-on support](https://reshade.me) installed for the renderer you
play with, the x64 Microsoft Visual C++ Redistributable, and `nvngx_dlss.dll` from
[NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel). ReShade and
the DLSS runtime are not included.

With the game closed, extract the release ZIP next to `DOOMx64.exe` and
`DOOMx64vk.exe` and place `nvngx_dlss.dll` there too. In the game set Anti-Aliasing to
**TAA (1TX)** or **TSSAA (8TX)**. Open ReShade with Home, then **DOOM 2016 DLSS**. F8
toggles the add-on. Settings save to `doomdlss.ini`.

## How it works

DLSS takes the place of the game's temporal anti-aliasing pass.

| DLSS input | Source |
|---|---|
| Colour | Scene colour before the resolve (HDR) |
| Depth | Scene depth |
| Motion | The game's object motion where it wrote any, camera reprojection from depth elsewhere |
| Jitter | The game's own 8 positions with TSSAA; with TAA, which has none, the add-on moves the scene's viewport by the same 8 |

- **OpenGL** (`DOOMx64.exe`): DLSS runs on a private D3D11 device that shares textures
  with the game through `WGL_NV_DX_interop2`.
- **Vulkan** (`DOOMx64vk.exe`): DLSS runs in the game's own command buffer. It needs
  device extensions the game does not ask for, so the add-on adds them when the game
  creates its device. For that it redirects ReShade's `vkCreateDevice`; game code is
  not changed.

Super Resolution uses the engine's own resolution scale (`rs_*`). The passes after the
resolve are given the full-size picture. Findings:
[docs/doom-2016.md](../docs/doom-2016.md).

## Controls

| Control | Meaning |
|---|---|
| DLSS / DLAA (F8) | Add-on on/off |
| Mode | DLAA (100%), Quality (67%), Balanced (58%), Performance (50%), Ultra performance (33%) |
| Sharp textures in Super Resolution | Texture detail for the screen's size instead of the render size (on by default) |
| Finer ambient occlusion in Super Resolution | Keeps small contact shading at low scales (on by default) |
| DLSS model | Default (DLSS decides), or J, K, L, M |
| Supersampled edges | DLSS writes a picture 1.25 or 1.5 times the screen's size, scaled down afterwards. Smoother thin edges, large FPS cost (off by default) |
| More jitter positions | A small extra step after each round of 8 (off by default) |
| Sharpness | 0 to 1, default 0 |
| Keep the game's own sharpening | Off by default: it brings back the steps DLSS removes |
| Enable hotkeys | Turns off every add-on shortcut |

## Known limits

- Frame rate, Vulkan, 2560x1440, RTX 5060 Laptop: about 180 FPS with the add-on off,
  107 to 143 in DLAA, 140 to 146 in Ultra performance. The scenes differed, so these
  are rough. DLSS's own cost depends on the output size, and DOOM is light enough that
  rendering fewer pixels does not earn it back there. Other cards are not measured.
- Thin wires and fences can still show steps.
- With TAA (1TX) the add-on ran in the game, but the picture has not been judged.
- Do not use tools that force a borderless window: the 3D picture went black with one.
  Use the game's own display modes.
- Untested: long sessions, other resolutions, HDR, OptiScaler, SnapMap, AMD and Intel
  cards.

## Build

`build_release.bat` builds the single `build\release\doomdlss.addon64`;
`tools\package_release.py` checks it and makes the ZIP. `build_dev.bat` builds the
development loader and the hot-swappable core (see [AGENTS.md](AGENTS.md)). `SDK` must
point at a folder with the ReShade, ImGui 1.92.5, NGX and Vulkan headers (`reshade`,
`imgui`, `ngx`, `vulkan`).

Single-player only, play offline. Not affiliated with id Software, Bethesda or NVIDIA.
