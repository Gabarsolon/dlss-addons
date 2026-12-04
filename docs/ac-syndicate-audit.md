# Syndicate SR audit — 2026-11-30

The initial offline audit below covers the source, saved November 29 logs, six
probe captures, and the relevant Claude conversation. Subsequent in-game work
found and fixed redundant depth correction and restricted SR jitter coverage.
The final sections record controlled FPS gains, matched DLAA/SR picture checks,
and the remaining limits. Native DLAA remains the reference.

## What was actually installed and tested

At the start of the audit, the installed `acsdlss.addon64` matched public 1.0.0
(SHA-256 `75a3ddc83542df36d4a1f4e774e56623c92ba1231ef22ea2d5fdec6a340de1c7`).
It is the single-DLL release, without the development diagnostics. Saved settings
select Performance, the default model, extra jitter, and sharpness 0.5.

The earlier Claude conversation records the earlier sampler
lock fix and shadow-depth reuse. The user then chose to release and continue
performance work later. The finer eight-configuration investigation was proposed
and exists in the current development source, but the saved performance log only
contains the older four-configuration runs. It does not establish which remaining
stage dominates the unexplained cost.

## Performance: measured cost, incomplete attribution

The final saved run at 2560x1440 output / 1280x720 render size reports:

| Configuration | Frame time | FPS |
|---|---:|---:|
| Add-on off, still rendering at 720p | 10.00 ms | 100.0 |
| SR with extra jitter and corrected shadow depth | 15.62 ms | 64.0 |
| Extra jitter, without shadow-depth correction | 14.74 ms | 67.8 |
| Extra jitter off | 14.78 ms | 67.7 |

This establishes about 5.6 ms of overhead over the stretched low-resolution
baseline in that scene. It does **not** measure the gain or loss versus native
1440p DLAA. The last two configurations suggest roughly 0.9 ms for the shadow
correction path in this run; that is a frame-time difference, not an isolated GPU
timestamp for that shader.

The logged `upscale gpu 3.45 ms` times the whole `upscale_timed` function:
motion/bias preparation, NGX evaluation, and RCAS, with conditional setup inside
the same scope. Calling this “DLSS itself” was too specific. About 1.3 ms remains
outside that block and the estimated shadow cost, but those measurements cannot
assign it to HUD composition, copies, or another stage.

The aggregate draw-CPU counter is atomic, but sums time across recording threads.
Its total is not a serial cost or proof of a current CPU bottleneck. An earlier
version of this audit incorrectly described the counter as unsynchronized.
The historical GPU-load observation was 99%; repeat
measurements must use the focused game, a steady scene, and settled render size.

## Motion: what can be reused, what must be generated

The current add-on reconstructs **camera motion only** from depth and camera
matrices (`acsyndicate/src/core.cpp`, `kDecodeSource`). The game's moving-object
mark reduces history through the bias mask; it does not supply object velocity.
The earlier moving-character measurement confirms this limitation of the input
currently used, not an engine-wide impossibility.

Across all six saved probe captures, the observed writers to the motion targets
are only `f85dcf04`, `5eb04017`, and `c4db27e6`. Their captured pixel-shader inputs
contain depth and camera constants, with no per-object transform input. No
additional geometry or compute writer to those same targets was found. This is
evidence about these captures and bindings, not an exhaustive search of all game
modes or resources.

A wider shader inventory found previous-vertex data in compute shaders
`1db43fe0`, `bc1be203`, and `c6f45889`. These belong to **cloth simulation**, not
a general character-velocity pass, and none was dispatched in the six captured
traces. Simulation history may refer to a simulation step rather than the previous
rendered frame. It is not yet a usable DLSS input. A previous-screen matrix in
another vertex shader likewise does not prove previous object/animation data.

Object vectors remain feasible as a separate rendering feature, subject to
verification of the game's draw data:

1. Find a repeatable moving-character draw and identify its instance transform,
   skinning/deformation resources, vertex layout, and object identity.
2. Locate previous-frame equivalents or retain our own GPU snapshots, matching
   the same object and mesh across frames. Buffer reuse, crowd instances, LOD
   changes, and objects newly entering view need explicit handling.
3. Render a depth-tested velocity pass using current and previous deformed
   positions, preserving silhouettes and coverage. Camera-only motion remains
   the fallback for pixels without valid object history.
4. Verify a stationary camera with moving characters, then a following camera,
   before enabling it for SR. Measure the extra GPU cost separately.

Rigid-object transforms alone would not fix animated limbs or cloth. The old
block-matching estimator was already tried and judged worse; it is not evidence
that geometry-derived vectors would fail. Better vectors may reduce ghosting;
they do not explain or remove the current SR performance overhead.

## Comparison with Watch Dogs

| Area | Watch Dogs | Syndicate |
|---|---|---|
| Motion input | Uses the game's velocity for objects where available; camera reconstruction for its invalid sentinel | Reconstructs camera motion; moving-object mask only |
| Geometry jitter | Add-on Halton sequence across a full pixel; repairs exposed image edges | Native two-position jitter plus a restricted positive half-pixel sequence |
| SR insertion | After scene post-processing, before HUD | Also after scene post-processing, before HUD; DLAA runs earlier |
| HUD | Draws into a screen-size single-sample layer | Screen-size two-sample layer, followed by compute composition |
| Evaluation guard | Composition latch prevents a second composition | Stretch fallback has a frame guard; `before_hud` has no equivalent guard |
| Draw threading | Main rendering path handles the immediate context | Geometry/motion handling must also support deferred recording contexts |

Watch Dogs' object velocities can be decoded directly; copying that decoder
cannot create missing Syndicate velocities. Its edge repair and evaluation latch
are useful patterns, but the different render targets and threading require
adaptation.

## Other findings and next work

- **Original concurrency hazard (frame snapshot now fixed):** `core_draw` wrote global `g_frame`
  from every context, despite the nearby comment restricting per-frame writes to
  the immediate thread. Other frame settings are written on the immediate thread
  and read during deferred recording. CPU locks around individual depth accesses
  also do not establish which recorded frame's depth and matrices reach the
  immediate evaluation. Establish immutable per-frame state and capture lifetime
  before attributing visual artifacts to this. A current visible failure caused
  by the remaining hazards has not been demonstrated. The current frame snapshot
  is thread-local and temporal freshness is atomic; broader ownership still merits review.
- **Original jitter compromise (now replaced for SR):** `extra_span()` is fixed at 0.5. The best old
  still-image scores came from a broader sequence that was subsequently restricted
  because of shadows, edge bands, and occasional black stripes. The final release
  sequence was not remeasured. Test coverage and edge handling before expanding it;
  simply restoring the earlier full sequence would restore known risks.
- **Unconfirmed duplicate evaluation:** `before_hud` can evaluate again if its
  eligible HUD blend repeats in a frame. However, each saved three-frame probe
  has three HUD blends and three temporal draws, so these captures do not show
  repeated HUD evaluation. Count successful NGX evaluations per presented frame
  before calling this an existing performance cause.
- **Secondary lifecycle issue:** biased samplers retained across bias changes
  are not released by `core_stop`; their borrowed original pointers also need
  defined lifetimes. This merits cleanup during development, but does not explain
  the measured steady 5.6 ms by itself.

Compare native DLAA, native without the add-on, stretched low resolution,
and SR in the same scene. Then fix measured costs and frame-state ownership,
revisit SR sampling quality, and prototype object vectors independently. Keep
the default model and the working DLAA path as the reference.

## Development instrumentation prepared after the audit

The development-only `run_profile` test now provides separate immediate-context
GPU timestamps for motion preparation, NGX evaluation, sharpening, HUD composition,
and instrumented copies. Per-frame sums include repeated calls, and NGX attempts,
successful calls, and frames with repeated attempts are reported separately.
Queries are read without flushing or waiting, with a bounded pending ring;
disjoint clocks and incomplete spans are explicitly reported.

It runs shadow correction on/off/on, each with three seconds of warmup and six
seconds of measurement. This estimates the correction path's frame-time impact;
it does not claim an isolated GPU timestamp for deferred-context shadow work.
The middle interval can show shadow flicker. The test restores correction when
finished or cancelled on focus loss, detected map/menu resolution transitions,
resolution switching, or a competing test. It leaves the chosen render mode,
model, jitter and sharpness alone.

Run `python acsyndicate/tools/profile.py --game-dir <game-folder>` with the
development build installed, focus gameplay, and keep still for about 30 seconds.
Separate runs at native DLAA and SR are needed for that comparison. Development
loader locking is present in both test runs; final FPS must also be checked in
the release build. Compiling and mocked query-lifecycle checks passed. Subsequent
in-game measurements are recorded below.

## November 30 in-game results

Default model, sharpness 0.5, 2560x1440 output, same rooftop camera position.
These are development-build measurements, not a new optimized release. The
scene's lighting and traffic continue to change between runs.

| Configuration | FPS | Frame time | NGX GPU time |
|---|---:|---:|---:|
| SR, 1280x720 input | 86.0 | 11.628 ms | 2.923 ms |
| SR, shadow correction off | 91.7 | 10.909 ms | 2.883 ms |
| SR, correction restored | 87.3 | 11.450 ms | 2.843 ms |
| Native DLAA, first interval | 61.5 | 16.257 ms | 2.293 ms |
| Native DLAA, middle interval | 61.0 | 16.393 ms | 2.315 ms |
| Native DLAA, repeated interval | 61.2 | 16.349 ms | 2.306 ms |

