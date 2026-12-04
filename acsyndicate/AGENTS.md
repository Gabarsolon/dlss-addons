# AC Syndicate DLSS add-on

ReShade add-on for Assassin's Creed Syndicate (D3D11, x64, C++20): DLAA and DLSS
upscaling. `README.md` here is the user-facing description; `../docs/` has what
is known about the game and how the add-on works. Read both before changing it.

## Rules

- Never bypass or patch the game's copy protection, and never patch its code.
  The add-on reads and writes data values in its own process on an official copy,
  and changes draw calls through ReShade; nothing else.
- Do not close the game while the user is playing. Change `core.cpp` and hot
  swap it. If `loader.cpp` or `host.h` must change, say so and wait for the user
  to close the game.
- Releases are a single `.addon64`, like the Watch Dogs and NFS add-ons.
- Tune for the DLSS default model; do not force another preset.
- Keep the persistent **Enable hotkeys** checkbox near the bottom of the overlay,
  as required by the root `AGENTS.md`. It gates F7/F8/F9 and every development
  shortcut. Keep physical key state tracking active while shortcuts are disabled.
- Say what was tested in the game and what was not. A clean build proves only
  that it compiles.
- Game shader bytecode and disassembly stay out of git, docs and commit
  messages. Hashes are fine.

## Two builds from one source

| | Development (`build.bat`) | Release (`build_release.bat`) |
|---|---|---|
| Output | `build\acsdlss.addon64` (loader) and `build\acsdlss_core.dll` | `build\release\acsdlss.addon64` |
| Define | `ACS_DEV` on the core | `ACS_SINGLE` on both files |
| Core | loaded by the loader from a copy of the DLL, swapped live | linked in, called directly, no lock per draw |
| Test code | built | left out |

- Anything for testing goes between `#ifdef ACS_DEV` and `#endif`. A release
  build must contain none of: capture, `run_*` trigger files, perf timing,
  hotkeys that beep. Check with a search of the built file for those strings.
- Nothing the release needs may live inside `ACS_DEV`.
- Changes to `loader.cpp` and `host.h` need a game restart in the development
  build too.

## Layout

- `src/loader.cpp`: what ReShade loads: hooks, shader hash table, settings,
  overlay. Passes the game's draws, sampler binds and depth clears to the core.
- `src/core.cpp`: everything else. Exports `core_draw`, `core_samplers`,
  `core_clear_depth`, `core_stop`.
- `src/profile.h`: development-only GPU timings and shadow-cost comparison,
  included by the core under `ACS_DEV`.
- `src/cinematic.h`: validated FXAA-stage perspective resolve, linear-depth
  conversion and cinematic camera-cut resets. `src/cinematic_probe.h` is
  development-only. `src/exposure_reset.h` provides runtime adaptation recovery
  with development-only history readbacks and manual triggers.
- `src/character_motion.h`: experimental runtime geometry-derived character
  and vehicle vectors. `src/character_runtime.h` owns the in-memory shader cache
  and indirect draw/stencil callbacks; `src/character_probe.h` inventories draws
  in development only. Both builds receive shaders through `core_shader`.
  The development loader
  caches original VS/CS bytecode and replays it after a core swap. No game shader
  bytecode belongs in git. The remembered Character motion vectors checkbox is
  below Sharpness, above Enable hotkeys; `core_set_character_motion` forwards it
  without changing Host. Installing the updated loader requires a closed game.
