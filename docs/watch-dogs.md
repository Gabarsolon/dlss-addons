# Watch Dogs (2014)

Add-on: `watchdogs/`, v1.0.0/v1.1.0 and v1.2.0. DLAA and super resolution.
Set the game's anti-aliasing to **Temporal SMAA**.

The overlay's **Enable hotkeys** checkbox controls the add-on's F8/F9 actions
and development F10 capture. `WDDLSS/HotkeysEnabled` defaults on and persists
across restarts/core reloads. Disabling shortcuts leaves the overlay controls
and file-triggered diagnostics available. Key-down states still update while
disabled, so re-enabling does not treat a held key as a fresh press.

## The game

- D3D11 only, no native DLSS. The main module (`Disrupt_b64.dll`) is protected
  with VMProtect: its code cannot be read from the file or patched at run time
  (a patch was refused with an access error; the add-on does not try to get past
  that). Options are FXAA, SMAA, Temporal SMAA, MSAA and TXAA; the engine imports
  the TXAA resolve.
- **Temporal SMAA does not jitter the camera**: the matrices show none. The
  add-on injects the jitter itself.
- Velocity: written by skinned meshes and cars from their previous bone and world
  matrices. Convention: `current UV - previous UV`; an x above 1 means "subtract 2"
  (a flag), and y equal to -1 means "none written": use camera reprojection from
  depth and the previous view-projection matrix.

| Pass | Hash |
|---|---|
| Temporal resolve (inputs: depth R24G8, linear HDR colour before exposure, velocity R16G16F, history) | `3b0f9412` |
| Copy of the result back to colour | `bb902126` |
| Resolve variant used when rendering below native (no history blend) | `679f923e` |
| Spatial SMAA | `8a42a2cd`, `071e184d`, `1a091913` (the last blends) |
| HUD | draws with a `FireUiPrimitive` constant buffer into the render-size target |
| Final copy to the back buffer | `d7160b9a` |
| Depth of field downsample / composite | `fc0ef966` / `e5da6ffc` |
| RenoDX's output shader | `dbb1e269` |

A player reported profiler wires visible through geometry with DLAA only
(2026-12-07), reproduced with both DLLs. Cause: on the late path (upscaling or
Windy City II) the HUD is redirected with the add-on's own, empty depth buffer,
and the game draws depth-tested world primitives among the HUD (`4c4041ec` with
Windy City II). The HUD target now keeps the game's depth at native size, and
gets the scene depth scaled up when upscaling. The user confirmed the fix in game
with the development build, in both DLAA and super resolution.

## The render scale lever

The hard part. Findings, in the order they came:

1. `OutputScalingFactor="0.667"` in `GamerProfile.xml` had **no effect**. Neither
   did re-applying the resolution in game.
2. The engine's frame setup has a supersampling path (render size times a
   factor). `SuperSampling="1"` in the profile did not turn it on, and a patch to
   force it was refused (code is locked).
3. A data route: the render size lives in the view object the renderer keeps. A
   live write was accepted but the engine put 2560x1440 back within a second
   (refilled every frame, source not found).
4. **Solved.** The view setup does: if `OutputScalingFactor` is **above 1**, render
   size = surface size / factor. So `1.5` is 67% (0.667 was the wrong direction).
   No patch needed.
5. Live change: write that float into the running game's config object after
   checking it. Memory layout belongs to one build.
   Known to work: `Disrupt_b64.dll` linked 2019-05-06 (31,762,280 bytes). A player
   reporting "Render scale settings not found" has one linked 2014-10-08
   (45,637,848 bytes, validly signed). Both files are packed, with no code or data
   sections on disk, so addresses for another build cannot be read from the DLL.
   The 2014 DLL started with the 2019 game files, and its addresses were read from
   the running game (config global `+0x3a5c3d8`, vtable `+0x2ddcb30`, same factor
   offset `+0x5c`). The add-on tries both builds.
6. The engine keeps its own copy of the saved factor, so a preset chosen in the add-on
   was not remembered. The add-on now saves it in the ReShade settings and
   re-applies it at the first scene.

## How it was built