SR is approximately 41% faster than native DLAA here. The shadow-correction path
costs about 0.6 ms by the average of the surrounding SR frame times; removing
the whole path represents roughly 4–5 FPS of headroom in this scene, with its
visual correction also lost. The baseline drift and slightly different NGX
times limit the precision of that estimate. Native DLAA does not need this extra
jitter correction, consistent with its three similar intervals.

In SR, motion preparation took 0.027–0.030 ms, sharpening 0.090–0.093 ms, HUD
composition 0.130–0.131 ms, and three instrumented copies 0.071–0.075 ms per
frame. Together those stages cost roughly 0.3 ms. There was exactly one NGX
attempt and one success per measured frame, with no repeated attempts, rejected
GPU frames, or missing spans. These measurements rule out duplicate evaluation
in this run and do not support treating HUD/copies as the main GPU bottleneck.

An earlier native attempt produced one valid interval (62.3 FPS, 16.043 ms,
2.299 ms NGX) before focus loss cancelled the remainder; the table uses the later
complete native run. The selected SR preset was restored afterward.

`tools/preset.py` now requests preset changes directly through a development
command file. Both native and SR transitions were verified in game, including
ReShade config persistence and the settled render-size acknowledgement. It uses
the normal resize path and requires no menu interaction or screenshot capture.
The preset command itself is development-only; rendering optimizations described
below are also compiled into the single-file build.

A same-scene add-on-off baseline remains necessary to attribute total overhead
beyond the instrumented stages. The current results establish a substantial SR
gain over DLAA and the measured stage costs, not that every possible integration
cost has been eliminated.

## Implemented optimization and picture improvements

The new runtime path is compiled into both the hot core and the single-file
build. Native DLAA retains the original camera jitter. The default DLSS model,
sharpness 0.5 and render scales were retained throughout the comparisons.

1. Restrict shadow/depth inspection to SRV slots actually declared by each known
   shader. Bound but unused depth textures previously caused unnecessary work.
   This change alone reduced dispatches but did not show a reliable FPS gain.
2. Correct checked camera constants during upload, through supported ReShade
   map/unmap callbacks. Corrected lighting inverse matrices avoid full-frame depth
   correction for three known shaders. Other consumers retain slope-based depth
   correction. Match both resource and frame before skipping work. A GPU matrix
   copy/compute prototype reduced dispatches but did not improve FPS and was discarded.
3. Replace the correlated native-two-position plus positive-half-pixel viewport
   sampling with full 2D Halton projection jitter. Projection and inverse matrices
   agree, preserve the native mean centre, and keep the viewport fixed.
   Performance uses 32 phases. Compensate the game's temporal matrix to preserve
   its motion-blur input, then remove remaining jitter from reconstructed motion
   before giving it to DLSS. Native DLAA keeps its existing path.
4. Advance the upload clock at the game swapchain's API Present, covering early
   deferred recording. Immediate draws publish only a monotonic maximum. Uploaded
   native jitter supplies the projection path without delayed readback.
   `g_frame` is thread-local; temporal freshness is atomic. This addresses specific
   races, not every renderer lifetime concern.
5. Remove the absolute exposure >1000 failure threshold. A normal rainy-night
   image was observed around 70000, and the old threshold falsely triggered
   recovery resizes. Nonfinite/nonpositive values and large jumps relative to a
   recent healthy value still trigger recovery shortly after switching.

### Controlled FPS results

Same position and settings, original / optimized / original, correction enabled
throughout. Three seconds warmup and six seconds measured per interval. Weather
and lighting change over time, so compare within a row, not across rows.

| Test | Original FPS | Optimized FPS | Original repeat FPS | Correction dispatches/frame |
|---|---:|---:|---:|---|
| Inverse upload correction | 107.8 | 112.2 | 106.0 | 15 → 1 |
| Inverse upload, repeated | 105.2 | 111.5 | 107.0 | 15 → 1 |
| Full projection sequence | 77.7 | 81.7 | 75.3 | about 17 → 2 |
| Shared production rendering code | 101.2 | 107.0 | 102.7 | about 15 → 1 |
| Final core, full projection | 77.5 | 79.2 | 75.3 | about 16 → 2 |
| Native DLAA regression check | 54.0 | 54.3 | 54.7 | 0 throughout |

SR gains about 4–7% against the average of surrounding baselines; native is within
baseline drift. In the first full-projection row, NGX times were 3.041 / 3.035 /
3.052 ms: the gain came from integration work, not a different DLSS model.
All these complete comparisons had one NGX attempt and success per measured
frame, no repeated attempts, and no rejected GPU queries or missing spans.

One native test immediately following captures had a long hitch in its first
interval (16.9 FPS, versus 83.0 and 79.0 afterward). It was excluded from the
controlled comparison and replaced by the complete native row above. The cause
of that isolated wall-time stall was not established. Capture readback and disk
writes must be kept separate from FPS measurement.

### Matched DLAA / Performance captures

New `run_picture` captures both modes after game effects and before HUD blending.
The old `run_variants` comparison captured native DLSS output before later game
effects and SR output afterward, so it was unsuitable for precise final-image
comparison. New captures cover 16 or 32 consecutive frames after 128 settling
frames, including camera pans with successful mouse input automatically reversed.
Camera pose metadata records the actual movement. No character movement was used.

Static-detail analysis uses locally aligned high-detail background tiles, with
gain/offset normalization to reduce lighting drift. RMSE is in 8-bit luma units;
correlation compares high-frequency detail. These are scene-specific diagnostics,
not perceptual-quality percentages or proof of DLAA parity. The table uses the
first matched frame of each sequence; temporal behavior is assessed separately.

| Capture pair | Original RMSE | Improved RMSE | Original detail correlation | Improved correlation |
|---|---:|---:|---:|---:|
| q02, inverse-only → full projection | 9.359 | 8.041 | 0.887 | 0.914 |
| q03, original → full projection | 8.371 | 6.778 | 0.847 | 0.908 |
| q04, original → full projection, native reference captured first | 4.050 | 3.994 | 0.829 | 0.861 |

The first two comparisons show about 14% and 19% lower normalized image error;
the lighter q04 scene shows a smaller RMSE change but better detail agreement.
Rooftops, brickwork and chimney edges look closer to DLAA in inspected crops.
The integrated q05 capture also reconstructs cleanly against its native reference
(RMSE 2.318, detail correlation 0.868); lighting changed, so do not compare that
number directly with earlier batches.

For q04, all adjacent frame pairs were compared on aligned background tiles,
rather than drawing a flicker conclusion from one selected pair:

| Sequence | Median per-pair aligned error | 90th-percentile tile error | Camera rotation |
|---|---:|---:|---:|
| Native DLAA, still | 0.497 | 0.721 | effectively still |
| Original Performance, still | 0.621 | 0.876 | effectively still |
| Improved Performance, still | 0.600 | 0.974 | effectively still |
| Original Performance, pan | 0.968 | 1.501 | 0.441° |
| Improved Performance, pan | 0.872 | 1.412 | 0.436° |

The pan is more stable at closely matched movement; the still sequence's tail
error is slightly worse, so this does not establish a universal flicker reduction.
Native pans were faster and are not used to claim a numeric temporal advantage
over DLAA. Weather, smoke and idle camera sway also limit precision. All 32 frames
in each of q04 original/new/native and q05 new/native had zero fully black border
pixels in the outer four rows/columns. This rules out the previous black edge
failure in these captures, not in every possible scene.

### Validation and remaining scope

- Development and single-file builds pass. All six embedded HLSL sources compile.
- `tools/check_camera_math.py` compiles the actual pure helpers and checks 160
  synthetic camera cases against independent projection/inverse/temporal matrix
  identities at all five preset sizes, including the independent AO ray transform.
  Unrelated buffer data stays bit-identical.
- Profiling query lifecycle checks cover completion, disjoint rejection, bounded
  pending queries, cancellation/restoration, and hot-swap cleanup.
- Preset changes, persistence, hot swaps, still captures and automatically reversed
  pans were exercised live. No game restart or loader change was required.
- Starting a fresh core directly in native DLAA exposed a development capture
  check that depended on screen dimensions learned only by the SR stretch pass.
  The capture now uses native output dimensions until those are known. A fresh
  native capture and subsequent Performance capture both completed; full projection
  activated automatically without a camera-mode command. This fix is development-only.
- A private diagnostic host hot-loaded the core compiled with `ACS_SINGLE` and
  no development code. It exercised production callback initialization; after ten
  seconds warmup it held 78.50 / 79.00 / 78.83 FPS over three six-second intervals.
  A full-screen capture confirmed a rendered scene, HUD and no edge bands.
  This is a production-core smoke test using the existing development loader,
  not a fresh launch of the complete single-file add-on.
- The single-file artifact is scanned for ASCII and UTF-16 development trigger,
  profiling and capture markers; they are absent. The live game returns to the
  latest development core, Performance, projection jitter on, default model.

Character animation can still ghost: true per-object/skinned motion remains
unimplemented, as described earlier. No Watch Dogs-equivalent quality guarantee
is claimed. Tests cover this PC, exe build, SDR 1440p output and the rooftop scene
under changing lighting. A fresh single-file launch, wider gameplay, cutscenes,
other graphics configurations and HDR have not been newly validated.

## Follow-up: HUD, distant shadows and water with extra jitter