- `src/video_vsr.h`: experimental runtime RTX Video SDK integration. Set
  `RTX_VIDEO_SDK` to the external SDK root before building. Use separate NGX
  parameter storage and a feature handle, sharing the existing device/init;
  stop video DLAA and VSR before shutting down NGX. Intercept only Bink PS `6fc3dae7` with
  checked planar inputs, full target viewport 0, no extra shader stages/UAVs and
  a direct triangle/quad draw. Replay the original conversion at video size,
  preserving UV crop and alpha; compose VSR RGB before later UI. F11 video
  diagnostics require a fresh press during playback and respect Enable hotkeys.
  Never arm a later video capture from a gameplay F11 press. Unsupported paths
  retain the original draw. Preserve all retained viewport entries; accept a
  single selected array-target slice and the observed 4x4 BGRA alpha placeholder.
  The user confirmed VSR quality; controlled playback FPS remains unverified.
  Pre-rendered cutscenes now make a separate native DLAA evaluation after optional
  VSR, including with VSR unchecked. Use separate NGX parameters/history/resources
  from gameplay. Encoded video has zero jitter/motion, flat depth, reset every
  evaluation. Do not claim real scene buffers or third-party NR compatibility.
  Mirror successful video evaluations to Host's overlay status without changing
  gameplay g_last_eval/history reset logic. Video F11 requests expire after two
  frames; do not capture another video later from a stale request.
  SDK files stay out of git. Per the user's preference, VSR defaults on, Medium quality;
  vehicle vectors default off and character vectors default on. Keep their saved
  settings independent, and keep the VSR quality dropdown visible when disabled.
  Label the main F8 checkbox DLSS; the Quality list selects DLAA or SR.
  The post-v1.1.1 path accepts a float16 Bink destination. RenoDX's retained
  video shader already applies HDR conversion: the failed capture reached 3.095
  before an incorrect UNORM8 pack clipped it to 1. Decode SDR from the checked
  original planes and 64-byte Bink matrix first, preserving original geometry/UV
  crop and fade. Run VSR/native video DLAA in SDR. Re-encode the enhanced RGB
  through the inverse matrix into private full-size float planes, then run the
  retained game/RenoDX pixel shader once with its original constants/samplers.
  The final pass uses full-frame UVs because the crop is already applied.
  Restore VS, PS, input layout/topology, original planes and all retained viewport
  entries. Keep the SDR-only path unchanged. F11 saves SDR intermediates and the
  selected final HDR array slice; capture remains user-triggered only. The user
  confirmed corrected contrast with VSR/HDR on; the capture retains HDR values
  up to 2.898 without nonfinite values. This verifies that tested profile/video,
  not every third-party HDR profile or playback performance.
- `src/camera_uploads.h`: runtime camera/projection and motion-blur compensation
  through supported ReShade map/unmap callbacks. `src/camera_math.h` contains the
  pure transforms; `tools/check_camera_math.py` checks the compiled helpers against
  independent matrix identities using synthetic data (requires NumPy).
- `src/host.h`: shared by both. New settings can use `Host::extra` without
  changing the layout (0 preset, 1 choice counter, 2-3 screen size, 4-5 game
  resolution, with 5 negative while switching, 6 DLSS model, 7 jitter choice).
  `core_set_hotkeys` forwards the loader's saved hotkey preference to the core,
  including after a swap, without changing the Host layout. Install the updated
  loader and core together while the game is closed to add this preference.
- `src/resolution_lookup.h`: read-only calibration of unfamiliar renderer-data
  layouts. Preserve the verified timestamp/RVA path. Search only writable,
  non-executable main-image sections, validate GPU vendor/device and settings
  fields, and require a unique candidate to follow an observed FXAA size change
  over repeated fresh observations. Static equal-size copies are ambiguous;
  never select the first or lowest address. Fail closed on ambiguity/overflow.
  The scan never writes. Existing checked Present commits remain the only writer.
  `tools/check_resolution_lookup.cpp` exercises the real helper using synthetic
  PE/data layouts, including protected pages, duplicates and ultrawide sizes.
- `tools/`: `check_shaders.py` (compile every HLSL string; run it after any shader
  edit, the shaders are compiled at run time and `build.bat` does not), `arm.py`
  and `perf.py` (start a test once the game has focus), `compare_*.py` (read the
  captures). Set `ACS_DIR` to the game folder.

## Build and deploy

```powershell
$env:SDK = '<folder with reshade\include, imgui and ngx>'
.\build.bat                # development
.\build_release.bat        # release
Copy-Item build\acsdlss_core.dll '<game folder>' -Force   # development: live, loads within 30 frames
```

