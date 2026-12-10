# Assassin's Creed Syndicate DLSS

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/acsyndicate-v1.1.4) · [Nexus Mods](https://www.nexusmods.com/assassinscreedsyndicate/mods/217)

DLSS for Assassin's Creed Syndicate (2015, PC), as a ReShade add-on: DLAA at
native resolution, or DLSS upscaling with the HUD and menus drawn at screen
resolution. It uses the game's own depth and camera matrices. No optical-flow
estimates.

**v1.1.4.** Tested on one PC: 2560x1440, RTX 5060 Laptop GPU,
Ubisoft Connect version. SDR and the RenoDX HDR gameplay path below were tested.

**Updates since v1.1.1:** Character motion vectors also run during
native DLAA gameplay when their checkbox is enabled. Vehicle vectors remain SR
only, and live cinematics retain their existing camera-motion path. The VSR
candidate decodes the original SDR video planes before VSR/native video DLAA,
then runs the retained game/RenoDX color shader afterward. This avoids clipping
already-converted HDR video into the SDK's UNORM8 input. GPU fixture checks pass
for SDR/HDR targets with VSR on/off. The user confirmed character vectors in
native DLAA and corrected HDR video contrast; the final playback capture retains
HDR values above 1 while the SDK input stays SDR.
These changes are included in v1.1.3.

Version 1.1.3 also corrects the scene/camera frame counters for
Smooth Motion. The user confirmed stable DLAA and Performance with Extra Jitter,
and a working frame-rate increase, with RenoDX unloaded. RenoDX alone reproduced
a black screen with Smooth Motion; that separate conflict remains unresolved.
Frame pacing has not been benchmarked.

The exposure recovery tracks 75 actual matching scene frames and at least
2.5 seconds before leaving the half-resolution lighting warm-up, including a
recent selection of Performance. A bounded GPU guard can reset invalid exposure
feedback against a valid luminance input after a resize. It keeps the existing
intermediate-resolution workaround. GPU and transition tests pass; the full
visual exposure issue remains open. Version 1.1.4 addresses a reproduced black
DLAA output after SR transitions: feature disposal now waits for GPU completion
and requests release of NGX cached feature memory. The user confirmed two
Performance-to-DLAA cycles and a nonblack final capture in SDR, Smooth Motion off.
Broader transitions and HDR still need verification.

## RenoDX HDR compatibility

This update was checked with Voosh's RenoDX AnvilNext 2
20250615 profile, FXAA and DLSS SR. The user confirmed the HUD returns and face
and building corruption is gone in evening and daylight scenes.

HDR scene/output, sharpening and HUD composition retain floating-point values.
The profile also upgrades the game's packed RGB8 normal buffer to half float,
which changes the lighting decoder's floor/fraction calculations. The add-on
supplies a float32 reconstruction of the original RGB8 codes to matching lighting
inputs. It preserves the source buffer and restores overridden bindings.

Keep FXAA selected for DLSS. The original RenoDX profile by itself requires
MSAA/TXAA; the FXAA correction comes from this add-on. The correction continues
during an F8 comparison after DLSS has initialized. Its GPU overhead has not been
measured. Native DLAA, menus, video processing and other HDR builds need broader
verification. No patched RenoDX binary is required or included; keep the
original `renodx-anvilnext2.addon64` installed beside this add-on.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `ACS.exe` (Direct3D 10/11/12; it becomes `dxgi.dll` next to the exe).
- `nvngx_dlss.dll` next to `ACS.exe`, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.
- The Microsoft Visual C++ x64 runtime.
- For optional video enhancement, `nvngx_vsr.dll` from NVIDIA RTX Video SDK 1.1
  (included in the release ZIP, under NVIDIA's license).

## Install

1. With the game closed, extract the release ZIP next to `ACS.exe`, then add
   `nvngx_dlss.dll`. Keep `nvngx_vsr.dll` there for video enhancement.
   When upgrading a development install, remove its old loader/core files first.
   Do not load two copies of the add-on.
2. Start the game and set anti-aliasing to **FXAA**. With any other setting the
   overlay says *Not running*.

Other tools that replace DLSS/DLAA can conflict. Third-party Neural Rendering
plug-in compatibility is untested. OptiScaler is not required.

## Controls

ReShade overlay, window **AC Syndicate DLSS**:

| Setting | Key | Meaning |
|---|---|---|
| DLSS | F8 | Enables DLAA or DLSS SR, according to Quality. Off gives you the game's own picture, for comparison |
| Jitter | F9 | Sign of the camera jitter. Leave on *Normal* |
| Quality | | DLAA 100%, Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%. Remembered. Greyed out with *Switching, please wait...* while it changes |
| DLSS model | | *Default* is what the add-on is tuned for. The others are for experiments |
| Extra jitter | F7 | On by default for SR. Uses a full projection-jitter sequence for better detail. Off looks softer. Native DLAA keeps the game's jitter |
| Sharpness | | 0 (off) to 1, default 0.5. RCAS applied to the DLSS output |
| Character motion vectors (experimental) | | On by default; geometry-derived motion for recognized characters |
| Vehicle motion vectors (experimental) | | Off by default; recognized carts and horses |
| Video Super Resolution (experimental) | | On by default; enhances supported pre-rendered videos |
| VSR quality | | Low, Medium (default), High, Ultra; higher settings use more GPU time |
| Enable hotkeys | | On by default and remembered. Turn off to disable all add-on shortcuts, including development keys; overlay controls remain available |

Log: `acsdlss.log` in the game folder.

Character and vehicle options remember their choices independently. Character
motion uses final animated vertex positions for recognized cloth, equipment,
skin, head, eye and hair draws. Vehicle motion covers recognized carts and horses.
Rigid motion under 1 mm per frame retains camera motion to avoid numerical noise
on parked carts. The stationary-cart improvement still needs visual confirmation.
These options reduce ghosting; they do not add animation frames to the game's
cloth simulation or guarantee coverage of every actor.

## Quality list

The game has no render scale slider that reaches every preset, so the **Quality**
list writes the render resolution into the running game's settings in memory.
Changing it takes a few seconds: the game is taken to 50% first and then to the
target, because going straight there sometimes left the picture without ambient
light. No game code or file is patched.

The release recognizes the original executable with PE timestamp `0x57b2e43b`
and the updated Ubisoft executable described below. On an unfamiliar layout the
Quality list remains hidden until calibration succeeds.

Version 1.1.3 also recognizes the updated Ubisoft executable
with timestamp `0x6932e389` and image size `0xA422000`. The user confirmed
Performance at 1280x720 to 2560x1440 with a correct image/HUD and no recognition
warning. It retains the original
build profile and the calibration fallback for other layouts.

**Resolution calibration:** unfamiliar builds can calibrate the
settings location without uploading the executable. In gameplay, change the
resolution using the game's own graphics menu, wait at least two seconds in
gameplay, then change back. The add-on searches only writable, non-executable
image data and checks the active GPU and actual render-target dimensions. It
requires one candidate to follow a real size change over repeated observations;
duplicate or invalid candidates leave preset control disabled. `acsdlss.log`
records the executable metadata, candidate count and calibration result. This
still depends on the observed settings structure and has not been confirmed on
the reporter's Steam executable. It does not imply a fix for HDR or exposure.

Menus, the map and playback screens without a supported scene resolve switch
automatically to **100% render size**, then return to your selected DLSS preset.
This includes video playback with no FXAA or temporal pass. Supported in-engine
cinematics now use **native DLAA** with their fresh camera and depth, because
their camera-only motion is insufficient for good SR on animated faces. Gameplay
restores the selected SR size. A switch from Ultra Performance can include the
usual intermediate lighting settle before reaching 100%.
The recognized Animus loading room uses 100% even though it exposes that
cinematic camera/depth path; your selected gameplay preset is restored afterward.

100% on a screen without a DLSS resolve is a native-resolution fallback.
Scene-resolution changes observe rebuilt FXAA targets and retain a minimum
2.5-second lighting settle time. Low-draw playback without FXAA switches directly
to 100%; returning to a rendered scene uses the normal lighting settle path.

## "DLSS failed to start"

Check that you have an NVIDIA RTX card with a current driver, that
`nvngx_dlss.dll` is next to `ACS.exe`, and that no other DLSS mod is installed.
If it still fails, open an issue with `acsdlss.log`.

## Known issues

- Some character, arm and facial ghosting remains, especially at very low SR
  resolutions. Experimental geometry-derived motion reduced ghosting in the
  user's gameplay checks. Coverage and identical actors in crowds need broader
  testing. An earlier expanded version cost about 4% FPS in one controlled scene;
  the latest combined implementation has not had a controlled FPS comparison.
  Character overrides apply to gameplay; live cinematics use native DLAA.
- Vehicle motion is experimental and off by default. Disable it if carts become
  unstable. The latest stationary-cart candidate is not visually confirmed.
- Performance and Ultra Performance can still lose detail against native DLAA.
  The new projection sequence improves reconstruction without moving the viewport
  beyond the image edges. It does not supply missing character motion vectors.
- Fine distant shadows and animated water can still shimmer with extra jitter.
  Shadow and ambient-occlusion reconstruction now follow the shifted camera;
  a specular filter reduces very sharp water highlights. This is a partial
  improvement, with broader glossy highlights as the tradeoff.
- The frame rate gain is smaller than the render scale suggests: DLSS evaluation
  still costs GPU time. The November 30 optimization gained about 4â€“7% over the
  original SR path in repeated controlled tests on the test PC, while preserving
  shadow correction and the default DLSS model. Results depend on the scene.
- Occasionally, changing DLSS quality or transitioning from a pre-rendered video
  to a live cutscene can make the image too dark or too bright. Lighting rebuild
  and adaptation-reset workarounds are included, but this is not fully fixed.
  If it persists, switch to another quality setting and back when gameplay resumes.
  The user confirmed the latest video-to-live recovery fixes their reported case;
  other transitions still need broader testing.
- Passes are found by a hash of their shader. Settings other than the ones
  tested may use shaders the add-on does not recognise.
- The game has online features through Ubisoft Connect: play offline, add-ons
  are at your own risk.

## Build

Visual Studio 2022 Build Tools (x64). Point `SDK` at a folder containing:

- `reshade\include` from [crosire/reshade](https://github.com/crosire/reshade)
- `imgui` (headers, version 1.92.5) from [ocornut/imgui](https://github.com/ocornut/imgui)
- `ngx` (headers) and `ngx\libs\nvsdk_ngx_d.lib` from [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)

Also set `RTX_VIDEO_SDK` to an external NVIDIA RTX Video SDK 1.1 folder with
`include/nvsdk_ngx_helpers_vsr.h`. Then run `build_release.bat` for one
`build/release/acsdlss.addon64`, including the runtime motion/video features.
`build.bat` builds a hot-swappable development core; its optional video integration
uses the same environment variable. SDK headers and binaries stay outside git.

## Pre-rendered videos

Video Super Resolution enhances the recognized Bink video conversion before UI,
preserving crop and alpha/fades. It defaults on at Medium; Low/High/Ultra are also
available. Higher settings cost more GPU time. Live testing confirmed improved
video quality at 1600x900 to 2560x1440; controlled playback FPS remains unmeasured.
Unsupported video paths retain the original draw.

Recognized videos also receive a separate native DLAA evaluation, including with
VSR off or unavailable. Encoded video has no engine scene buffers, so this uses
flat depth, zero motion/jitter and a reset every frame. It does not create real
scene vectors or temporal samples. The user confirmed video DLAA works; third-party
Neural Rendering compatibility is untested. Live-rendered cutscenes instead use
their actual camera/depth at 100% render size.

The add-on source is MIT licensed. Bundled `nvngx_vsr.dll` remains subject to
`NVIDIA_RTX_Video_SDK_License.pdf` and `THIRD-PARTY-NOTICES.txt` in the ZIP.
`nvngx_dlss.dll` is not bundled.

## How it works

The game runs FXAA and then its own temporal pass. The add-on turns the FXAA draw
into a plain copy and has DLSS replace the temporal draw.

- **Depth.** Reversed. The add-on keeps the game's depth for DLSS and for its own
  motion pass.
- **Motion vectors.** The game's own motion texture is camera only, ten bits and
  coarse, which is too little for the slow camera sway. The add-on works the
  motion out again from depth and the game's camera matrices at full precision.
  Experimental geometry-derived vectors add recognized character and vehicle
  motion; unmatched surfaces keep camera motion and a moving-object history bias.
- **Jitter.** Native DLAA keeps the game's two quarter-pixel positions. SR uses a
  full Halton sequence (32 phases at Performance), applied to checked camera
  constants through ReShade's upload callbacks. Projection and inverse matrices
  agree, the viewport stays inside the image, and the game's motion-blur input is
  compensated. DLSS receives the actual jitter separately from camera motion.
- **Shadows.** Lighting passes with corrected camera constants reconstruct the
  correct position directly. Remaining depth consumers use corrected depth along
  each pixel's own surface. Only texture slots actually read by the shader are
  inspected, avoiding unused correction work. The recognized multi-cascade sun
  pass and HBAO+ ray reconstruction also follow the shifted camera.
- **Water highlights.** With extra jitter active, a normal-variance roughness floor
  reduces specular aliasing in the recognized glossy white-specular material
  encoding used by water. It preserves normals and other specular channels.
  Other glossy surfaces sharing this encoding may also have broader highlights.
- **HUD and menus.** The HUD is a 2-sample layer. Its draws are redirected to a
  layer at screen size and blended over the DLSS output. A menu with no scene
  gets the same treatment with a smooth upscale. HUD camera constants retain
  their values from before the extra projection jitter, keeping screen text still.
- **Textures.** Samplers get a negative mip bias of `log2(render / screen)` when
  the game binds them, so textures stay sharp at lower render scales.
- **Brightness.** Resolution changes use a settled intermediate size and an
  adaptation reset. A video-to-live transition also rebuilds 3D lighting targets.
  These are workarounds; some exposure errors remain.

`docs/ac-syndicate.md` in the repository root has the details, including what was
tried and did not work.

## Uninstall

With the game closed, remove `acsdlss.addon64` and the bundled `nvngx_vsr.dll`
if no other add-on uses it. No game files need restoring.

## Warning

Add-ons in an online game are at your own risk, including the risk of an account
ban.

Not affiliated with Ubisoft or NVIDIA.