The user confirmed that extra jitter caused HUD shaking and later confirmed the
HUD fix. HUD draws were reading the same corrected camera constants as geometry.
The core now preserves each checked camera upload before correction, maintains a
private copy for HUD VS/PS slot 2, and restores bindings only while our override
is still bound. This avoids overwriting a newer game binding. Stationary text
previously moved about 2.5–2.8 output pixels in the Ultra Performance diagnostic.
After correction, a 32-frame text capture had zero measured movement. A final
Performance capture with the shadow/water changes also had exactly zero pixel
RMSE across the static HUD prompt in all 32 frames; the minimap remains animated.

Two auxiliary reconstruction paths did not use the corrected scene inverse
matrix. The recognized multi-cascade sun pass (`a078f0e9`) gets a private
fullscreen vertex shader that shifts its view-ray interpolant while preserving
screen position and depth UVs. The unhandled single-cascade branch retains the
previous depth fallback. The HBAO+ normal/occlusion passes (`402f8341`, `0bfdaf18`)
get a private copy of their UV-to-view constants with the corresponding bias
correction. Both corrections are scoped to validated layouts and render size;
the actual native mean pixel center is included. Live logs confirmed four sun
cascades and AO alignment at 1280×720. Matched shadow measurements were mixed:
one median pair error fell from 0.599 to 0.578, while temporal standard deviation
rose from 0.639 to 0.670. This supports neither a universal flicker reduction nor
a claim that distant shadows are fully fixed.

The user's water F11 capture completed in Performance with full jitter and no
history resets. Its water pixels were not incorrectly marked as moving objects;
static camera motion was also near zero. Material captures showed very sharp
specular lobes and varying packed normals on the water. A new compute pass before
the recognized lighting shader (`7294c633`) applies a capped normal-variance
roughness floor to the glossy white-specular encoding used by that water.
This changes only the specular exponent channel: it preserves normals, material
IDs and all other specular channels. The max-based floor does not accumulate
roughness when the same lighting pass repeats. The implementation checks input
view types, formats, sizes, mip level and sample counts before dispatching.
It runs only with full extra projection jitter active; native DLAA bypasses it.
Other glossy surfaces sharing this material encoding may also have broader
highlights. This is a quality tradeoff, not a water-exclusive material detector.

An off/on/off-repeat batch captured 32 consecutive frames per interval, with full
jitter, matching upload/draw/evaluation frame IDs and no resets. In two 256-pixel
water crops, adjacent-frame luma RMSE changed as follows:

| Crop | Off | Filter on | Off repeat |
|---|---:|---:|---:|
| Water A | 1.871 | 1.614 | 1.770 |
| Water B | 1.920 | 1.691 | 1.878 |
| Water C | 1.944 | 1.832 | 1.604 |

The first two crops improve by about 10–11% against the average of surrounding
baselines; the third does not. Jitter-correlated variation was not consistently
lower. Animated waves, changing light and idle camera sway limit the comparison;
water shimmer remains a known issue. Before/after GPU material captures verified
that 254381 pixels changed only in the exponent channel, with no change outside
the selected material/gloss range, no changes to other channels, and no increase
in gloss. Flat or sufficiently rough surfaces retain their original exponent.

The filter measured 0.059 GPU ms/frame at 1280×720, once per frame, in a valid
563-frame interval. The surrounding FPS comparison lost foreground focus in its
last interval, canceled and restored settings correctly; it is not used as a new
complete FPS result. Capture batches ran in the background and likewise establish
no foreground FPS claim. Final native DLAA (8 frames) and Performance (32 frames)
captures completed without history resets and with matching frame IDs.

Reducing jitter strength, canceling the SR mip bias, and leaving forward camera
matrices on the native sequence did not give consistent repeatable improvements;
those changes are not defaults. Full jitter strength 1, the usual SR mip bias and
DLSS model 0 remain. An investigated SSR-specific constant correction was not
observed on the active path and was removed. No temporal water blur or additional
motion estimator was added.

Both builds and all six embedded shaders pass; the shader checker now returns a
failure exit code when compilation fails. Projection, inverse, temporal-motion
and AO math checks pass on 160 synthetic cases. The private profiling lifecycle
check also passes with the new specular timing stage. The release artifact has
no development command/capture markers in ASCII or UTF-16. No loader changes or
game restart were needed. A second private-host smoke test loaded the production
core without development code, rendered through 28 seconds of measurement after
warmup, and produced a complete 2560×1440 scene/HUD screenshot. Its uncontrolled
FPS is not used as a comparative result. The latest development core was restored
and its deployed hash verified, with Performance, full jitter and model 0 active.
A fresh launch of the complete single-file add-on remains untested. These are
local development changes, not a publication.

## December 1: menu transitions and map crash

Claude's November 29 menu work separated sharp HUD/menu rendering from the
map's native-resolution fallback. The later title/loading change broadened the
fallback to FXAA frames without the recognized temporal pass. Absence of that
pass does not identify a particular menu or cinematic. The user reports slow
automatic native transitions and native rendering during cutscenes.

The two-step resize had a starvation bug: intermediate-target readiness used
dimensions learned only at the temporal pass and also required that pass to be
fresh. Non-temporal screens could never start the 75-frame/2.5-second settle
interval and reached the 12-second timeout. The core now observes actual FXAA
input dimensions, checking freshness and both dimensions. It preserves the
lighting settle interval and does not let transitional TAA frames overwrite a
pending native transition. The user reports that the pause menu now seems fine.

The user then reproduced a crash by opening and closing the map repeatedly.
Windows recorded an access violation in D3D11's shader-resource binding hazard
check. The preserved dump's stack runs through ReShade and the game's binding
call; it does not establish which component first invalidated the resource.
The last add-on log entry confirms an intermediate 1280×720 target on a
non-temporal frame during a native fallback transition.

Two relevant state hazards were corrected: render-dimension writes were
performed inside draw callbacks, and depth restoration rebound an old view even
after the game explicitly cleared the slot. Resolution requests now commit at
the primary swapchain's Present; pending requests keep ownership until then.
Depth restoration only replaces its own still-bound view, preserving explicit
unbinds and newer game bindings. A saved preset also waits for a real first
temporal pass instead of treating frame zero's default timestamp as valid.
These are candidate crash corrections, not proof that the reported crash is fixed.

Private harnesses compile the actual request/switch/apply and depth-restoration
functions. They pass queued-write isolation, Present commits, no-TAA target
readiness, unchanged 2.5-second/75-frame gates, stale/mismatched rejection,
pending-switch ownership, explicit-unbind/newer-binding preservation, context
ownership and reference balance. The candidate builds and has been installed;
repeated live map-toggle stability still needs verification.

Development `run_scene_state` captures ReShade's composed screen independently
of NGX, records temporal/FXAA/evaluation frame IDs and dimensions, and enables a
bounded 15-second classification trace. It was exercised on gameplay. A native
screen without an evaluation is a fallback, not DLAA. This change does not add
a cinematic temporal hook or recover per-object motion. Continuous SR through
the reported cutscenes remains unverified.

The existing exposure recovery is still a resize workaround. The adaptation
pass maintains history beyond the final 1×1 texture and has an adaptation-reset
flag. Resetting that history through the pass's own controls is a candidate
alternative; it has not been implemented or verified. Missing ambient lighting
after a resize is a separate observed failure and must not be declared fixed
by an exposure-only correction.

### Work completed with the game closed

The saved train-station cutscene shows that the recognized temporal and motion
passes stop. The last motion-pass camera/depth are stale. Its FXAA inputs still
contain fresh current-camera and previous-projection constants, plus linear
view depth. A new perspective-scene resolve validates those constant uploads and
depth dimensions, converts linear depth to reversed device depth, and supplies
the existing DLSS path without pretending a motion texture from gameplay is
current. It does not interpret linear-depth alpha as a moving-object mask.
Recognized cinematic resolves prevent the menu heuristic from forcing native
resolution. Extra jitter accounts for the cinematic camera's zero native jitter;
large camera/FOV changes reset history. This route requires prior gameplay
initialization and fresh supported inputs; unsupported scenes retain fallback.
It builds but has not been played in-game yet.

Offline projection checks on 4096 samples from each of two cutscene captures
reconstructed their linear depths with maximum relative errors below 0.000009.
The compute shaders compile. These checks do not prove cinematic image quality
or transitions in the running game.

The exposure-reset experiment now has two isolated WARP GPU proofs. Its copying
shader changes only the adaptation flag in both 544- and 576-byte constant
buffers, preserving the original buffer. The actual captured adaptation shader
was also run privately with controlled luminance and poisoned exposure/velocity
history: normal adaptation retained NaNs, while its reset branch recovered
exposure 0.2 and zero velocity. No game shader bytecode or disassembly is published.
The development build now tries this history reset before another recovery
resize, with a two-second observation interval. The single-file release retains
the earlier recovery until live validation. This does not establish that NaN
history caused every reported dark/white picture, or fix missing ambient lighting.

The suit capture was Ultra Performance at 853×480. Its character mask covers the
coat and tails. A read-only scan of cached shader metadata found previous camera
and shadow transforms but no previous bone/skinning/position fields. That is not
proof no such data exists elsewhere. No new per-object vectors or speculative
replacement motion estimator were added; cloth ghosting remains unresolved.

### December 1 live exposure follow-up and animation-data lead

The user reports a remaining brightness failure after Performance to DLAA, and
confirms that cutscenes now work in their test. That confirmation establishes
their tested cinematic path, not every cutscene or transition.

The running log exposed a defect in the recovery detector: it froze exposure
at 0.971652, then interpreted finite readings around 0.16 during gameplay as
failure and repeatedly resized. Conversely, moderate finite changes did not
trigger the reset experiment. A ratio to an earlier scene cannot establish
corruption; a changed camera or lighting legitimately changes exposure.

