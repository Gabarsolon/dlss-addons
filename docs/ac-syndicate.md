# Assassin's Creed Syndicate (2015)

Add-on: `acsyndicate/`, released as v1.1.0 (stable). DLAA and super
resolution. Set the game's anti-aliasing to **FXAA**.

The user reports DLAA works well as of November 30. SR quality and performance
were investigated and improved later that day. See the [SR audit](ac-syndicate-audit.md)
for controlled 4–7% FPS gains, full projection jitter, matched DLAA comparisons,
the Watch Dogs comparison, and remaining object-motion limits.

December 1 development work adds a toggleable character-motion prototype using
the original vertex shaders' final animated positions. The user reports less
ghosting in Ultra Performance. Later mask checks cover about 95% of the marked
character component in one captured view; this is not universal character or
cutscene coverage. The expanded prototype measured 98.8 FPS versus 102.0/103.7
FPS off in a stationary off/on/off comparison, about a 4% cost in that scene.
The runtime prototype is included in v1.1.0; diagnostics remain development-only.

Later December 1 candidates add moving-stencil-gated rigid carts, horses and
more head/eye/hair paths, with separate vehicle and character controls prepared
for the next loader restart. The latest expanded version has not had a controlled
FPS comparison. A stationary-cart capture showed sub-millimetre rigid position
noise; a new 1 mm motion floor leaves those pixels on camera motion. Visual
confirmation of that candidate remains pending.

The user confirmed the loading-room 100% fallback works. After a later live
cinematic capture showed successful 853x480-to-2560x1440 DLSS with soft/trailing
actors, the user chose native DLAA for live cutscenes too. The cinematic resolve
stays enabled at 100%; the chosen SR size returns when gameplay TAA resumes.
The user subsequently confirmed the live cutscenes work. Twenty-eight source-derived
screen-transition checks now cover video-to-live lighting recovery at 1080p,
1440p and 4K. The user confirmed it fixes the reported exposure case at 1440p.

An experimental RTX Video SDK 1.1 integration now targets recognized Bink
PS `6fc3dae7` before later UI. It replays the original YUV conversion at video
size, enhances RGB through a separate VSR NGX feature/parameter object, and keeps
the original alpha/fade when composing. VSR is on by default at the user's
request, with Medium initially selected. Vehicle vectors default off, character
vectors on; the separate checkboxes and VSR quality dropdown remember choices.
The main F8 checkbox is labeled DLSS and covers the DLAA/SR quality choices.
SDK files remain external. GPU tests on synthetic video
planes pass for state restoration, alpha blending and failure bypasses at all
four quality settings. The installed live path was corrected for retained
viewport entries, single-slice array targets and the BGRA alpha placeholder.
VSR now logs successful 1600x900-to-2560x1440 evaluations and the user confirms
improved video quality; playback FPS remains unmeasured. The controls are installed.
The user subsequently requested a native DLAA evaluation on pre-rendered
cutscenes too: optional VSR now feeds separate video DLAA, while VSR off draws
at full target size then uses DLAA alone. Video DLAA uses neutral depth/zero
motion/jitter and resets each frame, retaining alpha/fades and gameplay history
isolation. GPU on/off/fallback checks pass and the user confirmed video DLAA works.
Third-party plug-in compatibility remains untested. Both builds now include these
runtime features; only capture/profiling/trigger diagnostics require ACS_DEV.

The overlay's **Enable hotkeys** checkbox is below Sharpness and persists as
`[ACSDLSS] HotkeysEnabled` (default on). It gates F7/F8/F9 and development
F3/F6/F10/F11 shortcuts; mouse-driven overlay controls remain available. The
loader forwards this preference through the optional `core_set_hotkeys` export
at startup, after hot swaps and on Present, preserving the existing Host layout.
The updated loader and core must be installed together with the game closed.

## The game

- D3D11, Ubisoft Connect version, the exe's main code protected. The add-on
  neither patches code nor touches the protection (a rule from the start). It reads
  the game's draws through ReShade and writes one data value in its own process.