- **DLAA** first: the add-on injects an 8-phase Halton jitter as a viewport offset on
  scene-depth draws and replaces the resolve with DLSS. "Works quite good."
- A one-pixel blue line at the bottom and right (negative viewport offset leaves
  the first row and column unwritten): the add-on copies the neighbour in.
- **Super resolution, design A:** skip the resolve and spatial SMAA, run DLSS on the
  tonemapped frame before the HUD, redirect the HUD to a display-size target, let
  the game's last copy show it. Design B (DLSS at the resolve, NFS style, resize
  the later passes) was kept as the fallback and never needed. Live quality
  switching, the HUD and pause menu looked right from the first try.
- Which draws to jitter was first "more than 4 vertices", then "the vertex shader
  uses a projection matrix" (tried against the headlight flicker; the depth
  correction below was the real fix).
- Phase count grows with the square of the scale.

## Flicker, in the order it was found and fixed

| Symptom | Cause | Fix |
|---|---|---|
| Car headlights and lit surfaces flicker, grid on a kerb | Shaders rebuild positions from depth assuming no jitter | **Depth correction**: shaders that read scene depth get a copy with the offset removed. Only the slots still holding the add-on's copy are restored (first try turned the picture red by overwriting newly bound slots) |
| HUD label ("Explode") flickers when upscaling | The HUD mask lookup is in render coordinates | Rescale that constant per masked HUD draw on the GPU |
| Fence flickers when upscaling | Depth correction extrapolated across one-pixel gaps and pushed surfaces to depth 1 (sky) | Thin features use slope 0; never promote to sky |
| Distant lights flicker in the depth of field blur | The game's DOF blurs the jittered input | **Stable depth of field**: temporal accumulation of the DOF downsample input. First version ghosted: added depth rejection, a tighter clamp and motion weighting |
| NaN/negative values at the resolve | Hypothesis for black rectangles in the headlight pool | Cleanup at the resolve (not separately confirmed) |
| Power lines look jagged in DLAA | RCAS sharpening at 0.5 hardened thin wires (simulated offline) | Lower the sharpness; suggested, outcome not recorded |

Also added because the game has none: a **depth of field** switch (pass-through of
the composite).

## Texture mip bias

`log2(render / output)` plus an offset, default -0.5. The sliders for jitter
strength and the mip offset were added to diagnose; the offset had no visible
effect on the kerb pattern, and lowering the jitter strength to 0.18 stopped the
flicker but looked bad (the depth correction was the real fix).

## HDR with RenoDX

- RenoDX widens the frame to 16-bit **linear**. Its output shader applies the
  sRGB encode itself. The add-on's own gamma 2.2 on top made darks crush under
  DLSS. Fixed: the add-on's HDR path treats the frame as linear.
- The first picture was blurry when the game started on an upscaling preset:
  DLSS was created before the HDR frame existed (the SDR path rejects a 16-bit
  frame). Fixed by creating it after.
- Below native, the add-on swaps in RenoDX's output shader for the game's final
  copy.
- Both confirmed in game.

### The Fall of Windy City II 1.3.0

Pause-background flicker (2026-11-30): the menu still renders/resolves the 3D
scene, so absence of a resolve is not a pause detector. Its `GridGradient`
world effect draws after the resolve against scene depth. Cycling viewport
jitter underneath this late effect makes the background unstable. Detect the
effect by its reflected buffer name, hold jitter at zero while it is present,
and reset DLSS history at both transitions. Gameplay jitter resumes when it
disappears. DLSS stays enabled. Four native-resolution HDR frames showed mean
RGB differences before UI fall from .0412 to .0000276, and final menu differences
from .0192 to .0000186. The user confirmed the flicker gone in DLAA and SR.