Removed the ratio-based resize trigger. Nonfinite/nonpositive values retain
the bounded fallback. In the development candidate, each committed resolution
supersedes the previous pending reset. One history reset is scheduled after
fresh matching FXAA dimensions, a 500 ms settle and completion of intermediate
resize steps. It uses the game's own luminance target rather than preserving
or forcing the old exposure value. Source-derived checks reject early, stale,
future and mismatched observations, consumed requests and superseded targets.
Both builds and all eight embedded shaders pass.

The core was swapped live without replacing the loader. During user-driven
native/SR transitions the log confirmed exactly one scheduled pulse for each
final size. At frame 81490, the 2560x1440 transition produced exposure equal
to target 0.100511 and velocity zero. At frame 81700, the 1280x720 transition
produced exposure equal to target 0.0654947 and velocity zero. Subsequent samples
show normal adaptation resuming. `run_exposure_probe` adds bounded nonblocking
readback of the recognized persistent 36-byte history buffer; captures and logs
are private under `acs-audit/exposure-switch-20261201`. These observations prove
the reset branch executes on the running game, not that the user's visual
failure or separate missing-ambient-light problem is resolved. The automatic
post-transition reset remains development-only pending visual confirmation.

A separate scan for current animation metadata found bone/cloth-related names
in 937 cached shaders (16 compute, 920 vertex, one pixel). The compute candidates
include bone matrices, skinned vertex output, cloth data and an offset named
`m_FirstPreviousVertexOffset`. These are leads for a custom motion producer,
not an existing motion-vector buffer. None of the 16 candidate compute hashes
appears in the saved dispatch capture logs. Need a focused live character-draw
capture to associate inputs/outputs with the visible suit, validate stable
mesh/vertex identities, and determine whether cloth history is a previous render
frame or a simulation substep. Previous positions can be retained on the GPU if
the engine data is insufficient. A custom geometry pass needs measured GPU,
memory and CPU overhead; no FPS cost or completed ghosting fix is established.

### December 1: geometry-derived character motion prototype

The user authorized implementing character vectors and tested Ultra Performance.
The development loader now caches original vertex/compute shader bytecode and
forwards it through the optional `core_shader` export, replaying the cache after
a core swap. The user closed ACS for installation of this loader, then returned
to gameplay. Existing shader objects cannot provide their original bytecode
through the supported D3D11 shader-object interface; newly creating the same
shader did not return the existing shader identity on this PC. Live captures
after the restart confirmed vertex hashes survive later core swaps.

Draw inventory initially missed the GPU-driven, vertex-pulling path because its
input buffer has a four-byte stride. The actual character draws were identified
with the shader cache, indirect argument snapshots, resource metadata and GPU
stream output. Replaying the original VS preserves its skinning, morphing and
cloth deformation. Captured torso/coat and lower-cloth silhouettes establish
that the inputs include the visible suit, not only the head.

The prototype retains two frames of final clip-space vertex positions on the GPU
and rasterizes motion for recognized cloth/equipment/skin shader families. It
checks topology, consecutive frames, render size, camera resets and world-space
displacement. FirstInstance and InstanceID were observed to change with the
frame's compacted draw list and are not persistent identity. CPU-deformed cloth
uses three rotating vertex buffers; source-derived checks verify cycle warmup,
reference retention and invalidation on a fourth buffer. The original viewport
depth range, rasterizer and scissors are preserved for the motion draw.

Strict scene-depth equality rejected most skin fragments despite valid geometry
history. Capture-only GPU counters isolated this rejection from topology,
previous projection and world-motion failures. The final candidate requires the
game's moving-pixel mask, limits the candidate's scene-depth separation to 0.02
world units, and uses a private depth target to select the smallest separation
when candidates overlap. The original scene depth is never modified. Jitter is
removed from the displacement. A private merge overrides only valid pixels.
There is no optical-flow estimate or animation-frame interpolation.

Private WARP proofs exercise streamed animation and DrawAuto, translation,
jitter cancellation, frame-local index changes, topology rejection, previous-W
validity, world-distance rejection, moving-mask exclusion, bounded depth
tolerance and nearest-surface selection in both draw orders. Both builds and all
embedded shaders compile. Production still excludes the prototype and its
diagnostic commands; it has not been promoted into the single-file release.

The user confirmed reduced ghosting with the initial prototype and then reported
residual arm ghosting. Added equipment and skin families expanded live coverage.
The final saved capture has 28424 valid vector pixels, with 28393 of the marked
30035-pixel character component covered (94.53%). There are zero changes outside
the valid vector mask and zero overrides outside pixels marked moving. A mask
percentage is a view-specific diagnostic, not proof of temporal quality or all
outfits. Face/upper-arm gaps and some ghosting remain possible. NPC/crowd identity,
other outfits, LODs, cutscene object motion and other GPUs require more testing.

A foreground stationary off/on/off comparison used three-second warmup and
six-second measurement intervals. The initial narrower version measured
103.0 / 101.5 / 104.7 FPS, about 2% cost. The expanded version measured
102.0 / 98.8 / 103.7 FPS (9.804 / 10.118 / 9.646 ms), about 4% versus the mean
baseline and approximately 0.39 ms/frame. All three expanded intervals have
valid GPU samples with no rejected/missing spans and one NGX evaluation/frame.
The timed immediate motion-input stage increased from 0.015-0.016 to 0.079 GPU
ms/frame; this excludes the extra VS work on deferred contexts, which the full
FPS comparison includes. An earlier attempt correctly canceled on focus loss
and is not a performance result. Settings were restored with the prototype on.

The new remembered Character motion vectors (experimental) checkbox is below
Sharpness and above Enable hotkeys. It gates capture and resolve through the
optional `core_set_character_motion` export without a Host-layout change.
The menu's loader update was installed after the user closed the game.
The hidden installer stages a hashed loader/core pair, backs up the installed
files and settings, waits while ACS runs and installs without relaunching it.
Its private status is `character-motion-20261201/menu-update/status.json`;
the recorded state at 19:56:22 on December 1 is installed (watcher 37996).
Both installed files match the staged SHA-256 hashes. The overlay checkbox
itself still needs an in-game check after the next launch.
Private captures, mask proofs, GPU harnesses and logs are under
`acs-audit/character-motion-20261201`; no raw game shaders are added to the repo.

### Upper-arm follow-up

The user reported improved animation but supplied a crop with residual upper-arm
smearing. A development capture now includes both retained position streams,
camera constants and scene depth, only when explicitly triggered. This supports
private offline surface comparisons without adding normal-frame readbacks.

A four-frame draw inventory proves that separate command lists reuse the same
indirect-argument buffer and offset with the same VS/VB/IB: a 4161-index draw
and the 38085-index main coat draw collided. The previous once-per-frame key
could capture one and silently omit the other. VS b9 resource identity was
tested as a distinction, but it rotates every frame, yielded no adjacent-frame
histories, and was reverted immediately.

The replacement retains up to four occurrences of each batch. Resolve tries
previous occurrences within that batch, checks the first four topology arguments
on the GPU, and preserves the existing world-displacement and surface tests.
Recording order therefore need not identify the mesh. This still does not solve
identity for multiple actors with identical topology. Inactive histories can
make room under the existing 24-entry limit; current and previous-frame entries
are preserved. Private GPU tests pass mismatching/matching candidates in both
orders, alongside the previous 12 motion/depth/mask cases.

The post-change capture contains the previously omitted coat draw, with 21213
of 22826 marked subject pixels covered (92.93%) in a different pose/view. This
is not a direct percentage comparison with the earlier capture. Offline replay
finds that 1334 of the remaining 1613 pixels have a candidate farther than the
0.02-world-unit surface bound, and 279 have no candidate. The gap includes the
upper arm. Broadening the bound would allow motion from a different layer; no
such visual-quality claim or tolerance increase was made. Remaining depth-mesh
differences need further identification. No foreground FPS retest of this last
draw-slot change was obtained; the earlier approximately 4% result describes
the preceding expanded prototype.

### Loading room, moving carriage and cutscene reports

The saved loading-room F11 capture at 21:08 has 12 consecutive successful
Performance frames (1280x720 to 2560x1440), model K, full extra jitter, no history
resets, finite converted depth and finite motion. It uses the supported cinematic
route and has no gameplay moving mask. Its camera-only motion is near zero.
The scene is visibly fogged/soft in the DLSS input too. There is no matched native
reference establishing a separate blur regression; the user subsequently was
unsure whether this loading scene was blurry. The current character-vector
resolve remains disabled on the cinematic route, which is an important limitation
for animated subjects there, not a proven explanation of the later unseen scene.

The 21:11 carriage capture is preserved separately before later captures can
overwrite the numbered files. Its body, wheels and horse are marked moving, but
the supplied motion follows camera reprojection only. A projective camera-motion
fit using static pixels predicts their vectors with median errors about
0.0025-0.003 render pixels, while the character's coat differs substantially.
An independent adjacent-input optical-flow check finds the carriage's horizontal
motion differs by roughly three render pixels/frame after accounting for the
background/jitter residual. That image estimate is approximate, but agrees with
the missing object-motion mechanism. The visible wheel trails therefore cannot
be declared fixed by enabling character vectors: carriage rigid motion, wheel
rotation and horse animation are not covered by the current producer.

The user reports no noticeable FPS degradation while enabling character vectors.
This subjective play feedback supplements, and does not invalidate, the earlier
controlled cost measurement. The loader already defaults CharacterMotion to
true, and the saved ReShade setting was verified as CharacterMotion=1. The README
now states that default explicitly; no forced re-enabling overrides user choice.