The log line `core built <date time>` confirms a swap. To switch a game folder
between the builds, put `build\acsdlss.addon64` and `acsdlss_core.dll` (development)
or `build\release\acsdlss.addon64` (release) there, with the game closed, and
remove the other build's files. ReShade ignores files that do not end in
`.addon64`.

## Tests (development build)

Create the trigger file in the game folder; the game must have the focus and the
user must keep still, because the game pauses without focus and Windows gives a
background game less GPU time, which falsifies speed numbers.

| File | What it does | Read it with |
|---|---|---|
| `run_variants` | lines `mip_offset extra`: a DLAA reference, then each at half resolution, three frames each | `tools\compare_variants.py`. Use a quiet scene |
| `run_switch` | render widths in a row, an input picture after each; negative = switch directly. Hands off | the captures: a mean of 255 or near 0 is a bad picture; the log shows exposure |
| `run_perf` | eight configurations, 6 s each | the log lines `perf test:`, or `tools\perf.py` which adds the card's load |
| `run_profile` | selected mode/model, shadow correction on/off/on; 3 s warmup + 6 s measured per interval | `tools\profile.py`; `profile:` log lines |
| `run_shadow_compare` | original / optimized / original with correction enabled throughout | `tools\profile.py --compare-shadows` |
| `run_preset` | one integer: 1 DLAA, 2 Quality, 3 Balanced, 4 Performance, 5 Ultra Performance | `tools\preset.py <name>`; `preset command: settled` log line |
| `run_camera_mode` | 0 original, 1 inverse-only upload correction, 2 full projection (default) | `tools\camera_mode.py <original\|inverse\|projection>` |
| `run_specular_aa` | 0 bypass, 1 enable the glossy-material specular filter (default) | development-only comparison; publish the request atomically |
| `run_scene_state` | composed-screen capture even without TAA, then 15 s of classification inputs | `capture/screen_state_<ticks>.bin`: uint32 width/height followed by RGBA8; `screen state:` / `menu sample:` log lines |
| `run_cinematic_probe` | capture FXAA-stage camera/previous-view constants and input textures without requiring TAA | `capture/cinematic_<ticks>*`; raw game data stays private |
| `run_capture` | capture 12 DLSS input/output frames, like F11, without keyboard input | the numbered color/output/depth/motion files; copy previous captures first |
| `run_cinematic_capture` | wait for the supported cinematic resolve, then capture 12 input/output frames | per-frame `parts` logs identify cinematic/gameplay routing; a video without that resolve does not consume it |
| `run_exposure_reset` | one adaptation-reset pulse in the recognized exposure pass | experimental; development recovery also tries a pulse before another resize |
| `run_exposure_probe` | 15 seconds of nonblocking adaptation-history samples | `exposure state:` logs show exposure, velocity, target and luminance; development only |
| `run_character_probe` | four-frame draw inventory; optional hexadecimal PS hashes select position captures | private `capture/character_<ticks>` buffers and draw metadata |
| `run_character_motion` | 0/1 temporary development override; the saved user setting still gates it | not a keyboard shortcut; profiling restores the prior override |
| `run_character_motion_capture` | capture camera-only, character and merged vectors plus moving marks and diagnostics | private float32 vector texture, float16 merged vectors and per-draw history |
| `run_character_profile` | off/on/off with 3 s warmup + 6 s measurement each | cancels on focus loss, camera motion, resize or another test; restores settings |
| `run_picture` | label, 3..64 frames, original flag, optional relative mouse counts per frame | `tools\picture.py`; matched post-effects images before HUD |
| `run_ghost` | bias off, half, full, six frames each | `tools\compare_ghost.py <folder>` |