Distant-light investigation: the user confirmed jitter strength zero stops the
flicker but harms image quality. Four Performance/HDR image frames at strength
one showed lamps nearly vanishing before depth of field (one region summed
14.7, .59, 6.0, 20.4), then being enlarged by the post effects. A test option,
`WindyCityStableDistantLights`, filters only distant, slow-moving highlights in
the DOF input, leaving the full-frame DOF accumulation option off. The shader
reprojects history by motion plus the difference between previous/current SR
jitter; it keeps blur and sharp colour in the same jittered pixel grid. DLAA's
already-resolved colour uses zero jitter difference. In the first live sample,
near pixels were unchanged and selected light-region brightness variation was
lower. The user subsequently confirmed
improvement but reported residual bloom flicker. The bloom extractor
(`16342df3`) reads the post-DOF composite, which retains a sharp colour component
outside the stabilized DOF input. The filter now also processes that extraction
input with a separate history, preserving the sharp scene and the mod's bloom
sampling. Both histories reset at pause-grid transitions. The new bloom path
is compiled and hot-loaded. The user still reports a little residual flicker;
further tuning was deferred while retaining the current improvement. Diagnostic
sequences also retain bloom input/output and DLSS output before/after sharpening
for a separate report of white reflection pixels during car motion. That capture
already contains the bright car speckles in the unresolved HDR scene and the
pre-DLSS image; sharpening increases their intensity but does not introduce them.
The user reported they seem to persist with F8 off and asked to leave that
artifact alone. No reflection or sharpening change was made for this report.

Headlight shadows: global `SpotsCastShadows` remains enabled, but the mod's
`dynamiclightprefab.lib` sets `bCastShadow` to false on the ten ordinary
`Vehicle.Vehicle_Headlight*` entries. Cinematic and `.CG` variants and auxiliary
GI lights are separate entries. The optional preparation tool appends a
database changing only those ten flags and stores a checked FAT v8 entry switch.
The overlay toggles the entry atomically, preserving the original FAT backup;
this applies at the next launch because the engine loads the database at startup.
Preparation verifies every field after serialization and rejects any other
semantic change. Data round-trip and on/off switching were checked locally;
the user confirmed restored shadows after restarting during release preparation.

DLSS compatibility status: the user confirmed DLAA works with the initial
seven-shader hash mapping. SR then lost the HUD and menus and showed a flickering
image, despite successful DLSS evaluations at 1280x720 -> 2560x1440.

The development trace isolated the missing final pass: native resolution uses
`d5cfbbc3`, while SR uses its filtered-sampler variant `681fca95`. HUD draws were
correctly redirected to the full-resolution target, but the unrecognised SR
final pass still sampled the original low-resolution frame, which no longer
received those HUD draws and had not been temporally resolved. Both final
variants have the same seven instructions and resource/constant layout. Mapping
`681fca95` to the existing final-pass handler was installed live. A fresh capture
confirms that mapping is active with composed full-resolution HUD draws. The user
confirmed SR, HUD and menus now work, with the earlier flickering gone.

The remaining SR-only ghosting was isolated by a user A/B test: turning off
**Stable depth of field (upscaling)** removed it. That extra accumulation does
not run in DLAA. The mod now has a separate
`WindyCityStableDepthOfField` setting, off by default, while the base game's
`StableDepthOfField` behavior is preserved. The overlay still permits opting
back in and explains the default. This keeps normal depth of field enabled;
only the add-on's extra temporal accumulation is disabled. No DLSS model or
motion-vector changes were needed for this ghosting report.

For this investigation, `watchdogs/build_dev.bat` now builds the development
loader and reloadable core described in the game's README. It forwards the same
draw, indirect, dispatch, pipeline and device events as the single-file build.
The loader retains game shader bytecode and replays it into a replacement core,
so changed shader recognition takes effect without recreating the game device.
The development-only F10 trace records post-resolve draws and HUD composition;
an armed trigger file waits for SR gameplay. Builds, ABI checks and isolated
reload/replay/failure-recovery checks passed. The first live core update was also
confirmed: generation 2 replayed 3570 pipelines in the existing game process, and
the next capture reported the new core's build time and SR final-pass mapping.

The mod replaces the game's shaders. Restoring the DLSS pass hashes alone does
not restore RenoDX HDR: RenoDX also identifies its replacement targets by shader
hash. The add-on can load, expose its sliders and select an scRGB swapchain
while none of its colour-processing shaders run.

Evidence from the 2026-11-30 investigation, with RenoDX v0.2025.615.1525:

- Comparing captured shader hashes against all 42 distinct DXBC shaders embedded
  in the installed RenoDX binary found seven replacement shaders in the older
  working capture (21 draws across three frames), and zero in the Windy City II
  capture. The older native-resolution HDR capture also includes RenoDX's output
  shader, `dbb1e269`; the Windy City II capture does not.
