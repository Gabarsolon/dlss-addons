# Resident Evil 3 (2020) DLAA, DX11 non-RT

**Pre-release 0.1.2.** DLAA and Super Resolution at Performance have been played
briefly on one PC. See [RELEASE_NOTES.md](RELEASE_NOTES.md) for what is not
confirmed, and [INSTALL.txt](INSTALL.txt) to install.

Target: the Steam `dx11_non-rt` branch, with ReShade (full add-on support). It
must work together with REFramework and RenoDX HDR (`renodx-re3-nonrt`).

## Setup and controls

Put `nvngx_dlss.dll` next to `re3.exe`. In the game's graphics options set
Anti-Aliasing to **TAA**. Image Quality 100% gives DLAA; a lower value gives
DLSS Super Resolution to screen size. Keep FidelityFX CAS off when RenoDX is
used. Do not run it together with another DLSS add-on.

In the ReShade overlay: **DLSS** (F9), **Render scale** (Game setting, DLAA, Quality,
Balanced, Performance, Ultra Performance; needs REFramework and
`reframework\autorun\re3dlaa.lua`), **DLSS model** (default: DLSS's own choice), **Bloom** (on; off leaves out the game's final bloom add),
**Native resolution in cutscenes** (on; cutscenes have no TAA pass, so DLSS cannot run there: Image
Quality goes to 100% while one plays and returns to the Render scale afterwards; needs REFramework),
**Highlight limit** (default 1000, the maximum: practically no limit; 0 = off; Super Resolution only: caps the luminance of the game's TAA input so
one-pixel glints do not make the game's bloom flicker; try 20 to 60),
**Sharpness** (0 to 1, default 0), **Apply lens distortion
after DLSS** (on), **Skip game sharpening while upscaling** (on; the game's
sharpen pass, or RenoDX's RCAS in its place, becomes a copy in Super Resolution
only, so its slider does nothing there), **Extra jitter** (off by default, strength
0 to 1), **Texture mip bias** (on; only while upscaling: log2(render / screen)
plus **Extra mip bias**, default -0.5) and
**Enable hotkeys** (F9 and F11).

## How it works

The game's TAA draw (pixel shader `ddfad309`) is skipped and DLAA writes into
the same target, so post effects, HUD and RenoDX tone mapping run as before.

| DLSS input | Source |
|---|---|
| Colour | TAA slot t2, linear HDR, before post; auto exposure |
| Depth | t1, reversed |
| Motion | t4, previous minus current NDC in G and B; the projection jitter is removed |
| Jitter | `SceneInfo.projElement[0].zw` of the TAA draw; the game uses about +-0.25 px |

Geometry velocity carries the jitter (measured with a near-still camera). Motion
of moving objects has not been checked.

With Lens Distortion on, the game warps the picture during tone mapping, which
would no longer match depth and motion. While upscaling, the add-on clears the
distortion bit of that draw (`CBControl.cPassEnabled`) and applies the same warp
to the DLSS output.

Below 100% the TAA draw copies its input unfiltered, post effects run at render
size, and DLSS replaces the colour of the game's bilinear upscale (`aff99b25`),
before the HUD. Known limits: post effects see the aliased jittered picture,
the mip bias reaches only anisotropic
and wrapping trilinear pixel samplers, and the game's jitter is only about +-0.25 px.

**Extra jitter** multiplies the game's offset by 1 + strength (1 gives about
+-0.5 px) inside its camera constants (`SceneInfo`: `viewProjMat`,
`viewProjInvMat`, `projElement`, `projInvElements`), so rendering, velocity and
the jitter given to DLSS stay matched. It applies only while DLSS runs.
Opaque geometry is not visible to ReShade draw events, so a viewport offset
would not work. It reaches the renderer (measured); its visible gain is small.

## Known game limitation

At a lower render resolution the game itself draws some things less (parts of
fire and smoke, distant figures, small contact shadows), also with the add-on
off and at a native 1280x720 output. DLAA is not affected; Quality and Balanced
keep more than Performance. The investigation is in [docs/re3.md](../docs/re3.md).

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

`re3dlaa.addon64` is the loader and stays loaded. It reloads
`re3dlaa_core.dll` within 30 frames of the file changing. Changes to
`src/loader.cpp` or `src/host.h` need a game restart.

## Capture

F11 records the rendering metadata of three frames into `re3dlaa_capture\` next
to `re3.exe`. The folder holds game shader bytecode: keep it out of git.
**Enable hotkeys** in the ReShade overlay turns F11 off.