A later reported blurry cutscene was not captured in time. Automatic screen and
picture requests landed in subsequent factory gameplay, so they do not classify
the missed scene. The installation contains Bink .bk2 video assets as well as
the observed real-time cinematic route; a scene's pre-rendered status must not
be inferred from blur or unresponsive overlay changes alone. The add-on itself
disables only Quality during a pending resolution transition. Other controls
remaining visually ineffective is not yet a diagnosed UI-input failure.

Development picture capture incorrectly required a fresh gameplay temporal pass
even when the supported cinematic resolve was current. It now accepts either
fresh route. Added file triggers run_capture (F11-equivalent input/output capture)
and run_cinematic_capture (wait for the supported cinematic route). Each captured
frame logs whether that route is active. The generic trigger completed in-game;
the next cinematic-only request is armed, with cinematic-specific behavior still
awaiting a fresh scene. Neither trigger is a keyboard shortcut or part of the
single-file release. No rendering-quality change was made on the strength of the
missed cutscene. Private captures are under acs-audit/loading-blur-20261201,
cart-ghosting-20261201 and cutscene-blur-20261201.

At 21:21 the user replayed the mission and reported that the scene was playing.
The cinematic-only trigger had captured the loading room first. A separate
run_scene_state screenshot at tick 18509859 did catch the conversation with
Jacob about Rupert Ferris. Its live classification samples repeatedly show
52 draws/frame, no recognized FXAA, no temporal pass and no DLSS evaluation.
Thus the displayed picture is not this add-on's DLSS output. This is consistent
with pre-rendered playback, but the specific movie asset has not been matched.
The local candidate SQ01_EnterAssassins.bk2 has 1600x900, 30 fps metadata and a
102.37-second duration; that metadata alone does not establish an active-file
match. Do not claim that changing DLSS Performance or character vectors can
improve this playback path. The source of any scaling softness still needs the
actual video/input path if further enhancement is requested. Screenshot, trace
and distinction from the loading-room DLSS capture are preserved privately under
acs-audit/cutscene-live-20261201-212210.

### Native-size fallback for the separate playback path

The user explicitly requested 100% render size during this playback even when
gameplay uses Performance. The old fallback required FXAA or more than 1500
draws, so the recorded 52-draw path never entered it. watch_map now debounces
all unsupported paths for ten completed frames. A fresh gameplay temporal pass
or supported cinematic resolve still counts as a rendered scene, preserving
continuous SR for those in-engine cinematics.

For low-draw playback without FXAA, native size is queued directly and committed
at Present. There are no FXAA intermediate targets to observe, so using the
usual intermediate rebuild here could leave the game at half size until the
12-second timeout. Restoration retains the normal scene-switch procedure,
including the half-size lighting settle where required. The saved Quality
setting is unchanged. Existing map/menu scene switches retain their normal path.
Development entry logs include a bounded five-second classification trace.

A private harness compiles the actual request/commit/switch/watch/apply source
and passes eleven cases: Performance/Quality/Ultra playback entry and restore,
short-gap rejection, supported cinematic exclusion, already-native and disabled
states, pending-switch ownership, menu behavior, restoration into a supported
cinematic and five repeated video/gameplay cycles. Writes remain queued until
Present. Both development and release build. The new core was hot-loaded while
the user stayed in gameplay; actual playback entry, resulting image quality and
live restoration still need the next replay. Evidence is under
acs-audit/native-playback-20261201.

### Three requested follow-ups: loading room, carriage and facial vectors

Claude's saved November 29 dump of loading-room frame 9512 contains three
immediate lighting shaders together: fdf6a09f, 75b266d7 and 580b5b09. They are
absent from the six preserved city probe captures. A conservative classifier
now requires that full same-frame signature and no native temporal pass, and
opts the room out of the cinematic-SR exemption in the native fallback. The
normal ten-frame debounce, Present commit and preset restoration remain. The
source-derived transition harness now passes thirteen cases, including full
loading signature entry/restore and partial-signature exclusion. Live loading
identification and the final picture still await a new room capture.

A current face-focused inventory identifies NPC skin VS fc0c0beb with the known
skin PS hashes. That VS is now accepted by the development geometry producer,
under its existing topology, moving-mask, world-distance and depth safeguards.
The player head's VS 87b7d6f7 already includes facial-deformation sampling in its
original final positions. Its remaining coverage gap must not be attributed
solely to a missing head shader: private replay of capture 19424250 finds
71507 of 74208 subject pixels covered, with face/neck gaps dominated by failed
surface-depth matches. A subpixel registration search did not explain away
those larger differences. No depth tolerance was broadened.

The original geometry DSV and the motion-pass readable depth can differ when
sampled later; a first diagnostic immediately after a core swap had no valid
histories, so it is not proof of the face's cause. Added an early, capture-only
geometry-depth snapshot to compare the correct render stage with retained final
positions. The raw texture writer now handles eight-byte R32G8X24 depth formats.
These are diagnostic changes, not a completed player-face ghosting fix.

The user requested manual F11 timing. Their 21:43:59 carriage capture is saved
under three-fixes-20261201/f11-214418; it predates the extended collector and
contains normal images/depth/vectors, not the carriage draw inventory needed
to select its rendering families. F11 now additionally arms four-frame stage
counts and G-buffer draw/position capture (excluding the two dominant static
world VS families from position replay), plus active gameplay character-motion
diagnostics. The existing diagnostic limits remain. No further image/draw
capture was triggered automatically after that preference. Carriage support
has not yet been changed, and the next user F11 is required for its live geometry.

Development and release builds pass, all embedded HLSL compiles, and production
excludes the new capture/prototype strings. The current dev core is hot-loaded;
the loading fallback is in both builds while the motion prototype remains dev
only. Current evidence and pending work are recorded privately under
acs-audit/three-fixes-20261201/work-state.json. No ACS release was published.

### Later December 1: cart/head coverage and stationary rigid guard

The extended user capture at 22:03 contains rigid vehicle geometry under VS
66cdc958 and horse geometry under VS 6ac9b637 / PS 4c079658. In that capture,
depth-stencil values 0x40 and 0x42 exactly agree with the moving-pixel marks;
static stencil-zero pixels do not, apart from edge mismatch. A same-frame
ReShade stencil-reference cache therefore gates the otherwise shared world
shader. Live metadata confirms stencil 0x40 and a fresh cache match. Characters
retain the known-material gate because secondary skin draws use stencil zero.
The budgets are now 32 character and 40 vehicle histories, with bounded
multi-instance support for vehicles. A newly identified 91308-vertex hair draw
under VS 6ce3b66e needs a 131072-vertex buffer; other histories retain 65536.
Additional skin, eye and head paths are included. These remain development
candidates, without a new combined FPS comparison or universal face coverage.

The frozen geometry depth and motion-pass depth in the 22:03 capture match
within 1.9e-9, so stale readable depth does not explain that frame's head gap.
The existing 0.02-metre surface bound was retained.

The user's stationary-cart capture at 22:29 is preserved separately. Within the
cart rectangle, 681 overridden pixels reconstruct only 0.000041-0.000214 metres
of world movement; their vector difference from camera motion is small. This
is evidence of numerical drift, not proof that it explains all reported visual
instability. Rigid VS 66cdc958 now rejects movement at or below 0.001 metres per
frame, leaving existing camera vectors intact. All 681 sampled cart overrides
would be rejected. Characters and horses retain their previous lower-motion
behavior. Twenty-eight WARP checks pass, including stationary rigid geometry,
sub-threshold drift, actual rigid movement and a moving camera over a static
object. The visible improvement remains unconfirmed.

Separate saved CharacterMotion and VehicleMotion controls are prepared below
Sharpness, above Enable hotkeys. At the user's later request, a missing vehicle
key now defaults off independently of the former combined preference. Until a
new loader explicitly forwards VehicleMotion, the
old checkbox still gates both groups; a core hot swap must preserve that contract.

### Live cinematic quality policy and optional video VSR prototype

The user's 22:35 live-rendered cinematic capture uses the supported cinematic
route and successfully evaluates DLSS at 853x480 to 2560x1440. It is not a video
and DLSS is not disabled. The image is soft and actors trail; this route still
uses camera-only vectors, bypassing gameplay object-vector overrides. A private
background-feature jitter fit is inconclusive, so no claimed jitter root cause
or compensation change follows from it. The user also reports poor cinematic
quality at Performance, and explicitly chose native DLAA for live cutscenes.
The completed-frame policy now requests 100% while retaining the cinematic DLSS
resolve, then restores the saved SR size only when regular gameplay TAA returns.
The existing debounce, Present-only writes and lighting settle are preserved.
Sixteen transition cases pass, covering native cinematic entry/restoration,
Ultra Performance, short interruptions and loading/cinematic transitions. The
policy core was confirmed hot-loaded at 22:45; live visual validation is pending.
Loading-room fallback was separately confirmed working by the user.

For encoded video, NVIDIA's official RTX Video SDK 1.1 package was downloaded
from its NGC catalog and its published SHA-256 verified. An isolated D3D11 test
confirmed VSR and DLSS features coexist using the current NGX library. The
development implementation shares device/init ownership but allocates separate
VSR parameters and releases VSR before NGX shutdown. Only recognized Bink PS
6fc3dae7 direct triangle/quad draws with checked planar inputs, full viewport,
single render target and no extra stages/UAVs are accepted. It replays the
game's original conversion at video size, preserving its UV crop and alpha;
VSR enhances RGB and composition retains the original alpha before later UI.
Unsupported states and SDK failures leave the original draw in charge.

