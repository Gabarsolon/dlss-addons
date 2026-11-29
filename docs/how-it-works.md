# How the add-ons work

All three do the same thing: the game's own temporal anti-aliasing is replaced by
DLSS (NVIDIA's NGX library, D3D11), fed with the game's own buffers. They differ
in what the game gives them.

## What DLSS needs

| Input | Notes |
|---|---|
| Colour | Before tonemapping and before the HUD if possible, linear HDR is best. Same size as the render |
| Depth | Check its direction (all three games use reversed depth). DLSS needs to be told |
| Motion vectors | Pixels, current minus previous position. Sign and scale are per game: NFS needs a scale of `(-0.5 W, +0.5 H)` for its NDC velocity |
| Jitter | The sub-pixel offset the game rendered this frame with, in pixels. Wrong sign or a missing value shows as shimmer everywhere |
| Reset | Set on the first frame and after anything that breaks history |
| Output | Display size. Anything that comes after DLSS must expect that size |
| Bias mask (optional) | Marks pixels whose history should count for less. Used for characters that have no motion vectors |

DLAA is the same with output = render size. Render scales are 100, 67, 58, 50 and
33 percent (the usual DLSS ratios).

## Where to put DLSS

Replace the game's TAA resolve, the pass that blends this frame with history.
Three layouts came out of the three games:

- **NFS 2015:** DLSS at the TAA point. Everything after it was drawn at render
  size by the game, so the add-on makes a display-size copy there, repeats the
  full-resolution post passes on it and replaces the engine's own two-pass upscale
  with the result.
- **Watch Dogs:** DLAA replaces the temporal resolve on the linear HDR frame. When
  upscaling, the resolve and the spatial SMAA are skipped, the post chain runs at
  render size and the HUD draws after it. DLSS runs on that finished
  low-resolution picture at the first HUD draw, and the HUD is redirected to a
  display-size target; the game's last copy then shows it.
- **AC Syndicate:** the temporal draw is replaced by DLSS at render size. The HUD
  (a 2-sample layer) is redirected to screen size and composed over the upscaled
  picture at the HUD pass; the game's final stretch to the screen is replaced by
  that result.

The Watch Dogs layout was chosen because it is the least work: later passes need
no changes. Its cost is that bloom and SMAA see the aliased low-resolution
picture; the NFS layout is cleaner. Neither was compared against the other.

## Finding the passes

A pass is identified by a **hash of its shader bytecode** (FNV-1a over the bytes,
taken when ReShade reports the pipeline being created). The add-ons keep a table
from pipeline to hash and look the current one up at each draw.

To find the passes in a new game, use the **probe add-on** (`tools/probe` in each
game's folder). It records each draw and dispatch with the render targets,
textures and constant buffers bound, plus the call stack that created every render
target. Its captures contain game shader bytecode, so they stay out of git. Then:

1. Capture with the game's AA set to the temporal mode, standing still and moving.
2. Find the resolve: it reads depth, velocity and a history texture and writes
   colour.
3. Read its constant buffers for the matrices; compare two frames to see which
   values are jitter.
4. Capture again at a lower render scale to find where the engine upscales and
   where the HUD begins.

A game update that changes a shader stops the add-on finding it. They fail
quietly: the overlay says *Not running*.

## Jitter

Three cases:

- **The engine jitters (NFS 2015).** Both the jittered and the unjittered
  matrices are in the resolve's constants; their difference is the jitter. It is
  read from the constant buffer's mapped memory, and a delayed GPU copy of the
  same constants checks the read.
- **No jitter (Watch Dogs).** DLSS cannot accumulate without it. The add-on draws
  scene geometry with a sub-pixel **viewport offset** following a Halton sequence
  (8 phases for DLAA, more for lower scales: by the square of the scale) and tells DLSS the same offsets.
- **Two positions (AC Syndicate).** The game alternates a quarter pixel each way:
  enough to keep a temporal filter alive, too few for DLSS. The add-on keeps the
  game's value and adds its own offsets on top.

Which draws to offset: those that write the scene depth buffer with depth testing
on. The HUD and post effects must not move.

### Problems a viewport offset causes

- **A negative offset leaves the first row or column unwritten.** Watch Dogs
  showed it as a one-pixel blue line at the bottom and right and the add-on
  copies the neighbour in. AC Syndicate's fog and motion blur smeared the missing
  row into a wide bright band when moving; its offsets are now only positive, and
  their middle is taken off what DLSS is told.
- **Shaders that read depth to rebuild a position** no longer agree with the
  geometry: the position is off by the offset. Watch Dogs: headlights flickered.
  AC Syndicate: sun shadows flickered. Fix in both: give those passes a copy of
  the depth with the offset taken out (see below).
- **Thin things.** Taking the offset out by extrapolating depth across a pixel
  gap pushed a fence's gaps to depth 1 (sky) and left them unlit. Where depth
  jumps, use the pixel's own value or a slope of 0; never promote to the far
  plane. Borrowing the neighbour's depth instead puts dark rims on edges.

### The depth copy

Compute a copy of the scene depth moved back by the offset, along each pixel's
own surface: the slope of device depth across the screen is constant on a plane,
and of the two one-sided slopes the smaller is the one that does not cross an
edge. Bind the copy in place of the depth texture for the draws that need it, and
**give the slot back at the next draw only if it still holds your copy**, or you
overwrite what the game bound meanwhile (Watch Dogs went red from this).

## Motion vectors

Use the game's own where they exist. Gaps:

- The game's velocity texture may be too coarse. AC Syndicate's is ten bits and
  the camera's slow sway is smaller than one step, which produced shimmer. The
  add-on rebuilds camera motion from depth and the game's matrices at full
  precision.
- Characters and cars may write nothing. Watch Dogs does write velocity for skinned
  meshes and cars (text on slowly turning tyres is still blurry, probably because
  wheels have none; not investigated). AC Syndicate writes the camera's motion
  only, also on characters (checked on a running one: the values on her fit the
  camera, not her), so her coat and emblem ghost a little. A block-matching
  estimate of that motion was tried and looked worse than none.
- The game's texture may include the jitter. Take it out or DLSS sees motion that
  is only the offset.

The **bias mask** marks pixels whose current frame should count more. Marking
characters at full strength cut the ghosting on a moving coat in AC Syndicate at
the price of more frame-to-frame change on them (measured; the user preferred it).

## Textures

Rendering smaller makes textures blurrier. Give samplers a negative mip bias of
`log2(render / output)` (Watch Dogs adds an offset of -0.5, adjustable; AC
Syndicate none). Apply it when the game creates or binds the sampler: doing it at
every draw costs a lot (see [pitfalls.md](pitfalls.md#frame-rate)).

## HUD and menus

Draw the HUD at screen size, not render size, or it is blurry. The HUD's render
target is replaced at the draw calls, then restored. Shaders that look something
up in render coordinates (Watch Dogs' masked labels) need their constants
rescaled for the new size, or the labels flicker.

Screens with no 3D pass (title, loading, map, pause) have no temporal pass for
DLSS to replace. Options: stretch with a good filter, or take the game to 100%
there and back afterwards. AC Syndicate does the second; a smooth stretch was
built first and looked worse to the user.

## Changing the render scale

The hardest part in each game; every one is different.

| Game | Lever |
|---|---|
| NFS 2015 | `Render.ResolutionScale` in `user.cfg` (read at start) and a float in the running game's render settings for live changes. The add-on checks the value before writing |
| Watch Dogs | `OutputScalingFactor` in `GamerProfile.xml`: **above 1** the game renders at screen size divided by it, so 1.5 is 67%. Values below 1 do nothing. A live change writes the same float into the running game's settings |
| AC Syndicate | Two int32 holding the render resolution in the exe's data section, found by the PE timestamp and a vendor id next to them. The game rebuilds its targets when they change. Go through 50% in between |

Memory locations belong to one build of a game; the add-ons check what they find
(a timestamp, the current value) and write nothing otherwise. No code is patched.
Watch Dogs' code is protected and refused a patch, and the add-on does not try to
defeat that.

## HDR

Watch Dogs and NFS 2015 work with the RenoDX HDR add-ons. RenoDX widens the frame
to 16-bit linear. The DLSS path must accept that format and **not** apply a gamma
curve to it (Watch Dogs' crushed shadows were a second 2.2 curve applied to a
linear frame). The first DLSS context must not be created before the HDR frame
exists, or the first picture is blurry. AC Syndicate: SDR only, HDR untried.

## DLSS 5 Neural Rendering (OptiScaler)

- OptiScaler also hooks Direct3D 12. An add-on that casts every command list ReShade
  gives it to D3D11 freezes the game (this caused the freezes and crashes seen with
  several OptiScaler builds in Watch Dogs). Check `device_api` first. The Watch Dogs
  (since v1.1.0) and AC Syndicate add-ons do; the NFS 2015 add-on does not, and its
  README says to remove OptiScaler.
- RenoDX and OptiScaler's NR together failed in Watch Dogs: NR reported a shader
  that did not compile, because every D3D12 root signature creation failed.
  RenoDX's D3D12 handlers were the cause; a copy of RenoDX patched to ignore D3D12
  devices fixed it, and HDR, NR and DLSS then ran together.
- NFS 2015: the EA app's in-game overlay fights OptiScaler's input hooks (black
  screen, not responding); turn the overlay off.
- Which OptiScaler build works differs per game and was found by trial.

## Developing without restarting the game

`tools/hot-reload` and AC Syndicate's development build: the add-on ReShade loads
is a thin loader (hooks, shader hashes, overlay); the real code is a second DLL
that the loader copies, loads and switches to whenever the file changes. Old
copies stay loaded so nothing points into unmapped code. State that must survive
goes in a struct the loader owns. Changes to the loader still need a restart.

Releases are a single `.addon64`: build the same sources into one DLL.

### Testing without a person

- **Trigger files.** The add-on watches the game folder for a file name
  (`run_perf`, `run_variants`, ...), deletes it and runs the test. The person
  only has to keep the game focused: it pauses otherwise, and Windows gives a
  background game less GPU time, which would falsify speed numbers.
- **Captures.** DLSS input and output (and depth, motion, masks) copied through
  staging textures to raw files; a Python script compares them.
- **Comparing images when the camera sways.** Align 256-pixel tiles by phase
  correlation (FFT) against a native DLAA reference before measuring error,
  fine-detail match and frame-to-frame change. Use a quiet scene: people walking
  through the shot invalidated whole runs.
- **Speed.** Frames per second from the present counter, GPU time of the add-on's
  work from timestamp queries (read a frame later, never waiting), processor time
  of the add-on's draw hook per thread. Several configurations in a row, each
  with a settle time.
- **Reproducing a random bug.** A loop that changes resolution a dozen times,
  takes a picture after each and logs the game's exposure found the exposure bug
  in AC Syndicate, which a person had hit only now and then.

## Rules the add-ons follow

- **Do not force a DLSS preset or model.** The default model is what the add-ons
  are tuned for; when something looks wrong, fix the inputs.
- **Do not patch game code or defeat protection.** Data values only, in the add-on's
  own process, checked before writing.
- **Play offline.** Add-ons in an online game are at the player's own risk.