`run_profile` separately timestamps motion inputs, NGX, sharpening, HUD composition
and instrumented copies on the immediate context. Each result sums calls per valid
GPU frame and reports repeated NGX attempts. Shadow cost comes from frame-time
comparison, since its commands are recorded on deferred contexts. Expect visual
shadow flicker in the middle interval. Focus loss, a competing test, or a detected
map/menu resolution transition cancels the run and restores correction. Keep the camera and
settings still; repeat at native DLAA and SR for a meaningful FPS comparison.
Keep captures and GPU profiling in separate runs: readback/writing can stall the
game. Discard a hitch-contaminated interval and repeat the controlled comparison.

`picture.py --pan 1` makes a small camera pan, then reverses the successful mouse
events before acknowledging completion. It requires the game in the foreground;
do not hot-swap during an unfinished pan. Captures include camera pose metadata.
Both native and SR are captured after game effects, before the HUD, avoiding the
old `run_variants` mismatch between native pre-effects and SR post-effects output.
Scene freshness accepts either the gameplay temporal pass or a fresh supported
cinematic resolve; requiring gameplay TAA alone stalls a cinematic picture request.
`--hud` also captures the resolved HUD layer; `--shadow` adds sun-mask and first-frame
material inputs. These options require SR. State CSVs record upload/draw/evaluation
frames, jitter, resets and focus. Still captures can run without focus; pans and
FPS comparisons require it. A background capture does not establish foreground FPS.

For agent-controlled preset changes, use `tools/preset.py <name> --game-dir
<game-folder>` (`dlaa`, `quality`, `balanced`, `performance`, `ultra`). The core
uses the overlay's Host choice and normal checked resize path, saves Quality
through ReShade's config API, and acknowledges the actual rendered width once
settled. Requests wait while another test or a resize is active. This requires
only a core hot swap; no menu automation, screenshots, or loader restart.