- The current OptiScaler log records RenoDX selecting linear Rec.709/scRGB and
  reports HDR active. The installed RenoDX still contains the D3D11-only guard
  described below.
- The DLSS source still contains both earlier HDR fixes: linear input without a
  second gamma decode, and forwarding RenoDX's output shader at lower render
  scales. They require RenoDX's replacement shaders to be recognised first.

This explains the reported inactive HDR sliders and incorrect brightness with
Windy City II. HDR compatibility requires adapting RenoDX's shader replacements
to the mod's tonemapping/output passes and checking their resource and constant
layouts. A local prototype now replaces the mod's tonemapping, native/SR output
and sixteen UI variants, preserving the mod's PQ LUT lookup and using the actual
upstream floating-point scene. Its D3D12 callback guard passed an isolated test.
The user confirmed working HDR appearance/brightness sliders during release
preparation. This modified RenoDX build is distributed as an optional compatibility build
with its upstream license and source patch. Runtime Neural Rendering compatibility
with this new build remains unverified.

## OptiScaler and DLSS 5 Neural Rendering

Many OptiScaler builds were tried; most crashed or gave a black screen at first.
The root cause of the freezes was the add-on, not the builds: **it cast OptiScaler's
D3D12 command lists to D3D11**. Fixed with `device_api` checks (the released
v1.0.0 has the bug).

- NR then worked. RenoDX plus NR reported "a shader could not compile": all of
  OptiScaler's D3D12 `CreateRootSignature` calls failed while RenoDX was loaded.
  With RenoDX parked, NR worked. The fix is a copy of RenoDX with its ReShade
  handlers patched to skip D3D12 devices (57 handlers; the stub code was tested
  offline). Confirmed in game: HDR, NR and DLSS together. Reapply the patch after
  any RenoDX update.
- Layout that worked: OptiScaler as `winmm.dll`, ReShade as `dxgi.dll`; or
  OptiScaler as `dxgi.dll` with ReShade renamed `ReShade64.dll` and `LoadReshade`
  on (needed with one fork, which crashed when hooking the DXGI factory).
- Installing NR needs `nvngx_dlssnr.dll`; settings `Dx11Upscaler=dlss_12`.

## December 1 community startup reports

The optional `RenoDX-WindyCityII-1.2.0.zip` shipped a binary importing
`MSVCP140D.dll`, `VCRUNTIME140D.dll`, `VCRUNTIME140_1D.dll` and `ucrtbased.dll`.
These are developer Debug CRT dependencies. Their absence can cause Windows
loader error 126 despite the add-on file itself being present. This is an
identified packaging defect; the ordinary VC++ Redistributable is not a fix
for that binary's Debug CRT imports.

A separate Debug-configuration build with the static retail CRT removes all
CRT DLL imports while retaining the tested source/shader configuration. Its
58 compiled shader payloads are byte-identical to the original build. Imports
are now only KERNEL32, USER32, SHELL32, dxgi and d3d11. A standalone loader test
reached the expected no-ReShade-host initialization rejection (1114), rather
than a dependency-resolution error. This is not an in-game HDR test. The local
runtime-fix ZIP and checksums are under `watchdogs/build/release/1.2.0-runtime-fix`.
`tools/check-release-imports.py` rejects Debug CRT and ASan runtime dependencies;
the actual old ZIP fails the check and the rebuilt ZIP passes.

The two "DLSS failed to start" reports contain no logs or GPU/driver details,
so their individual causes remain unknown. Code review found that NGX's
write-required application-data path was the game bin directory. The startup
candidate moves only that path to Local AppData, retaining bin for feature DLL
search. It adds hardware, driver capability and stage-specific startup logging.
The directory helper was checked with Unicode paths, fallback logging, a missing
environment variable and invalid parents. Single-file and development-core
builds pass. No affected user's startup failure or full game session has yet
been reproduced with this candidate. Request their logs before assigning a cause.

A user's positive report with a DLSS 5 tool establishes their tested combination,
not blanket compatibility with all DLSS 5/OptiScaler/RenoDX builds.

