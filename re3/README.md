# Resident Evil 3 (2020) DLAA and DLSS, DX12 ray tracing and DX11 non-RT

**Pre-release 0.2.2.** Tested in the development build at 2560x1440 with
RenoDX HDR. See [RELEASE_NOTES.md](RELEASE_NOTES.md) for limitations and
[INSTALL.txt](INSTALL.txt) for setup.

Targets, with one add-on file: the current DirectX 12 version with ray tracing, and
the Steam `dx11_non-rt` branch. Both need ReShade (full add-on support). It must
work together with REFramework and RenoDX HDR (`renodx-re7-2r-3r-village` in
DirectX 12, `renodx-re3-nonrt` in DirectX 11).

## Setup and controls

Put `nvngx_dlss.dll` next to `re3.exe`. In the game's graphics options set
Anti-Aliasing to **TAA**. Image Quality 100% gives DLAA; a lower value gives
DLSS Super Resolution to screen size. Keep FidelityFX CAS off when RenoDX is
used. Do not run it together with another DLSS add-on.

In the ReShade overlay: **DLSS** (F8 or F9), **Render scale** (Game setting, DLAA, Quality,
Balanced, Performance, Ultra Performance; needs REFramework and
`reframework\autorun\re3dlaa.lua`), **DLSS model** (default: DLSS's own choice), **Bloom** (on by default, controls both the game's bloom and the narrow glow around reconstructed lights),
**Full-resolution SSAO while upscaling** (on; below 100% Image Quality the game's SSAO runs at the full
render resolution instead of half, so distant ambient occlusion keeps its detail. Performance 50% then
matches 100% and Ultra Performance gets most of the way; it only affects the game's SSAO option, not
HBAO+; needs REFramework; frame-time cost not measured),
**Keep reflections at low render scale** (on; the game skips screen-space reflections when it
renders fewer than 512 lines, so while upscaling Image Quality is raised just enough to keep 512:
Ultra Performance becomes 35.6% at 1440p and 47.4% at 1080p; needs REFramework),
**Native resolution in cutscenes** (on; cutscenes have no TAA pass, so DLSS cannot run there: Image
Quality goes to 100% while one plays and returns to the Render scale afterwards; needs REFramework),
**Highlight limit** (default 1000, the maximum: practically no limit; 0 = off; caps the luminance of the colour DLSS reads (DLAA) or the game's TAA input
(Super Resolution) to reduce flicker from one-pixel glints. Low values can dim lights),
**Sharpness** (0 = off, 1 = strong, default 0; sharpens luminance with limited overshoot and protects HDR lights to preserve their colour and glow), **Apply lens distortion
after DLSS** (on), **Skip game sharpening while upscaling** (on; the game's
sharpen pass, or RenoDX's RCAS in its place, becomes a copy in Super Resolution
only, so its slider does nothing there), **Extra jitter** (off by default, strength
0 to 1), **Texture mip bias** (on; only while upscaling: log2(render / screen)
plus **Extra mip bias**, default -0.5) and
**Enable hotkeys** (F8, F9 and development capture keys).

**Mip bias applies to** defaults to **Selective material textures**. It applies
the bias to a separate alpha-test calculation for recognised opacity maps, so
fine fence openings stay. Recognised material colour and normal maps
(`BaseColorMap`, `AlbedoMap`, `DiffuseMap`) also take the bias, and so do the
normal channels of `NormalRoughnessMap` on walls (a second, biased sample supplies
red and green, blended in by surface orientation: full on vertical surfaces, none
on floors; roughness itself stays native), so brick and similar walls keep their
detail while wet roads and pavements keep their reflections. Wet floors
(shaders with `WetFloor` maps) keep native normals. `BaseMetalMap` stays native:
biasing it took reflections off the truck. Graffiti decals stay soft at low
render scales; no mip bias changes them. Other textures
sharing those samplers (specular, reflection, height and the rest) keep the
game's original sampling, and so do shaders the rewrite cannot handle. The
fence, a brick wall and the truck's reflections were checked in play; the
in-game performance cost of this mode has not been measured since walls were
added. Upgrades keep a saved selection: pick the new
mode in the overlay if you changed the dropdown before. Texture mip bias remains
enabled by default and only affects Super Resolution.

## DirectX 12

The menu and its settings are those of DirectX 11, with these differences:

- **Full-resolution SSAO while upscaling** and **Keep reflections at low render
  scale** act in DirectX 11 only; they were not tested in DirectX 12, where the
  add-on leaves the game's SSAO and SSR as they are.
- **Texture mip bias** is applied when the game creates its samplers, from the saved
  render scale. A new render scale or mip bias reaches textures after a restart.
  There is no "Mip bias applies to" choice: anisotropic and repeating trilinear
  samplers get it.
- **Borderless HDR (experimental)**: the game allows HDR only in exclusive
  fullscreen. With the box ticked, its switch to fullscreen becomes a borderless
  window and the game is told the switch happened (`src/hdr_borderless.h`, two swap
  chain vtable entries, no game code). Order: HDR on in Windows, game in
  borderless, tick the box, HDR on in the game. Off at every start.

Passes are found by shader hash (`src/core_d3d12.h`): TAA `89b84994`, tone mapping
`0936c4dc` (HDR) and `d127432d` (SDR), sharpening `6fbe0dd2`, upscale `e254af62`.
The distortion switch sits in a descriptor table there, so the add-on writes an
unused `LensDistortionParam.distortionType` instead, which makes the draw a plain
copy, and warps DLSS's output.

## How it works (DirectX 11)

