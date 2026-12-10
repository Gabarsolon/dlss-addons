# Resident Evil 2 (2019) DLAA and DLSS Super Resolution, DX11 non-RT

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/re2-v1.0.1) · [Nexus Mods](https://www.nexusmods.com/residentevil22019/mods/3307)

**Release 1.0.1.** Ported from the Resident Evil 3 add-on (the two games share the
renderer). See [RELEASE_NOTES.md](RELEASE_NOTES.md) for what has and has not been
played, and [INSTALL.txt](INSTALL.txt) to install.

Target: the Steam `dx11_non-rt` branch, with ReShade (full add-on support). It
works together with REFramework and RenoDX HDR (`renodx-re2r-nonrt`).

## Setup and controls

Put `nvngx_dlss.dll` next to `re2.exe`. In the game's graphics options set
Anti-Aliasing to **TAA**. Image Quality 100% gives DLAA; a lower value gives
DLSS Super Resolution to screen size. Keep FidelityFX CAS off when RenoDX is
used. Do not run it together with another DLSS add-on or REFramework DLSS plugin.

In the ReShade overlay: **DLSS** (F9), **Render scale** (Game setting, DLAA, Quality,
Balanced, Performance, Ultra Performance; needs REFramework and
`reframework\autorun\re2dlaa.lua`), **DLSS model** (default: DLSS's own choice),
**Sharpness** (0 to 1, default 0), **Apply lens distortion after DLSS** (on),
**Skip game sharpening while upscaling** (on), **Extra jitter** (off by default,
strength 0 to 1), **Texture mip bias** (on; only while upscaling: log2(render /
screen) plus **Extra mip bias**, default -0.5), **Bloom** (on), **Highlight limit** (default 1000, practically no limit; 0 = off; caps the luminance of the colour DLSS reads so one-pixel glints do not flicker or drive the game's bloom; try 20 to 60), **Native resolution in cutscenes** (on; Image Quality goes to 100% while no TAA draw appears; needs REFramework) and
**Enable hotkeys** (F9).

## How it works

The game's TAA draw (pixel shader `ddfad309`, the same hash as in RE3) is skipped
and DLAA writes into the same target, so post effects, HUD and RenoDX tone mapping
run as before.

| DLSS input | Source |
|---|---|
| Colour | TAA slot t2, linear HDR, before post; auto exposure |
| Depth | t1, reversed |
| Motion | t4, previous minus current NDC in G and B; the projection jitter is removed |
| Jitter | `SceneInfo.projElement[0].zw` of the TAA draw |

Below 100% the TAA draw copies its input unfiltered, post effects run at render
size, and DLSS replaces the colour of the game's bilinear upscale, before the HUD.
Known limit: post effects see the aliased jittered picture.

With Lens Distortion on, the add-on clears the distortion bit of the tone mapping
draw while upscaling and applies the same warp to the DLSS output.

**Extra jitter** multiplies the game's offset by 1 + strength inside its camera
constants, so rendering, velocity and the jitter given to DLSS stay matched. It
applies only while DLSS runs.

## Display mode with RenoDX HDR

Use **Borderless** at your desktop resolution (`PCWindowMode=2`, `PCResolution`
set to the desktop size in `re2_config.ini`). With a lower resolution the game
enters exclusive fullscreen, and RenoDX's flip-model swap chain then refuses
`Present` (gray screen, then `DXGI_ERROR_INVALID_CALL`). This is between the game
and RenoDX; the add-on does not touch the swap chain.

## Development build

The release is one file: `build_release.bat`, then `python tools\package_release.py`.
It leaves out the capture and development checks below.

Set `SDK` (ReShade, ImGui 1.92.5, NGX), then:

```powershell
.\build_dev.bat              # loader and core
.\tools\install_dev.ps1      # game closed

.\build_dev.bat core         # later, game may be running
.\tools\install_dev.ps1 -CoreOnly
```

`re2dlaa.addon64` is the loader and stays loaded. It reloads `re2dlaa_core.dll`
within 30 frames of the file changing. Changes to `src/loader.cpp` or `src/host.h`
need a game restart.

## Capture

F11 records the rendering metadata of three frames into `re2dlaa_capture\` next
to `re2.exe`. The folder holds game shader bytecode: keep it out of git.
**Enable hotkeys** in the ReShade overlay turns F11 off.