Synthetic 1600x900 YUV to 2560x1440 GPU tests pass for actual VSR output, original
half-alpha blending, render-state restoration, missing-plane/partial-viewport
rejection and SDK-failure fallback. All four quality levels pass. Under concurrent
game load the complete synthetic conversion/VSR/composition measured about
7.2 ms Low, 8.8 ms Medium, 20-27 ms High and 29.7 ms Ultra. These are isolated
fixture command timings under contention, not in-game playback FPS measurements.
The user subsequently requested VSR on by default, with Medium selected, and
vehicle vectors off by default. The optional SDK build and
new loader controls are prepared; actual Bink playback compatibility, quality
and frame pacing remain unverified. F11 video diagnostics accept a fresh press
during video playback only and respect disabled hotkeys. SDK headers, DLLs and
all game shader artifacts remain outside git. No release was published.

### December 1 late video validation and native DLAA for encoded cutscenes

The first installed VSR candidate silently bypassed actual Bink playback. Live
metadata identified three assumptions absent from the synthetic fixture: 15
retained viewport entries, a single-slice Texture2DArray render-target view, and
a 4x4 BGRA placeholder alpha texture. The route now accepts these observed
cases while preserving all viewport entries, the selected layer and original
video alpha. A GPU fixture using a nonzero layer of a two-layer target, all 15
viewports and BGRA alpha passes rendering/state/fade and invalid-input checks.
The live log subsequently confirms VSR 1600x900 to 2560x1440 at the user's Ultra
selection, and the user explicitly reports that the image now looks better.
Initial playback targets can remain at 1280x720 until native fallback completes;
this is not evidence that the final video target stays small.

The user then explicitly requested native DLAA for pre-rendered cutscenes,
including when VSR is disabled, without further NR integration work. The video
path now runs optional VSR followed by a separate same-input/output-size DLAA
feature before composition/UI. With VSR off or unavailable, the original Bink
conversion renders directly at target size before DLAA. The video feature has
separate NGX parameters, color output and neutral inputs; it never reuses or
advances gameplay history. Encoded video provides no engine depth, animation
motion or jitter, so it uses flat depth, zero motion/jitter and reset=1 on every
evaluation, with fixed unit exposure. This supplies a real DLSS evaluation call,
not real 3D buffers; no NR plug-in compatibility has been established. VSR
evaluation failure retries through the DLAA-only path, while DLAA failure retains
the available video image. Shutdown releases both features before shared NGX.

GPU integration tests pass with VSR on and off, confirm successful native
2560x1440 DLAA evaluation and reset/zero jitter, preserve half-alpha fades and
the selected target/viewport state, and exercise unavailable-VSR fallback. Live
DLAA playback validation remains pending; the earlier live VSR improvement is
confirmed. Manual F11 video requests expire after two frames and cannot arm a
later unrelated video. The overlay receives the successful video size/evaluation
without changing gameplay history timing. No release was published.


### December 1 release promotion and video-to-live exposure regression

The user confirmed the separate native video DLAA path works, then requested a
stable v1.1.0 release. Runtime camera-upload corrections, geometry-derived motion,
video enhancement/DLAA and adaptation recovery now compile into the single-file
release too. Capture/profiling/trigger callbacks remain ACS_DEV-only. Production
startup registers runtime callbacks before game rendering, and original shader
bytes are cached in memory through ReShade creation callbacks in both builds.
No game bytecode or vendor SDK files are distributed in source.

A subsequent user report started in Balanced, entered an encoded video, then a
live cinematic with wrong exposure; gameplay afterward was fine. Private logs
show a direct playback resize to 2560x1440 without intermediate FXAA/3D lighting
frames. The live cinematic was already native. Its first adaptation reset was
delayed until 3D rendering returned. This supports a skipped lighting rebuild;
it does not prove that the Balanced dimensions are unsupported or establish a
complete exposure root cause. Absolute exposure values alone are not evidence
of broken adaptation, particularly at night.

A direct playback resize now records a lighting-rebuild debt. Ten completed
supported perspective frames consume it by requesting half size at Present,
waiting for fresh matching FXAA targets plus the existing 75-frame/2.5-second
settle, then returning to native DLAA. Gameplay restoration already warms its
lighting and clears the debt. Already-native playback does not incur another
resize; short live blips between video segments do not trigger recovery. Pending
Present requests cannot certify intermediate targets from the old size. The
automatic adaptation pulse waits until the deferred lighting warm-up completes.

Twenty source-derived transition checks pass, including Balanced video/live/game,
video/loading/live, already-native video/live and short live blips. Development
and production builds pass; all 13 HLSL programs compile. The compiled camera-math
fixture passes 160 cases, and geometry GPU fixtures pass 28 stationary-cart and
23 head/motion cases. Native video DLAA/VSR on/off/failure GPU checks also pass.
The candidate hot-loaded successfully. Its visual exposure recovery remains
unverified; release notes explicitly retain the intermittent exposure warning.
The user explicitly requested a stable release despite remaining limitations.


The user replayed the reported Balanced/video/live transition and confirmed the
exposure problem was gone with the candidate installed. Live logs show the new
half-size lighting rebuild followed by native 2560x1440 and normal Balanced
restoration. This confirms that specific recovery, not every exposure scenario.
Eight additional source-derived cases pass for Quality/Balanced/Performance/Ultra
at 1920x1080 and 3840x2160 output (28 total). The half-size warm-up uses 960x540
and 1920x1080 respectively; it does not hardcode the test PC's 1280x720. These
other output sizes have state-machine proof, not a live visual test.

## December 2: Steam resolution detection and RenoDX report

SM84 reports that the Steam version displays `game build not recognised`,
`Game resolution 0x0`, and only offers DLAA. They also report a RenoDX conflict;
their logs, executable identity and RenoDX version have not been supplied.

The warning is emitted when the core cannot read its checked resolution-data
location. `game_resolution()` accepts only PE timestamp `0x57b2e43b`, then checks
the writable settings block at RVA `0x716283c`, NVIDIA vendor ID 32 bytes before
the dimensions, and dimension bounds. `apply_preset()` publishes zero dimensions
when this lookup fails, and the loader hides the Quality selector. This is a
missing settings lookup, not a measured zero-sized render target or evidence of
NGX initialization failure. A different timestamp, moved settings block or failed
runtime validation can produce the same message; the storefront alone does not
identify which check failed. The local Ubisoft executable still has the expected
timestamp and SHA-256
`a2e6ca1504d172ca87f500d1d6cb1de97a2f6687f7ce77f661dce95e90c54e0e`.
Do not remove the build guard or reuse the RVA for an unverified executable.

