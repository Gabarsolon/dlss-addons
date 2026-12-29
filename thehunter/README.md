# theHunter: Call of the Wild — DLAA / DLSS

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/thehunter-v1.0.1) · [Nexus Mods](https://www.nexusmods.com/thehuntercallofthewild/mods/1253)

DLAA and DLSS Super Resolution for the D3D11 renderer. The v1.0.1 release is a
single `hunterdlss.addon64`; development builds additionally support hot swapping.

Requires an NVIDIA RTX GPU, x64 ReShade with full add-on support, and a compatible
`nvngx_dlss.dll` beside the game executable. Play offline. Vendor DLLs and SDKs
are not included in this repository.

## Install

1. Close the game and install ReShade with full add-on support for
   `theHunterCotW_F.exe`, using its Direct3D 10/11/12 option. ReShade 6.8.0 was
   used for local testing.
2. Extract `theHunterDLSS-1.0.1.zip` beside that executable. Obtain
   `nvngx_dlss.dll` separately from [NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel)
   and put it in the same folder. Install the Microsoft Visual C++ x64 runtime
   if it is missing.
3. Keep only one copy of this add-on. Remove an old development loader/core
   before switching to the single-file release.
4. Start the game, select FXAA+TAA, and open ReShade → Add-ons → theHunter DLSS.
   Start with Engine default and FSR Off for native DLAA.

To uninstall, close the game and remove `hunterdlss.addon64`. No archive or save
files need restoring. ReShade and the separately obtained DLSS runtime may be
shared with other add-ons.

## Use

Keep the game's AA on **FXAA+TAA**, then open ReShade's **theHunter DLSS** panel.

- **Enable DLSS** toggles the integration. F8 does the same when hotkeys are on.
- **Render scale override** offers Engine default, DLAA 100%, Quality 66.7%,
  Balanced 58%, Performance 50%, and Ultra Performance 33.3%. Engine default
  follows the game's FSR setting; the overrides change its renderer settings
  directly. The panel displays the actual render and output dimensions.
- **Sharpening** is a 0–100 slider. It initially follows the game's current
  sharpening amount unless an add-on value was saved already. With DLSS enabled
  it sharpens reconstructed output, supports the HDR scene used by native DLAA,
  and leaves DLSS history unchanged. With DLSS disabled it controls the game's
  effective TAA/FSR sharpening instead. Zero disables sharpening. Version 1.0.1 doubles the filter gain and allows
  bounded edge overshoot, giving the upper slider range a stronger effect while
  retaining HDR values. High settings can emphasize noise or edge halos.
- **DLSS model** offers Default, J, K, L, M, and legacy E/F hints. Default leaves
  selection to NVIDIA. Support for explicit hints depends on the DLSS runtime.
- **Enable hotkeys**, at the bottom, disables F8 and F11. The overlay controls
  remain usable. All choices persist in `hunterdlss.ini`.

Sharpening changes are saved by this add-on. The original game menu can still
display its last saved value; the ReShade slider controls the effective renderer
values on the recognized build. On unknown builds only DLSS output sharpening
remains available. Game archives and save files are not edited.

Without a scale override, set FSR Off for native DLAA or choose an FSR quality
mode for DLSS SR. The add-on replaces the relevant temporal/upscale operations;
its use of the engine's FSR scaling does not mean FSR performs the reconstruction.

The scale override is checked against the supported Epic executable version.
An unknown version leaves the game's settings untouched and reports the
override unavailable. Disabling the add-on or choosing Engine default restores
the previous engine scale if the add-on still owns the overridden value.

## Build and install for development

Set `SDK` to an external directory containing `reshade/include`, `imgui`, and
`ngx` (including `ngx/libs/nvsdk_ngx_d.lib`). Run `build_dev.bat`.
The loader uses the static release CRT; the NGX-linked core uses the release
dynamic CRT required by that SDK library.

With the game closed, use `tools/install_dev.ps1 -GameDir <game folder>`.
Optional `-ReShadeSetup <full-add-on installer>` extracts its x64 ReShade runtime;
`-DlssDll <runtime DLL>` installs the supplied DLSS runtime. Existing replaced
files are backed up under the ignored build directory. Game saves and graphics
preferences are not edited by installation.

For subsequent rendering changes, run `build_dev.bat core`, then install with
`-CoreOnly`. The loader picks up the new core within 30 presents. Loader/header
changes need the user to exit the game first. Never close their active game.

Run `python tools/check_shaders.py` after shader changes; a C++ build alone does
not compile the embedded HLSL. No automated test establishes in-game quality.

## Manual diagnostics

F11, or the overlay's capture button, records three frames. The first frame also
includes the composed screen. Readbacks are collected without waiting for the
GPU; texture copies are bounded to 384 MiB. Captures contain raw game data and
shader bytecode and must remain private and outside git. No capture is armed
automatically. `hunterdlss.log` records pass detection, NGX availability, feature
creation dimensions, model hints, errors, and scale changes.

## Verified and remaining work

Version 1.0.1 integrates with the separate RenoDX theHunter HDR profile through
a versioned interface. In SR it decodes extended-sRGB float
post color, uses HDR NGX evaluation, then encodes into a float composition target.
This update includes that HDR SR path. HDR feature creation and
evaluation succeeded locally. Manual captures traced bright road polygons and
lighting flicker to HDR clones remaining active when pooled textures were
reused as G-buffers. The RenoDX core now resets those clones between frames;
the user confirmed both artifacts disappeared. Broader HDR testing remains open.

Verified locally on the Epic build identified as `3366163`, at 2560×1440:

- The user confirmed normal images for native DLAA and Performance SR. Their
  manual captures contain finite, nonblack outputs and the expected dimensions.
- NGX feature creation succeeded for native, the game's intermediate FSR sizes,
  Performance, and the custom 853×480 Ultra Performance input.
- The user confirmed the Ultra Performance resolution and exercised sharpening.
- The single-file release was played. The user confirmed model K/default
  switching, disabled hotkeys, and sharpening with DLSS enabled and disabled.
- Rendering cores were swapped during gameplay without restarting the game.
- The initial 1.0.1 standalone build and RenoDX HDR release were installed without
  development cores/DevKit. The user confirmed DLAA, SR, lighting and independent
  game/UI brightness controls work correctly.
- The stronger sharpening revision was played; the user confirmed the slider
  has a much more useful effect.

Other explicit model hints, scope/binocular transitions,
animal/foliage motion coverage, and other executable versions still need focused
live checks. No FPS gain or full temporal-quality validation is claimed yet.

See [the renderer notes](../docs/thehunter.md) for the confirmed input mapping.

### Known issue

Some lamp shadows can flicker at reduced render scales, especially Ultra
Performance. The same patch also flickered with the game's original TAA/FSR
at the same resolution and with RenoDX scene upgrades bypassed. The exact
cause remains under investigation: [issue #9](https://github.com/Gabarsolon/dlss-addons/issues/9).
The rejected extra-TAA and shadow-pattern experiments are excluded.

Known moon limitation: DLSS SR can show pixelated moon edges at reduced render
scales. The user reports a smoother moon with native DLAA (100%). This remains
unresolved.