The game's TAA draw (pixel shader `ddfad309`) is skipped and DLAA writes into
the same target, so post effects, HUD and RenoDX tone mapping run as before.

| DLSS input | Source |
|---|---|
| Colour | DLAA: TAA slot t2, linear HDR before post. SR: the processed frame at the game's upscale |
| Exposure | DLAA: the game's TAA exposure, automatic fallback if unavailable. SR: fixed 1, because game exposure has already been applied |
| Depth | t1, reversed |
| Motion | t4, previous minus current NDC in G and B; the projection jitter is removed |
| Jitter | `SceneInfo.projElement[0].zw` of the TAA draw; the game uses about +-0.25 px |

Geometry velocity carries the jitter (measured with a near-still camera). Motion
of moving objects has not been checked.

With Lens Distortion on, the game warps the picture during tone mapping, which
would no longer match depth and motion. While upscaling, the add-on clears the
distortion bit of that draw (`CBControl.cPassEnabled`) and applies the same warp
to the DLSS output.

Below 100% the TAA draw passes through individual samples, post effects run at render
size, and DLSS replaces the colour of the game's bilinear upscale (`aff99b25`),
before the HUD. When the game writes depth unconditionally, the add-on writes
the same depth alongside the final colour in one draw. Super Resolution
supplies unit exposure to DLSS, preserving
already-exposed lights instead of estimating exposure again. Known limits: post effects see the aliased jittered picture,
the mip bias reaches only anisotropic
and wrapping trilinear pixel samplers, and the game's jitter is only about +-0.25 px.

**Extra jitter** multiplies the game's offset by 1 + strength (1 gives about
+-0.5 px) inside its camera constants (`SceneInfo`: `viewProjMat`,
`viewProjInvMat`, `projElement`, `projInvElements`), so rendering, velocity and
the jitter given to DLSS stay matched. It applies only while DLSS runs.
Opaque geometry is not visible to ReShade draw events, so a viewport offset
would not work. It reaches the renderer (measured); its visible gain is small.

When the game's exposure is available, both modes soften extreme HDR peaks
before bloom. Nearby pixels of a similar colour let bright signs and lit
surfaces stay brighter than isolated glints. DLAA does this after reconstruction
and sharpening. SR does it on the original samples before post effects.
The **Highlight limit** slider adds a separate manual ceiling. Setting it to 0
disables the manual ceiling only.

With **Bloom** enabled, the add-on also restores a narrow halo around bright
lights after reconstruction, even at Sharpness 0. This runs before the HUD
in DLAA and on the usual SR path. It skips the alternate upscale pass that
already includes the HUD.

## Optional: DLSS 5 Neural Rendering

RE3 never calls DLSS itself, but this add-on does, so a DLSS NR build of
OptiScaler can add NVIDIA's neural rendering pass on top of DLAA or Super
Resolution without changes to the add-on. Tried in DirectX 11 only.

1. Install and test this add-on first (TAA selected in game).
2. Set the game's resolution to your screen resolution. With a lower game
   resolution in a larger window, DLSS runs on the finished picture, menus
   included, and NR adds colour fringes.
3. Download [OptiScaler F5 DLSS-NR Multipass](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/releases)
   (tested: v0.1.42) and extract it beside `re3.exe`.
4. Rename `OptiScaler.dll` to `winmm.dll`. Do not run its `setup_windows.bat`: it
   takes `dxgi.dll`, which ReShade uses (REFramework keeps `dinput8.dll`).
5. Put the NVIDIA NR runtime `nvngx_dlssnr.dll` in the same folder. It is in
   neither download; that project's `INSTALL-DLSSNR.md` says which version your
   GPU needs.
6. In `OptiScaler.ini` set `Dx11Upscaler = dlss_12` (its DirectX 11 path that can
   run NR), `OverlayMenu = true` (otherwise its menu does not appear in this game)
   and `ShortcutKey = 0x22` (Page Down; REFramework uses Insert).
7. In game, open OptiScaler's menu with Page Down and turn Neural Rendering on.
   Keep "Generate before SR, apply after SR (DLSS)" off: at Performance and Ultra
   Performance it makes the picture blurry and pixelated. Save Settings, then
   check that `OverlayMenu` is still `true` in the ini.

Tested on an RTX 5060 Laptop GPU (driver 621.47), DirectX 11, 2560x1440, DLAA and
Super Resolution. Not tested: DirectX 12, other GPUs, frame-time cost. With
OptiScaler installed, REFramework's own menu (Insert) may not open; the render
scale script still works.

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

The loader uses host API version 4. Coming from a version 3 development loader,
install both files with the game closed.

`tools\test_mip_bias.bat` builds and runs offline D3D11 WARP tests using generated
shaders and textures. These check selection, binding order, mode changes, reset,
unload and reference ownership. A rendered pixel checks that finer alpha sampling
changes the discard decision while other outputs retain the game's original mip
values; an opaque material checks that colour maps and the normal channels of
`NormalRoughnessMap` take the biased sampler while `BaseMetalMap` does not, and a
wall material that the normal is blended in by orientation. Passing a local shader directory also checks DXBC checksums
and creates rewritten shaders on WARP for driver validation, without writing game
bytecode or disassembly into the repository. These checks do not replace testing
fences and reflections in RE3.

## Capture

F11 records the rendering metadata of three frames into `re3dlaa_capture\` next
to `re3.exe`. It also saves the raw colour, packed DLSS inputs and native exposure
buffer; with DLAA off it saves the game's TAA input and output for a settled
baseline. Readbacks briefly stall rendering and the files can be large.
The folder holds game shader bytecode: keep it out of git.
**Enable hotkeys** in the ReShade overlay turns F11 off.