At the user's request, both candidates were uploaded to Nexus mod 630 on
December 1. The corrected optional HDR file is file 1968, version
`1.2.0-runtime-fix`; the defective file 1962 was archived by the replacement
upload. The startup candidate is optional file 1969, version
`1.2.0-startup-candidate`, explicitly named TEST BUILD. The existing main 1.2.0
file and page version remain unchanged. Authenticated readback confirmed both
new file categories and archive sizes. These uploads do not add gameplay proof.

December 2 follow-up: the user tested the installed runtime-fix RenoDX and
confirmed that both Game Brightness and UI Brightness work. The installed binary
matches the runtime-fix ZIP byte for byte (SHA256
`8beb0e137719d0137e14403f24a586b92890584dbbce683c35163e247a0189ed`).
Claude's November 29 HDR edits were checked against the released 1.2.0 DLSS
source: both linear-light copy shaders and late HDR feature recreation remain
present. The optional HDR ZIP's source patch also contains the D3D11 event guard
that replaces Claude's older binary patch. That fix sequence contains no extra
configuration-file edit to reproduce. No omitted companion file was identified;
the community report that only UI controls work remains unreproduced. Request
the affected user's exact controls, renderer/mod combination and ReShade log.

## December 3: motion-blur-off HDR and model selection

Disabling motion blur reproduced the
community Game Brightness failure. The user-triggered F10 trace contains Windy
City's four-input tonemap (`B051F36B` CRC32); only the five-input masked variant
was covered previously. A separate HDR replacement now maps its scene/LUT/
exposure slots and preserves scene alpha. It reuses the established tonemap and
float-target upgrade. Existing shader payloads are unchanged. The actual built
shader passes a synthetic original-shader baseline, alpha/HDR and independent
brightness checks. The user then confirmed the installed correction works with
motion blur off. Private evidence:
`acs-audit/issue7-reporter-log/motion-blur-off-capture`.

The development DLSS core also adds a remembered model dropdown (Default, J, K,
L, M, legacy E). It sets all five supported quality-mode hints, including explicit
zero hints when returning to Default, and recreates the feature with a history
reset when the requested model changes. Invalid saved values become Default.
The loader ABI and hotkey placement are unchanged. Both builds pass and the core
hot-reloaded successfully with Default; manual alternate-model testing is pending.

## December 3: motel transition resolve

The manually triggered capture while leaving the motel showed a real gap in
resolve recognition: `e7dd353d` wrote the scene immediately before the known
copy-back pass. Its depth/colour/velocity inputs at t0/t1/t2 and viewport/AA
constants match the existing history-free resolve. It is now mapped to that
path without treating the hash alone as evidence of Windy City installation.
DLSS history resets once on entering or leaving a history-free resolve.

The live development core logged successful native DLAA evaluation on the
additional path, and the user confirmed the motel exit no longer stops DLSS.
This establishes the local reproduction, not the reporter's untested setup.
The standalone 1.2.2 uses the same rendering change; the optional RenoDX file
remains 1.2.1. A separate motion-dependent white/dithered edge band remains
unresolved and is not included in this fix.

Development-only manual F10 traces now retain upstream passes even when the
resolve is unknown, saving used shader bytecode privately. Incomplete image
sequences stop after eight presents. No game shader bytecode or disassembly
is included in the repository or release.

## December 3: light/bloom investigation (v1.2.3)

User-triggered, matching DLSS-off/native-DLAA captures show nearly identical
pre-resolve neon energy, but about half the energy remains after DLAA; RCAS
slightly increases it, so sharpening does not explain the loss. The old
far-highlight stabilizer also excludes many visible lamps through its fixed
distance/brightness gates. Neither observation establishes the shadow/AO cause.

An independent GPU NGX replay of the four saved input/depth/motion frames
reproduces the energy loss. Inverting the reported jitter worsens temporal
variation; providing explicit exposure improves both energy retention and
relative variation. The manually captured engine exposure is a valid 1x1
R32_FLOAT texture, approximately 11.31 in this scene. The candidate tracks a
private GPU copy for early native DLAA and uses neutral exposure for HDR SR's
already tonemapped image. Native paths without the recognized exposure source
retain auto-exposure. No model is forced. NVIDIA's March 2026 programming guide
notes that some models always use auto-exposure regardless of the supplied
texture, so this is not assumed to affect all model overrides.