- With FXAA selected the game runs FXAA and then its **own temporal pass**: that is
  why FXAA, not TAA, is the mode to hook. The add-on turns the FXAA draw into a
  plain copy (DLSS wants the unfiltered frame) and replaces the temporal draw.
  TXAA (MSAA based) would hand DLSS an already smoothed picture; not tested.
- Geometry and the motion pass are recorded on **deferred contexts**, so state
  kept by the add-on has to be thread-safe or thread-local. Depth is **reversed**.
  The HUD is a 2-sample layer drawn on the immediate context.

| Pass | Hash |
|---|---|
| FXAA | `05551a09` |
| Temporal pass | `48f1ac4e`, `c3b53fc5` |
| Motion pass (three variants) | `f85dcf04`, `5eb04017`, `c4db27e6` |
| HUD blend | `06a98a66` |
| Copy / stretch to the screen | `3fc07d53` |
| Auto exposure (renders a 1x1 float) | `bcf349ae` |
| Sun shadow passes that read scene depth | `4b32df80`, `a078f0e9`, `65f0db24`, `3b398cc9`, `820825e8`, `51f0a29e`, `7294c633`, `2c9ab6f4` |

The add-on's motion shader uses the motion pass's constants (rows 27 to 30: screen
to world) and the temporal pass's (rows 8 to 11: world to previous screen); the
temporal pass's constants also hold the jitter change.

## Jitter and motion

- The game jitters between **two** positions, a quarter pixel each way. The
  temporal pass's constants hold the change; the add-on reads it back from the GPU
  through a ring of four staging buffers, never waiting. DLSS gets the real
  value; the sign needs the overlay's Jitter mode on *Normal* (it was inverted at
  first, which showed as flicker on the whole image).
- The game's motion texture is camera only, ten bits (R10G10B10A2) and **includes
  the jitter**. Using it gave ghosting on every object, since the camera sways a
  little all the time and that sway is smaller than one step of ten bits. The
  add-on recomputes camera motion from depth and the matrices, in a compute shader,
  at full precision, and adds twice the jitter.
- The alpha of the game's motion texture marks moving objects. It feeds DLSS's
  bias mask (strength 1; 0 and 0.5 were tried).
- **The motion input currently used has no character velocity.** Checked on a running character with
  the add-on's estimate off: the values on her fit a curve through the background
  and the camera's motion alike, and the camera says 17 px while she is almost still
  on the screen (the camera follows her). Her coat and the emblem on it ghost a
  little.
  - A **block-matching estimate** (5x5 luma patch, search of 4 px, around where the
    camera motion alone puts it and around where she stays) was built for the marked
    pixels. The user judged it worse than none, and it is off in the release (code
    is still in `core.cpp`, with the history copy only made when on).

## Extra jitter