Keys: F3 block-matching motion estimate (off, looked worse), F6 moving-object
bias 0 / 0.5 / 1, F7 extra jitter, F8 on/off, F9 jitter sign, F10 model sweep,
F11 capture 12 frames into `capture\` (width, height, format, rows).
Development F11 also arms a four-frame draw/stage inventory, position streams
for moving geometry and recognized materials, and the prototype's motion/depth diagnostics
when it is active in SR gameplay. `stages.txt` lists PS counts. A diagnostic-only
copy preserves geometry depth before later passes can reuse it. These files
remain private. Let the user choose capture timing with F11 when requested.

## How the game renders

- Anti-aliasing must be **FXAA**: FXAA (`05551a09`), then the game's temporal
  pass (`48f1ac4e` / `c3b53fc5`), HUD blend (`06a98a66`), and below native a
  copy to the screen (`3fc07d53`).
- Constants of the temporal pass hold the jitter change; two positions, a quarter
  pixel each way. DLSS gets the real value.
- The motion texture is camera only, coarse, and includes the jitter. The core
  recomputes motion from depth and the matrices of the motion pass (three
  variants) and the temporal pass, then adds twice the jitter. Moving objects
  have no vectors in this input. Checked on a running character: the values on her fit the
  camera's, not her own motion.
- Geometry and the motion pass are recorded on deferred contexts. Depth is
  reversed. The HUD is a 2-sample layer on the immediate context.
- Resolution: two int32 in the exe's data, found by the PE timestamp
  `0x57b2e43b` and the adapter vendor id 32 bytes before. The game rebuilds its
  targets when they change.
- Non-gameplay screens use 100% after ten completed frames, including low-draw
  playback without FXAA and supported live cinematics. A live cinematic retains
  its DLSS resolve as native DLAA; regular gameplay TAA restores the prior size.

## Pitfalls already met

- Going straight from one resolution to another can leave the picture dark
  (ambient light missing). Switching goes through half resolution and waits at
  least 75 frames and 2.5 s there; shorter waits brought it back.
- Confirm intermediate targets from the actual FXAA input with a fresh frame
  and matching dimensions; non-temporal screens otherwise waited for the
  12-second timeout. Preserve the settle interval and pending switch ownership.
- Queue resolution writes and commit only at the primary swapchain's Present;
  do not change game render dimensions inside a draw callback. Restore a depth
  SRV only while our replacement is still bound, preserving explicit unbinds
  and newer game bindings. See the December 1 map-crash audit before claiming
  that repeated map toggles are stable.
- Native fallback must include low-draw playback without FXAA or a supported
  temporal/cinematic resolve (the captured conversation has 52 draws/frame).
  Debounce ten completed non-gameplay frames. Supported live cinematics now use
  native DLAA: retain their resolve while requesting 100%, then restore the
  saved SR size only when regular gameplay TAA returns. Low-draw playback queues native directly,
  since it has no FXAA rebuild to observe; restoration uses the normal settled
  scene switch. Do not change the saved Quality setting during this fallback.
- The saved Animus loading-room draw dump contains the lighting signature
  fdf6a09f/75b266d7/580b5b09 together. With no native temporal pass, that full
  signature opts the room out of cinematic SR and into native fallback. Require
  all three in the same frame; a partial signature must not classify a cutscene
  as loading. The user confirmed the loading-room fallback works on December 1.
- After a switch automatic exposure can run away. Another resize helps, writing
  the old texture value does not. A rainy night can legitimately exceed 70000;
  an absolute >1000 threshold caused false recovery resizes. Comparing with a
  frozen pre-switch value also caused false resize loops during normal movement.
  Only nonfinite/nonpositive exposure triggers fallback resizes. The development
  candidate pulses the adaptation pass's reset after fresh matching FXAA targets
  and a 500 ms settle, once per final committed resolution; it is not proof that
  missing ambient lighting or every reported brightness error is fixed.
- Waiting on a GPU read back (`Map` without `DO_NOT_WAIT`) and per-draw work
  cost a lot. Mip bias used to run on every draw: it queued every recording
  thread on one lock (about 6 ms of thread time a frame). It now runs when the
  game binds samplers, through ReShade's `push_descriptors`, with a per-thread
  cache.
- Wider viewport jitter left edge bands. The full sequence now shifts projection
  and inverse camera matrices together, preserving the native mean centre, with
  no viewport shift. The old positive half-pixel viewport path is a fallback and
  development baseline; do not broaden that fallback.
- Corrected lighting camera uploads avoid most full-frame depth corrections;
  other depth consumers retain slope-based correction. Match upload frame and
  buffer layout before skipping work. Resource slots come from validated shader
  declarations, not stale bound SRVs.
- Preserve pre-correction camera data for HUD slot 2 in both VS and PS. Bind a
  private copy for HUD draws, and restore only if our override is still bound.
  Sharing the corrected geometry constants made the HUD shake by several pixels.
- The recognized multi-cascade sun pass reconstructs rays in its vertex shader;
  HBAO+ uses its own UV-to-view bias. Correct these independently of the scene
  inverse matrix. Keep the unhandled single-cascade sun path on its depth fallback.
- The water specular filter changes only the exponent channel of glossy material
  encoding 1, using packed octahedral normals and a capped variance floor. It must
  remain idempotent and preserve material IDs and the other channels. This encoding
  is not guaranteed to identify water exclusively. See the audit for partial results.
- Frame time for uploads advances at the game swapchain's API Present, before
  early deferred recording. Immediate draws only publish a monotonic maximum;
  ReShade draws inside Present must not regress that clock. `g_frame` is thread
  local, and temporal freshness is atomic. This does not resolve every lifetime
  question in the renderer; see the audit.
- A core loaded below 1280 render width never learned the depth direction, because
  the loader ignores clears under 1280 wide; it now assumes reversed.
- Editing source with Python in a shell: backslash escapes eat paths (`\v`
  became a tab). Write scripts to a file.

## Open

- Performance: repeated original / optimized / original SR tests gained about
  4–7%, with roughly 15–17 full-frame depth corrections reduced to 1–2. NGX itself
  remains the largest measured integration stage (about 3 ms here). See the audit
  for paired results, scene changes, native checks and remaining attribution limits.
- Characters ghost on their own animation; the current motion input lacks object
  velocity. Other sources and a custom object-motion pass remain under investigation.
  See `../docs/ac-syndicate-audit.md` for the November 30 audit and evidence limits.
- The development character prototype uses final VS positions, not an engine
  object-velocity buffer. FirstInstance/InstanceID are frame-local. CPU cloth
  rotates through three vertex buffers: recognize the observed cycle, retain
  references and invalidate it on a fourth buffer. Match topology and validate
  world displacement; this is not proof of persistent actor identity in crowds.
  Use the original viewport depth range/rasterizer/scissors. The moving-pixel
  mask and a private depth target choose the candidate nearest the scene depth
  within 0.02 world units. Never loosen this bound just to whiten a coverage map.
  Current budgets are 32 character and 40 vehicle histories, with 65536 vertices
  per draw except the observed 91308-vertex hair path (capacity 131072).
  A fresh moving stencil bit 0x40 gates rigid VS 66cdc958; horse VS 6ac9b637 and
  additional head/eye/hair paths have checked shader gates. Rigid world motion
  below 0.001 metres retains camera motion instead of injecting float noise.
  Separate saved CharacterMotion/VehicleMotion settings gate capture and resolve;
  an older loader's combined checkbox still gates both until it forwards the
  separate vehicle setting. Never change that legacy contract on a core swap.
  Both settings, and optional VideoVSR/VideoVSRQuality, sit above Enable hotkeys.
  A missing VehicleMotion preference defaults off, not to the old combined value.
  unsupported or mismatched draws retain camera-only motion.
- Separate command lists can reuse the same indirect argument slot in one
  frame. Retain up to four occurrences, then compare topology on the GPU
  against previous occurrences of the same batch, regardless of recording
  order. VS b9 resources rotate every frame and cannot identify histories.
  Retire inactive batches under each category's cap without evicting current
  or previous-frame entries. Topology and world-distance checks still do not
  prove actor identity for identical meshes in a crowd.
- Compute passes that read depth are not corrected (the loader does not forward
  dispatches); nothing visible from that so far.
- Tested on one PC and one exe build, 1440p 16:9.


## Video-to-live lighting recovery

A direct low-draw playback resize does not rebuild 3D lighting. Record that debt
and, after ten supported perspective frames, warm half-size lighting before
returning to native DLAA. Keep quality ownership and Present-only writes. Do not
accept intermediate FXAA targets while a resize is still queued. Gameplay's
normal restoration clears the debt; already-native playback needs no warm-up.
The user confirmed this fixes the reported Balanced/video/live exposure failure
at 1440p. Twenty-eight transition checks include all SR modes at 1080p and 4K;
those output sizes have no separate live visual test. Keep broader exposure
limitations documented instead of claiming every case is fixed.

Track observed matching FXAA frames for the half-size warm-up, including when
the user selects Performance directly. Already being at half size is not proof
that 75 scene frames and 2.5 seconds have completed. Reject stale/future or wrong
dimensions, count each observed frame once, and restart observation after a
rendering interruption. Preserve the Present-only commit and bounded timeout.
The post-v1.1.1 candidate also guards the checked 36-byte exposure feedback for
five seconds after a committed resize/reset. Use the original adaptation shader's
reset flag only for an explicit reset or invalid feedback, with a valid meter;
do not clamp valid night-time exposures or write fabricated brightness values.
Keep the intermediate resize: finite but wrong lighting and black NGX output
are not proven to be repaired by this guard.

For both build modes, runtime motion/video/upload hooks must be registered before
rendering begins. Keep probes, readbacks, test commands and trigger filenames
behind ACS_DEV. The single-file build must include every user-facing setting.

## RenoDX HDR compatibility

Keep float HDR through DLSS, sharpening and HUD composition, including the final
copy-format checks. `src/hdr_compat.h` reconstructs packed RGB8 normals in float32
for the checked lighting input layout; writing quantized values back to half
float did not fix the decoder's floor/fraction errors. Restore a bound normal
view only while the private override is still bound. This correction belongs in
both builds. Evening exposure can be large; do not infer a failure from its
magnitude alone. See the December 2 audit for user-confirmed scope and limits.
