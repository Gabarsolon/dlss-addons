# Assassin's Creed Syndicate (2015)

Add-on: `acsyndicate/`, released as a pre-release (1.0.0). DLAA and super
resolution. Set the game's anti-aliasing to **FXAA**.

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
- **Characters have no motion of their own.** Checked on a running character with
  the add-on's estimate off: the values on her fit a curve through the background
  and the camera's motion alike, and the camera says 17 px while she is almost still
  on the screen (the camera follows her). Her coat and the emblem on it ghost a
  little.
  - A **block-matching estimate** (5x5 luma patch, search of 4 px, around where the
    camera motion alone puts it and around where she stays) was built for the marked
    pixels. The user judged it worse than none, and it is off in the release (code
    is still in `core.cpp`, with the history copy only made when on).

## Extra jitter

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

- Game build identification: PE timestamp and the vendor id; nothing is written
  otherwise.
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
- The overlay's quality list is disabled with *Switching, please wait...* while a
  switch is under way.

### Exposure runaway

After a resolution switch the game's automatic exposure (a 1x1 float, normally
about 0.15 to 0.25) now and then runs away to over 100000 and the picture goes
white, and stays so. In 23 consecutive switches it happened twice. The add-on reads
the value back (a frame late, never waiting). Writing the last good value back into
the texture does **not** help: the game keeps its own state. Another resize does,
and the add-on does that when it reads an absurd value shortly after a switch. A
dark picture the user saw earlier (ambient light missing) is the other fault above,
handled by the longer wait. The cause of the runaway is unknown.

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

Measured on an RTX 5060 Laptop at 1440p, Performance, standing still, graphics card
99% busy (so GPU bound):

| | fps | frame |
|---|---|---|
| Add-on off (game at 1280x720) | 100 | 10.0 ms |
| Add-on on, everything | 64 | 15.6 ms |
| Extra jitter off | 68 | 14.8 ms |

DLSS itself (default model) takes 3.45 ms of GPU time; the old model E 1 ms but is not
the default. Shadow depth correction 0.9 ms. The processor is not the limit: the
add-on's draw hook costs 3 ms of thread time and 0.6 ms on the render thread.
About 1.3 ms of the extra frame time is not accounted for.

Earlier numbers: before the sampler change, the add-on cost the render thread about
7 ms and the frame rate stayed at 56 to 61.

## Model sweep (default model is kept)

Every model against the native DLAA reference, one run, half resolution: errors
K 11.4, J 12.3, L 14.4, Default 15.3, E 15.6, M 16.0, and the game's own stretch
20.3 (lower is better). The user judged J nicer in one scene but ruled that the
add-on is tuned for the default; no preset is forced.

## Smaller finds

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
  before publishing.
- Tested only on one PC, one game build and 1440p 16:9.