The current runtime uses full projection jitter through checked camera uploads,
with matching inverse matrices and motion-blur compensation. At Performance it
covers 32 Halton phases without shifting the viewport. Native DLAA is unchanged.
The [audit](ac-syndicate-audit.md#implemented-optimization-and-picture-improvements)
records fresh picture/FPS results and limitations. The following describes the
older viewport experiments and why that path remains restricted as a fallback.

Two positions are too few for DLSS: Performance looked soft and "not as good as
DLAA". Geometry drawn against the scene depth is therefore drawn with an extra
viewport offset from a Halton sequence (`8 * ratio^2` phases), and DLSS is told
the sum.

Measured against a native DLAA reference (error, lower is better, tiles aligned by
FFT, still scene, 1280x720 to 2560x1440):

| Setting | Error, two runs |
|---|---|
| none | 14.1, 13.9 |
| small offsets (within half a pixel in total) | 11.1, 11.8 |
| whole pixel (game's offset predicted and subtracted) | **9.6, 10.8** |

An earlier try, with extra offsets that were not predicted and went past half a
pixel in total, flickered over the whole image. The numbers above were measured
before the changes below, which is why the release's setting is not the "whole
pixel" row:

- Whole pixel made the **sun shadows flicker**; the first shadow fix (the
  neighbour's depth) put dark rims on edges (see below).
- Negative viewport offsets leave the **first row and column unwritten**. The game's
  fog and motion blur smeared that into a wide bright band along the bottom and
  right edge while moving. Offsets are now only positive and within 0.5 pixel, and
  their middle is taken off what DLSS is told. So the release's "on" is the
  small-offset setting; it was **not re-measured** against the reference and the
  band fix was not confirmed by the user afterwards.
- With the jitter given to DLSS reaching about 0.7 in one frame, DLSS output showed
  black horizontal stripes in one frame of twelve (cause not proven). It is kept
  within half a pixel now; not re-tested.

### Shadow flicker

The sun shadow passes rebuild a pixel's position from the scene depth and look it
up in a 9216x9216 shadow atlas (or 2048x2048 maps). A viewport offset shifts the
depth but not the game's matrices, so the lookup lands on the wrong texel and
shadows flicker. The fix: those passes get the depth with the offset taken out
(a compute shader, along each pixel's own surface slope, see
[how-it-works.md](how-it-works.md#the-depth-copy)). Taking the depth from the
neighbouring pixel instead put dark rims on edges. The copy is made once and reused
by following passes until the scene depth is written again; that halved its cost
(2.0 to 0.9 ms).

## Render scale

Two int32 in the exe's data section hold the render resolution:
`ACS.exe + 0x716283c`, valid for the build whose PE timestamp is `0x57b2e43b`, with
`0x10de` (an NVIDIA adapter vendor id) 32 bytes before it. Writing them makes the
game rebuild its targets. Finding them took a scan of the game's memory for the
pair `(width, height)` while changing the setting in the menu, then narrowing to
the places that always held it.

- Published builds identify that settings location using the PE timestamp and
  vendor ID. The unreleased calibration candidate retains that verified path,
  then searches only writable non-executable image data for unfamiliar layouts.
  GPU IDs and settings fields must validate, and one candidate must follow a
  real observed FXAA-size change over repeated observations before preset writes
  are enabled. Static matching dimensions alone are insufficient. Change the
  game's resolution, wait two seconds in gameplay, then change back to calibrate.
  Ambiguous layouts remain disabled; the reporter's Steam build is unverified.
- **Dark picture** (ambient light missing, as if the sun were off): straight from
  one resolution to another sometimes did it. Going through 1280x720 first never
  did. The second step waits for at least 75 frames and 2.5 s at that size;
  shorter waits brought it back (75 frames alone were not enough coming from Ultra
  Performance, where frames are quick). A theory about odd sizes was wrong.
- Preset sizes at 1440p: 2560x1440, 1707x960, 1485x835, 1280x720, 853x480.
- The map, the title screen and the loading room draw without the temporal pass.
  The core takes the game to 100% there and back afterwards. The title screen and
  loading room are FXAA only, and the game stretches 1280x720 to the screen as
  plain blocks (pixelated); a smooth upscale was built and rejected by the user.
  Not yet seen working by the user.
- December 1: the native fallback now also covers playback with no supported
  scene resolve and no FXAA, including the observed 52-draw conversation path.
  After ten unsupported frames it queues 100% render size at Present, preserves
  the selected preset and restores it when gameplay or a supported cinematic
  returns. Supported in-engine cinematics retain their DLSS path. Playback
  transition behavior has source-derived harness coverage; a live replay of the
  updated fallback still needs verification.
- The overlay's quality list is disabled with *Switching, please wait...* while a
  switch is under way.

### Exposure runaway

After a resolution switch the game's automatic exposure (a 1x1 float, normally
about 0.15 to 0.25 in the original daytime test) now and then runs away to over 100000 and the picture goes
white, and stays so. In 23 consecutive switches it happened twice. The add-on reads
the value back (a frame late, never waiting). Writing the last good value back into
the texture does **not** help: the game keeps its own state. Another resize does,
and the add-on does that when it reads an absurd value shortly after a switch. A
dark picture the user saw earlier (ambient light missing) is the other fault above,
handled by the longer wait. The cause of the runaway is unknown. A rainy night
can legitimately reach 70000; the absolute >1000 threshold caused false recovery
resizes and has been removed. The guard now uses finite/positive values and a
large relative jump from a recent healthy value.

## Texture sharpness

Samplers get a negative mip bias of `log2(render / screen)` while upscaling (no extra
offset: the test with +0.5 and +1 was not better). It used to be applied at every
draw by inspecting the bound samplers, which cost about 6 ms of thread time a
frame, because every recording thread queued on one lock. Now ReShade's
`push_descriptors` event reports sampler binds to the core, which replaces them
with clones using a per-thread cache; the lock is taken only for a sampler a thread
has not seen. The loader must be new for this: the core falls back to the old path
if the loader does not report binds.

## HUD

The HUD's draws go to a screen-size layer (2 samples), blended over the DLSS
output in a compute shader; for a scene smaller than the screen without DLSS
(menus) a Catmull-Rom filter is used, clamped to the four nearest texels so edges do
not ring. The pause menu was blurry at first for the same reason. The HUD is sharp.

## Performance

Current controlled original / optimized / original SR tests show about 4–7%
higher FPS with the default model. Corrected camera uploads reduce roughly
15–17 full-frame depth correction dispatches to 1–2. Native DLAA remains within
baseline drift. NGX itself is about 3 ms in the measured SR scenes. See the
[audit](ac-syndicate-audit.md#controlled-fps-results) for paired numbers; the
following table is the historical November 29 stretched-720p comparison.

Measured on an RTX 5060 Laptop at 1440p, Performance, standing still, graphics card
99% busy (so GPU bound):

| | fps | frame |
|---|---|---|
| Add-on off (game at 1280x720) | 100 | 10.0 ms |
| Add-on on, everything | 64 | 15.6 ms |
| Extra jitter off | 68 | 14.8 ms |

The timed upscale block (motion preparation, DLSS and sharpening together) takes
3.45 ms of GPU time with the default model; it was about 1 ms with model E, which
is not the default. Shadow depth correction accounts for about 0.9 ms by frame-time
comparison. About 1.3 ms remains outside those estimates. The reported aggregate
draw CPU time spans threads and uses an atomic aggregate counter; the immediate
thread counter was about 0.6 ms. These measurements do not compare SR to native
DLAA or isolate NGX evaluation; see the [audit](ac-syndicate-audit.md).

Earlier numbers: before the sampler change, the add-on cost the render thread about
7 ms and the frame rate stayed at 56 to 61.

## Model sweep (default model is kept)

Every model against the native DLAA reference, one run, half resolution: errors
K 11.4, J 12.3, L 14.4, Default 15.3, E 15.6, M 16.0, and the game's own stretch
20.3 (lower is better). The user judged J nicer in one scene but ruled that the
add-on is tuned for the default; no preset is forced.

## Smaller finds

- Full projection jitter also reached HUD camera constants. Preserve the original
  upload for HUD draws; the user confirmed the shaking stopped. Auxiliary sun
  and HBAO+ ray reconstruction need their own coordinate correction. A targeted
  specular roughness floor partly reduces water shimmer; remaining flicker and
  measured tradeoffs are documented in the [follow-up audit](ac-syndicate-audit.md#follow-up-hud-distant-shadows-and-water-with-extra-jitter).
- **A core loaded below 1280 width never switched on.** The loader ignores depth
  clears under 1280 wide (to skip shadow maps), so a hot-swapped core in Ultra
  Performance never learned the depth direction and silently did nothing. It now
  assumes reversed depth when no clear is seen.
- The hook for a hot swap breaks a state that must outlive it; see
  [how-it-works.md](how-it-works.md#developing-without-restarting-the-game).
- The DLSS feature sometimes returned a **black output** (input fine, success
  reported) until it was created again; the core recreates it shortly after each
  size change.
- The game's `AC.ini` was searched for hidden graphics options (there is no motion
  blur setting in the menu); none turned out useful.
- Searches for a time-of-day control (to get daylight for testing): memory scan for
  a clock-like value found nothing that matched; not pursued.

## Not done or unverified

- HDR: untried.
- The title screen / loading room full-resolution switch and the bands fix: not
  confirmed by the user at the time of release.
- The release build (one DLL, no test code) was built and installed but not played
  before publishing. The user subsequently reports DLAA works well; SR still needs work.
- Tested only on one PC, one game build and 1440p 16:9.