Follow-up: the user confirmed SR flicker was reduced, but Quality/Balanced
neon remained dimmer and DLAA still flickered. Native DLAA's saved neon region
has relative variation around 0.9% immediately after the resolve, increasing
to 14.8% before DOF. The expanded blur-input stabilizer reduces that input to
1.8%, but the sharp scene still bypasses it. This identifies late emissive
draws after the early resolve as a contributor. Windy City native DLAA now
uses the existing late SR composition route at native input/output dimensions;
its depth/motion/jitter continue through those late effects. Base-game native
DLAA retains the previous early route.

For late HDR DLAA/SR, a one-thread compute shader reads the known RenoDX b13
settings vector and supplies `80 / game_nits` exposure, normalizing the input's
scRGB diffuse white without scaling displayed colours. Invalid/missing settings
fall back to 1. This follows the supported HDR shader/settings ABI and does not
force a model. The user confirmed improved SR glow after this normalization and
steadier native DLAA after moving the resolve; HUD/image remained correct.
All eleven compute shaders compile/create. GPU checks pass valid/invalid
exposure normalization and eligible lamps plus foreground/motion/dark/reset/
depth rejection. The user's follow-up check found shadows/AO stable with the
camera still. The single-file build and dependency check pass; exact standalone
gameplay and broader scenes/settings/model combinations remain unverified.
Version 1.2.3 packages this tested rendering code. Private captures, NGX replay and checks:
`acs-audit/watchdogs-jitter-20261203`.

Manual development captures now work with DLSS disabled and include pre-resolve
colour and the engine exposure. Current-frame markers prevent labeling stale
motion/depth/DLSS outputs as a new engine-AA baseline. Existing files can remain
in the capture folder; frame metadata and timestamps must be checked.

## December 19: bottom edge flicker with motion blur

A Nexus user reported flickering along the lower border; the user reproduced it
with motion blur on only. When DLSS runs late (SR, or Windy City II in any
mode), `at_resolve` skipped `fill_edges`, so the row left unrendered by a
negative vertical jitter stayed about 45 times brighter than its neighbours.
Motion blur smeared it several rows up before DLSS saw the frame, in the jitter
phases with a negative offset only, hence the flicker.

A first fix filled the edge in `compose` and did nothing, for two reasons: it ran
after motion blur, and `prepare` never created the strip textures on the late
path, so the copies silently failed. The strips are now always created and the
fill runs at the resolve in both paths. The user confirmed the flicker is gone
with motion blur on; released in 1.2.5. Development captures also save
`dlss-input`, the colour given to DLSS.

"Stabilize distant lights" is now off by default; saved choices are kept.

## December 19: DXVK test

DXVK 3.2.1 was chained behind ReShade's `dxgi.dll`: DXVK's `d3d11.dll`, its
`dxgi.dll` renamed to `dxvk_dxgi.dll`, and `[PROXY]` `EnableProxyLibrary=1`,
`ProxyLibrary=dxvk_dxgi.dll` in `ReShade.ini`. RenoDX, SR and Windy City II were
active. ReShade, RenoDX and the add-on loaded, but:

- DXVK hid the NVIDIA GPU and reported an AMD one (vendor 0x1002), so NGX
  returned `dlss_available=0` and the add-on did nothing.
- The user reported broken HDR. The swapchain was scRGB; cause not investigated.
- The game crashed about 35 seconds after the swapchain was created, with
  `VK_ERROR_DEVICE_LOST`.

DXVK was removed. Frame rate was not compared. `dxgi.hideNvidiaGpu = False` was
not tried, nor was DXVK without RenoDX and the add-on.

## Not fixed

- Text on slowly turning tyres is blurry (probably no vectors for wheels; not
  investigated).
- A little flicker on very small distant things; fence mesh can shimmer in fast
  motion.
- Graphics settings other than Ultra are untested.
- Frame generation: the user asked about a DLSS-G integration; a small proof was
  proposed, not started.