The published [Voosh RenoDX profile description](https://www.nexusmods.com/assassinscreedsyndicate/mods/157?tab=description)
explicitly requires MSAA or TXAA for Syndicate. This add-on requires FXAA, so
the documented anti-aliasing requirements conflict. Confirm the reporter's
actual RenoDX build before attributing their exact symptom to that profile.
There are additional source-level HDR blockers: DLSS output, sharpening and HUD
composition use R8G8B8A8_UNORM; composition/sharpening UAVs use `unorm`, sharpening
saturates RGB, NGX creation omits the HDR flag, and final stretch replacements
accept only R8G8B8A8_UNORM. Merely changing the AA setting or one format cannot
establish HDR compatibility. A float target copied from the fixed SDR DLAA output
would also be an incompatible resource copy.

Next evidence: request `acsdlss.log`, `ReShade.log`, executable version/SHA-256
and exact RenoDX filename/version, plus the active AA setting. Supporting a
different executable requires locating and validating its resolution settings;
RenoDX support requires an FXAA-compatible HDR path with consistent formats,
transfer functions, sharpening, composition and output. No product code was
changed or game launched for this audit. Steam and combined HDR behavior remain
unverified in game.

The user subsequently supplied the Nexus 20250615 ZIP. With ACS closed, its
single `renodx-anvilnext2.addon64` was installed without changing DLSS, AA or
ReShade settings. Installed SHA-256:
`7641f37c1461d187a5c7328c3c0b258395647484d094f2c9ea86fea6be4b27ea`.
The exact binary's embedded note requires MSAA+FXAA or TXAA+FXAA and says the
game's brightness control is disabled. All imported DLL names resolved through
the Windows system loader, including the CRT API sets. All 23 embedded DXBC
programs (22 pixel, one vertex) passed D3D11 WARP shader creation. These checks
did not execute the add-on or launch the game, and do not verify its rendering,
ReShade callback compatibility or interaction with DLSS. The private installation
manifest and offline report are under `acs-audit/renodx-offline-20261202-201247`.

### Live HDR compatibility follow-up

The user reproduced hidden HUD with DLSS SR and corrupted faces/buildings with
FXAA. Disabling DLSS with F8 retained the corruption. With DLSS off, selecting
MSAA/TXAA removed it, confirming the profile's AA requirement in this local
test. The separate Steam settings-lookup issue remains unresolved.

The first SR capture has float16 scene input (format 10), reaching 8.2265625,
but RGBA8 DLSS output (format 28), limited to 1.0. The core now creates float16
DLSS/output/sharpening/composition resources for float HDR, enables NGX HDR and
auto exposure, preserves HDR through RCAS with reversible compression, and
accepts matching float targets in the final stretch. Resource-format changes
invalidate the feature cache. The user confirmed the HUD returned; a follow-up
capture contains float16 input and output, values above 1 and no nonfinite RGB.

Private geometry inventories show the same material shader writing the normal
target in slot 1 as RGBA8 in the earlier SDR capture and float16 with RenoDX.
The lighting shader samples packed normals and splits channels with floor and
fractional arithmetic. Of all 256 possible green-byte codes, float16 storage
causes 11 high-nibble decode errors at byte boundaries. Reconstructing the
original RGB8 codes into float32 produces zero such errors in the numerical
check. Merely quantizing and storing back into float16 did not help visually;
that candidate was removed.

`hdr_compat.h` now creates a float32 reconstruction for the observed lighting
binding layout: albedo SRGB8 at t0, upgraded normals float16 at t1, float depth
at t2 and RGBA8 material data at t3, with checked dimensions/samples/mips. It
keeps the original source untouched and restores t1 on the following draw only
if the private view is still bound. Content is reused within a frame for the
same source. A shader-hash-only gate missed RenoDX's replacement draws, so the
checked input layout is used instead. Cleanup restores any remaining override
and releases all private resources on a core swap.

The user confirmed correct face/building surfaces and visible HUD in evening
and daylight with the float32 candidate. All 14 HLSL programs compile; both
development and single-file builds pass. The standalone contains the same
normal kernel and excludes development trigger strings. The correction is now
included in both builds, and the final core was installed through hot swap.
The standalone has been built but not installed, visually tested or published.
Overhead has not been profiled; HDR DLAA, menus, video handling and other builds
need broader coverage. The original RenoDX binary was not modified. The F8
comparison retains the normal correction after DLSS initializes; starting with
DLSS disabled has not been verified. Private captures/build reports are under
`acs-audit/renodx-sr-20261202-215804`.


Release follow-up: the user closed the game, and the final single-file v1.1.1
build was installed with the development core parked and ReShade.ini preserved.
The original RenoDX binary hash stayed unchanged. After relaunching, the user
confirmed that HDR SR, the HUD and faces/buildings still look correct. The cold
standalone log also shows successful float HDR DLSS creation/evaluation and the
normal reconstruction at the selected render sizes. This verifies the final
standalone in the reported scope; performance overhead remains unmeasured.

### December 2 post-release HDR video bypass and DLAA character vectors

The user subsequently reported black/corrupted rendering after changing Ultra
Performance to DLAA, and VSR no longer enhancing playback. The supplied image
shows multicolored surface corruption with an intact HUD, beyond a simple
exposure change. The release log contains successful HDR NGX creates/evaluations
and adaptation resets, but this does not establish a correct rendered picture.
The corruption cause and resolution-switch recovery remain unresolved.

VSR has a separate confirmed bypass: `video VSR: bypass target format=10 view=5
mip=0`. RenoDX upgrades the Bink destination to float16, rejected by the old
8-bit-only target guard. The original recognized Bink shader still performs SDR
YUV conversion. The development candidate accepts the float destination, replays
that conversion into a float32 intermediate, then packs into a private UNORM8
SRV/UAV texture for the SDK. It preserves alpha, the selected output array slice,
and the float destination; it does not feed HDR scene values to the SDR VSR SDK.
SRV/UAV-only SDK textures avoid the profile's render-target upgrades, and their
actual formats are checked after creation.

An actual NGX GPU fixture passes SDR and float16 destinations with VSR on/off,
native video DLAA, unavailable-VSR fallback, partial-viewport/missing-plane
rejection, all 15 retained viewports, selected array slice and half-alpha fades.
HDR composition retains a red value of 1.521484 rather than clipping at 1. All
15 HLSL programs compile; development and single-file builds pass. Real HDR
playback verification is still pending. Proofs remain private under
`acs-audit/vsr-hdr-dlaa-20261202`.

At the user's request, the character capture and vector merge now allow native
DLAA gameplay. The existing character checkbox remains the control; vehicle
vectors retain their SR-only checks and cinematics retain their previous path.
Native visual results and performance overhead are unverified. These changes
have not been published. The user chose to handle the Nexus file-category and
primary-download changes themselves; no Nexus changes were made in this task.

Later live follow-up: the user confirmed character vectors look correct in
native DLAA. Runtime logs show recognized character histories and candidate
pairs at 2560x1440. The HDR video bridge is reached in the actual game, including
1600x900 video at a 2560x1440 target. Video contrast is now reported excessive;
this visual complaint remains unresolved.

### December 2 black native DLAA capture

The user manually captured the failed native state. All 12 captured HDR color
inputs are finite and contain a normal nonzero scene (first-frame RGB mean
approximately 0.838, maximum 5.879). Every corresponding raw NGX output is zero
in every RGB channel. Captured depth and merged motion are finite. The game
exposure is positive, and NGX evaluations report success. This is a raw DLAA
output failure; a lighting/adaptation-only explanation is insufficient.

Replaying the exact captured HDR color, depth, motion and decoded moving-mask
inputs in a separate NGX process produces valid nonblack output. Controlled
variants include auto/manual exposure, tiny negative color values retained or
clamped, first-frame reset on/off and reused capability parameters. None
reproduces black. Thus parameter reuse is not established as the cause.

A hot-swapped candidate allocates fresh gameplay feature parameters for each
feature recreation, retains the capability parameters separately, and explicitly
resets the feature's first successful evaluation. It builds cleanly, but its
effect on repeated in-game SR-to-DLAA switches is unverified. It is not a
confirmed fix and has not been published. The user was asked to test Default
model and native DLAA; their previous capture was Default, while later live
settings show K. Preserve the user's model choice outside that requested check.

The manually saved video capture contains 8-bit conversion and DLAA images.
Their RGB mean absolute differences are below 0.4/255 per channel, and both
already have strong highlight clipping. Video DLAA is not responsible for the
large reported contrast change. The development F11 path now also saves the
float conversion before the SDR pack on an HDR target, to distinguish original
video content from clipping at that bridge on the next manual capture. No
automatic screenshot or frame capture was initiated. Private evidence and GPU
replay source/results: `acs-audit/black-dlaa-20261202-2314`.

### December 2 issue #1 follow-up: feedback guard and incomplete half-size warm-up

Read GitHub issue #1 and retained its acceptance limits. The issue is still open:
the actual cause of every finite dark/bright scene is not established, and no
replacement for the settled intermediate resolution has been demonstrated.

The previous recovery could pulse once before bad history appeared. The new
candidate checks the known 36-byte feedback on the GPU for five seconds after a
committed resize/reset. A private constant-buffer copy clears the game's reset
flag for an explicit reset or invalid exposure/velocity/target, only if the
weighted luminance input and EV bounds are valid. Healthy feedback and valid
large night-time exposure are preserved outside the existing explicit reset.
The engine still computes and stores its own exposure; the add-on does not
overwrite the feedback or invent a brightness target. Outside the bounded window
there is no guard dispatch. Added transition-time GPU overhead is unmeasured.

Thirty-two WARP GPU cases test both supported constant-buffer sizes, nonfinite,
zero and negative state, large and small valid exposure, invalid meter weights
and nonfinite luminance. Unrelated constants and the source buffer match byte
for byte. The actual captured adaptation shader recovers poisoned state through
its own branch, yielding exposure and target 0.2 with zero velocity. This proves
the targeted repair, not that invalid history caused every reported failure.

Source inspection also found a concrete warm-up gap: `switch_to` previously
jumped immediately from an existing half-size mode to another size. The UI can
accept another choice before the lighting has rendered at half size for the
required 2.5 seconds. The candidate tracks fresh matching FXAA observations for
every committed size, counts distinct scene frames, and completes an immature
half-size warm-up before the next write. Already-mature half targets retain the
fast path. Missing, stale, future or wrong-size observations cannot advance it;
a rendering interruption restarts the warm-up. Existing playback recovery,
Present-only commits and the bounded timeout remain in place.

Fifty-one checks using the current source helpers and actual `switch_to` body
cover rapid half-size exits to every other preset, cold core reload, interrupted
rendering, duplicate observations and 1080p/1440p/4K dimensions. Live log checks
on the user's 1440p game, with their model K retained, show a cold half-size mode
queueing Balanced at ms 48048921 and committing it at ms 48051421: exactly 2500 ms
later, without redundantly writing half size. Performance was then restored.
No game screenshots, automatic frame captures or FPS measurements were taken.

Earlier live Performance/Balanced/Performance checks exercised the checked
feedback SRV and the real 1024x512 float16 luminance texture with 11 mips. The
post-reset history had exposure equal to target and zero velocity, followed by
normal finite adaptation. These are execution/state checks, not a visual
confirmation of the reported failure being fixed. Video/live transitions and
the separate black DLAA output still require visual regression checks. Both
build modes and all 15 shaders compile. Private GPU/source fixtures and logs:
`acs-audit/exposure-issue1-20261202`. Nothing was published or posted to GitHub.

### December 3: prerecorded HDR video contrast corrected

The user's new manual F11 capture establishes the color-ordering bug. The float
video conversion reaches 3.095298, with about 2.33% of RGB channels above 1 and
some negative values. Its following UNORM8 SDK input clamps everything to 0..1.
The installed RenoDX binary contains a Bink replacement that performs the HDR
conversion itself. The earlier assumption that replaying the active video shader
still yielded SDR was wrong; target-format acceptance alone was insufficient.

The corrected HDR video path decodes the original Y/Cr/Cb/alpha planes using their
checked 64-byte Bink conversion constants and original geometry/UV crop. SDR
VSR and separate native video DLAA run before HDR conversion. A compute pass
re-encodes enhanced RGB through the inverse of that same matrix into four private
full-size float planes, retaining chroma detail and the original alpha/fade.
The retained game/RenoDX pixel shader then draws those planes at full-frame UVs
with its original shader constants and samplers, applying its color conversion
once. All changed geometry/input/resource state is restored. The previous SDR
target path remains unchanged; missing/unsupported video constants bypass the
new path. No RenoDX binary, brightness setting or DLSS model was modified.

Four SDR/HDR VSR-on/off GPU scenarios and eight scenarios using the actual
installed RenoDX Bink shader pass. Checks include a non-diagonal color matrix,
fades 0/0.35/1, bright video whites, missing planes/constants, partial viewports,
the selected array layer, all 15 retained viewport entries and unavailable-VSR
fallback to native video DLAA. The real HDR-white reference remains around 2.49
rather than clipping at 1. All 17 embedded HLSL programs compile; the development
core builds and was hot-loaded. These fixture runs do not establish game FPS.

The user replayed the prerecorded scene with VSR and RenoDX HDR enabled and
confirmed that it looks correct. Their manual capture shows 1600x900 SDR input,
2560x1440 VSR/native video DLAA, and a final float16 HDR image reaching 2.898438.
Every captured stage is finite; SDK inputs stay within SDR range. The original
HDR output's signed colors remain intact. This confirms the reported contrast
fix for that profile/video. Broader playback coverage and overhead remain
unmeasured. Exposure recovery and the separately reported black native-DLAA
output are not established as fixed by this video change. Source, private shader
fixtures, before/after captures and reports: `acs-audit/video-color-20261202`.
The development fix is installed; no release was published in this task.

## December 3: unfamiliar-build resolution lookup candidate

The Steam reporter's shared log shows successful native 3440x1440 DLSS/HDR
evaluations; it does not establish working SR preset control. The supplied
ReShade log loads the two add-ons and creates a float HDR swapchain without
ERROR entries. It does not expose the executable metadata needed to distinguish
the original lookup's timestamp/RVA/validation failures.

A read-only local examination found two plausible GPU/settings blocks in the
known executable's writable data: the active rendering dimensions and a second
display-size copy. A simple width/height or GPU-ID search would be ambiguous at
native resolution. Selecting the first address or removing the timestamp guard
is therefore not a sufficient replacement.

The candidate retains the verified fast path. For unfamiliar layouts it scans
only writable, non-executable main-image sections, validates the actual GPU
vendor/device and plausible adjacent graphics fields, and records at most 64
candidates. A candidate must follow a real observed FXAA-size change, matching
fresh rendering dimensions on repeated observations. More than one qualifying
candidate, invalid memory/layouts or overflow leave preset writes disabled.
Calibration never writes; accepted locations use the existing checked Present
commit, including the settled intermediate size and exposure safeguards.
No game code or copy protection is patched. Main-image data layout assumptions
remain; this is broader lookup, not universal build support.

Both builds pass. The actual lookup helper passes 45 synthetic-image checks,
including duplicate moving/static settings, inaccessible/read-only pages,
invalid headers and layouts, malformed section bounds, candidate overflow and
standard/ultrawide/portrait sizes. The development core hot-loaded successfully
and logged the original verified resolution location, followed by successful
1280x720 to 2560x1440 HDR DLSS evaluations. The loader, RenoDX binary and saved
ReShade settings were preserved. This live check covers the known fast path;
the fallback is not confirmed on the reporter's executable.

An existing-install replacement package is prepared at
`Downloads/ACSyndicateDLSS-Steam-resolution-test.zip`. The reporter can change
resolution in the game's graphics menu, wait two seconds in gameplay, change
back, and send the complete new log instead of initially uploading ACS.exe.
If multiple copies follow both sizes, calibration deliberately remains disabled;
the log narrows the next investigation. At the user's subsequent request, the
candidate was published as optional Nexus file 461, version `1.1.3-test1`.
The main/primary download was preserved. Nexus automatically reclassified the
previous optional 1.1.2 file as Old Files; it remains available as file 460.
Authenticated readback verified those states and the unchanged page version.
No discussion comment was posted. Steam compatibility remains unconfirmed.
Private build/proof/installation records: `acs-audit/resolution-lookup-20261203`.

## December 4: updated Ubisoft executable and SR preset recognition

The user's updated executable is byte-identical to the Ubisoft reporter's:
PE timestamp `0x6932e389`, image size `0xA422000`, SHA-256
`6e25f759242252f93acdd79c7e8be10d5bedeee94ce429ff5274d942ca10c5a2`.
Read-only calibration found dimensions at RVAs `0x716BF8C` and `0x716C88C`.
Both followed the user's actual native-to-1080p menu changes, so the existing
unique-candidate rule correctly refused to select either one.

Private read-only renderer-reference inspection distinguishes the renderer
settings at `0x716BF8C` from the graphics-settings copy. The current source adds
an exact timestamp/image-size profile for that renderer location, preserving
the old profile, GPU/settings validation, unknown-build ambiguity checks and
Present-only resolution commits. No game code or protection was changed.
Development observation logs report candidate dimensions and confirmation
state without taking image captures; disassembly and inspection tools stay
private under `acs-audit/reporter-20261204`.

The profile loaded through the existing hot-swap core and logged successful
recognition. The normal preset command settled Performance at 1280x720 to
2560x1440. The user confirmed a correct image/HUD and that the warning was gone.
The lookup helper passes 50 checks, including old/new profile selection and
wrong-image-size, nearby-timestamp and truncated-image rejection. This does not
verify every resolution, cinematic transition, third-party NR/FG or Smooth Motion.
Publication remains pending; this is a local development fix.

## December 4: Smooth Motion scene and camera clocks

Smooth Motion with ReShade alone and with DLSS alone displayed correctly. RenoDX
alone reproduced the startup black screen; its menu toggle was insufficient to
isolate that conflict. The RenoDX binary remains parked during the DLSS tests.

The initial DLAA capture reset history on all 12 frames because the presentation
counter advanced twice per scene frame. Counting recognized game screen passes
instead of generated presentations preserved temporal history. The user later
confirmed that Smooth Motion's frame-rate increase works. This is a visual/user
check, not a measured frame-pacing benchmark.

SR with Extra Jitter still intermittently produced instability and black stripes.
Manual timing captures caught one-frame-old camera metadata and history resets.
Accepting a bounded retained buffer and narrowing the scene-draw markers were
insufficient. A deferred-list probe showed the recorded/submitted camera metadata
agreed; it did not establish the suspected command-list ownership race.

The upload Present callback read thread-local `g_frame`, which could be one frame
behind the frame published by immediate-context draws. Live diagnostics observed
13587 versus 13588 and repeated equivalent mismatches. The callback now advances
the upload clock from an atomic immediate-scene frame, so repeated/generated
presentations cannot advance it twice or depend on a stale thread-local value.
Before that change the probe logged 38 mismatch reports; afterward it logged only
the initial hot-reload mismatch during the recorded observation. The user then
confirmed stable Smooth Motion + DLSS Performance + Extra Jitter, after earlier
confirming working DLAA and the frame-rate increase.

This verifies the current development build on the updated Ubisoft executable,
SDR and the tested settings. Broader presets/models, measured frame pacing,
third-party NR/FG and RenoDX + Smooth Motion remain unverified or unresolved.
The source build and scoped whitespace checks pass. No release was published.
Private logs, comparison captures and the diagnostic crash dump stay outside git
under `acs-audit/reporter-20261204/smooth-motion-isolation`.

An initial diagnostic probe crashed after treating a finished-command-list handle
as a native context. It was rolled back and corrected to match ReShade handles
without native COM queries. ReShade reports FinishCommandList arguments in the
opposite ownership order to ExecuteCommandList; the corrected diagnostic accounts
for that distinction. The diagnostic remains development-only.

## December 4: black native DLAA after an SR transition

After the 1.1.3 release, the user reproduced a black world with the HUD visible
after Performance to DLAA, with Smooth Motion off and RenoDX unloaded. F8 restored
the world. The manual capture contains twelve valid SDR input frames (RGB mean
about 126–128/255) but twelve entirely zero raw DLSS outputs despite successful
NGX calls. Depth and motion contain only finite values. Exposure is positive and
the failure precedes sharpening/HUD composition.

The captured inputs produce a valid image in an independent NGX device/session.
Reloading the unchanged core, including full NGX session shutdown/init, restored
the world live. Recreating only the feature had not done so. NVIDIA's DLSS guide
documents cached feature memory after release and requires evaluations to finish
before feature disposal. The development candidate sets the documented
`FreeMemOnReleaseFeature` integer hint and retires the previous feature behind a
nonblocking D3D11 event query. While the event is pending, creation returns a
temporary fallback rather than setting permanent DLSS failure. Stable gameplay
does not enqueue retirement queries or flushes.

The candidate builds and passes twelve fresh-device replay configurations using
the captured inputs, the memory hint and GPU completion before disposal. The live
sequence Performance/DLAA/Performance/DLAA settled through the normal preset path.
The user confirmed the world remained visible. A new manual final-DLAA capture has
twelve nonblack raw outputs, with RGB mean about 120/255. This is a confirmed local
improvement for that sequence, not proof every transition/exposure issue is fixed.
This change is not included in published 1.1.3. Private evidence and replay sources
are under `acs-audit/reporter-20261204/black-dlaa-after-release`.

Primary lifecycle references: NVIDIA DLSS Programming Guide (31 March 2026),
sections 3.14 and 5.5, and NVIDIA's public `nvsdk_ngx_defs.h` for the parameter name.
