# Wolfenstein: The New Order (2014)

id Tech 5, **OpenGL** (`opengl32.dll` only; no D3D, no Vulkan), x64, Steam build.
ReShade 6.8.0 installed as `opengl32.dll` in the game folder works as an add-on
host. Shaders arrive as readable GLSL 150 source, so ReShade hands the add-on the
text (no disassembly needed). Capture 2026-12-21, Windowed, 2560x1440 (borderless via Borderless Gaming).

## Findings

- ReShade OpenGL: `bind_pipeline` also fires for vertex-array state (handle tag
  `0x8074`, input assembler stage). Only count binds whose stage mask has a shader stage.
- Scene colour and the final composite are RGBA8 (format 28): LDR. Depth is format 45.
  The back buffer is BGRA8 (format 87).
- Frame: depth-only passes (shadow maps), main scene into one colour target + depth,
  small-target bloom/exposure chain (160x120 .. 640x360), final grade pass `a8439887`
  (samples `samp_viewcolormap` + `samp_viewdepthmap`, LUT, grain, overlay), then copy
  `419dac37` to the back buffer and UI.
- **No velocity or history sampler exists** in any captured shader (`samp_*` list). The
  game has no TAA, so motion vectors must be synthesised (camera reprojection from depth
  plus view-projection matrices) and jitter must be injected.
- Uniforms are `_fa_[]` vec4 arrays set with `glUniform*`. ReShade exposes them as
  `push_constants`. The full-screen SSR pass (FS `c038e9ce`) gets one block of at least
  48 words at location 4: words 4..19 map (uv, depth, 1) to world, words 32..47 are the
  world-to-clip rows x, y, z, w. The z row is the w row minus 6: forward z, near plane 6,
  no far plane. DLAA therefore needs SSR on (any quality).
- `samp_viewtargetms` exists but `r_multiSamples` is 0 by default and the menus have no
  AA entry: MSAA is off. The game's own post AA (FS `6d720456`) is part of the skin
  pass and always runs.
- Cvar records match The Evil Within's layout (`r_multiSamples`: default "0", flags
  `00010012`). The DOF cvar is `r_postProcessDofMode` (-1 is off).
- The frame rate is capped at 60 in engine code; no cvar lifts it (`com_fixedTic`,
  `com_syncToTime` exist but are not a limit). Third-party id5Tweaker patches code and
  is not something the add-on does.

## DLAA

- DLSS runs on a private D3D11 device. Game colour and depth are shared with it through
  `WGL_NV_DX_interop2`; a GL pass writes depth and camera motion from the SSR matrices
  (previous frame's world-to-clip). The result is copied back over the grade pass's
  colour input before the grade pass `a8439887` draws.
- The GL function table must be loaded before `wglDXOpenDeviceNV`; a null call there
  crashed the game (the game's own crash handler, no Windows dump).
- Jitter is a fractional viewport offset (`glViewportIndexedf`), applied to every draw
  whose vertex shader transforms by `_va_[` matrices, into a target the size of the
  scene image, until the grade pass. Smaller targets get the offset scaled to their size.
- **Hand flicker** came from draws left unjittered under jittered colour: the depth-only
  pre-pass into the scene depth (no colour target) and the skin SSS mask drawn without
  depth (VS `265a4d8b`/`af361613` into a full-size target). Jittering every
  matrix-transformed draw at scene size fixed it (confirmed in game 2026-12-21). Zeroing
  motion for a guessed viewmodel shader did not help: the hands are not one shader.
- **Shimmer / slight ghosting** (DLAA and SR): the motion vectors were wrong in x. A
  32-frame sequence recording (centre crops of colour input, depth, motion, output and the
  final image, plus jitter and matrices per frame) showed it: the real camera motion was
  about -0.02 px per frame, the vectors said up to +0.4 px, varying every frame, and DLSS
  followed them. The scene's own `_va_[2..5]` matrices equal the SSR ones, and the motion
  recomputed offline from the recorded depth and matrices (double, and float32 emulating
  the shader) was right. The culprit was a per-frame self-test that measured which uv the
  inverse matrix takes: in float precision it gave values like 1.0003 instead of 1, which
  scaled u and shifted motion by up to 0.4 px across 2560 pixels. It now runs in double
  and snaps to 1 or the render fraction. The previous and current matrices are also
  combined in double on the CPU, so the shader never goes through world positions
  thousands of units from the origin. User confirmed the shimmer gone (2026-12-21).
- Tested in game: DLAA runs, jitter, hand flicker fix. Not yet confirmed: sharpening,
  the DOF checkbox, moving objects (motion is camera-only).

## Super Resolution

- The engine has its own resolution scale: `rs_enable`, `rs_forceFractionX`,
  `rs_forceFractionY` (found with `cvar::find_loose`, defaults 0). The add-on writes them
  while an SR mode is on and restores them when it goes off or the core stops. The scene
  then renders into the lower-left render area of the same full-size targets (viewport
  1280x720 in 2560x1440 at 50%), and the final copy `419dac37` stretches that area to the
  back buffer.
- DLSS runs at the grade pass, on the ungraded render area (same inputs as DLAA). The
  output goes into an add-on texture with a full mip chain: the grade blurs (DOF) and
  sharpens with `tex2Dlod` mips of its colour input. The add-on then draws the grade once
  more, at full size into another of its textures, with:
  - render-area inputs stretched to full layout: depth (nearest), glare, post distortion;
  - `_fa_[1].zw` (window texcoord scale) times the render fraction, back to 1 / output size;
  - `_fa_[10].x` (DOF blur size) divided by the render fraction.
  The game's own grade still runs at render size, so exposure and the passes that read
  the graded image keep working. The haze flare `0088d2b1` is added to the full-size image
  the same way (its `_fa_[2].zw` clamp back to the whole image). At the final copy the
  add-on blits its full-size image to the back buffer and skips the game's draw; the UI
  draws over it as before.
- Replays draw one full-screen triangle of the add-on's own through the game's program.
  The game's full-screen quads use client-side indices, so replaying its draw with
  ReShade's `draw_indexed` drew one wrong triangle.
- ReShade reports the add-on's own GL draws (DLSS inputs, replays) to its draw events.
  The replayed grade then reset the recorded render size to the full size, so no scene
  draw matched the jitter rule and SR ran without jitter: stair-stepped edges, dark
  outlines, "painterly" detail. The draw handlers now ignore the add-on's own draws.
- **Duplicate hands in the lower-left** under the engine scale: the SSR trace `c038e9ce`
  discards where nothing reflects, so its target kept the previous frame's skin-pass
  hands, and the composite `bceef930` stretches the whole target over the render area.
  The add-on clears that target before the trace while it scales.
- Texture detail: virtual-texture shaders compute their LOD from screen derivatives times
  `widthInTexels` (a `_fa_[n]` component, parsed from each shader). The add-on multiplies
  it by the render fraction per draw before the grade (and puts it back), a LOD bias of
  log2(fraction) for both sampling and page requests. Writing `vt_lodBias` instead did not
  visibly change detail. `image_lodbias` is an integer cvar and was not used.
- **Faces lost their shadows** at low scales: the engine scales the shadow map resolution
  cap with the render scale (`r_selfShadowResolutionCap`/`r_dimShadowResolutionCap` 2048
  became 688 px maps at a third). The add-on raises both caps by 1 / scale while SR is
  on; captures then show the DLAA sizes again (max 2048) and the user confirmed the face
  shadows up close. Further away they still vanished with the caps alone: map size also
  follows the character's projected size in render pixels times `r_selfShadowLixelScale`
  / `r_dimShadowLixelScale`, so those get 1 / scale as well (user confirmed: shadows stay
  at a distance, 2026-12-21). The lixel scales alone made
  no visible difference in a capture (the shrunken cap limited every map).
  `r_blendLightShadowSizeScaler` is not touched.
- The skin SSS blur (`533bac8f`) steps `_fa_[3].xy` in texture coordinates of the
  full-size target; the add-on scales it by the render fraction per draw (not separately
  confirmed in game). Per-draw uniform patches are put back before the next draw unless
  the game uploaded that uniform itself in between (`push_constants` first = location × 4).
- Checked by screenshot (2026-12-21, one standing scene): Performance close to DLAA
  (edges, faces, rock and hull texture); Quality, Balanced, Ultra performance and the
  model combo create and render. Not yet played: motion, cutscenes, menus while scaled.

## Borderless

Removed from the add-on; use the Borderless Gaming tool. Measured: a focused popup
window exactly covering the monitor turns Windows HDR off; a window 1 px short keeps it.
The game is SDR either way.

## Found after 0.1.0 (2026-12-22)

- **Inverse matrix.** The SSR pass's inverse matrix is not the exact inverse of its world-to-clip
  matrix. Both are floats with translations of thousands of units; in Chapter 12 (16000 units from
  the origin) the round trip was off by up to 0.13 px sideways at 1280 px, in a cycle of 5 frames,
  and the recorded motion carried exactly that error. `reprojection()` now inverts the world-to-clip
  matrix itself in double and does not use the game's inverse, which also removes the uv scale test.
  Checked offline on a recorded sequence; in-game result not yet confirmed on its own.
- **Moving vehicles.** Motion is camera-only, so the cockpit at the start of Chapter 12 gets the
  motion of a static world: about 0.25 px per frame wrong while the aircraft drifts slowly.
- **Depth of field blurred the whole picture with SR** (0.1.0 has this bug), except the part inside
  the render area. The full-size grade replay reads a stretched copy of the depth; the blit that
  makes it obeyed the game's scissor (`0,0 852x479` at a third, logged), so the rest of the copy
  stayed 0, the nearest depth, and got the largest blur. It shows only while the game has depth of
  field active (`_fa_[11].x` not 0), such as aiming in the Chapter 12 cockpit. `stretched()` now
  turns the scissor test off. User confirmed it fixed (2026-12-22).
- **MSAA** (`r_multiSamples` above 0) makes the game use other passes: no grade pass and no camera are
  found and DLSS never starts. id5 Tweaker's default ini forces 2, and the game saves it to
  `wolfConfig.cfg`. The add-on writes 0 while DLSS is on (not yet tested against the tweaker).
- **Jitter without DLSS.** Jitter used to run whenever the add-on was on, so menus flickered. It now
  needs DLSS to have run in the previous frame. A failed DLSS start also restores the render scale.
- **OptiScaler** 0.9.5 as `winmm.dll` intercepts the DLSS call on the private D3D11 device: FSR 3.1
  ran in DLAA and Performance (on an NVIDIA card). Its menu needs a DXGI swapchain, which the
  add-on provides as a separate window when `OptiScaler.ini` is in the game folder. Destroying that window makes OptiScaler think the
  game is quitting, so it is hidden instead.
- Many cutscenes are Bink videos (`base/bink`); DLSS does not run in those.

## Object motion vectors (2026-12-22, after 0.1.1)

- The game sends everything needed to rebuild object motion. Vertex shaders take a per-draw position
  matrix in `_va_[n..n+3]` (n is in the text, `gl_Position.x = dot4( ..., _va_[n ] )`); skinned ones
  also read `matrices_ubo` (binding 0, 768 vec4: 3x4 matrices or dual quaternions) with
  `hardwareSkinning` / `skinOffsets`. The hands and weapon have their own field of view and depth
  range in that matrix. Each mesh has its own index buffer,
  stable between frames. The vertex array is not: meshes with a morph stream (first-person arm and
  hand) alternate between two, so matching on it left the arm without object motion
  (ghosting; fix confirmed by the user, 2026-12-22).
- `objmotion.h`: depth-writing scene draws are noted with their constants (mirrored from
  `push_constants`, whose `first` is the uniform location times 4) and a GPU copy of their bones.
  Before DLSS, moved meshes are drawn into the motion texture with a program generated from the
  game's own vertex shader: `main()` runs on this frame's inputs and, with every constant renamed, on
  last frame's. The fragment shader keeps only pixels whose depth matches the scene depth.
  Copies of one mesh are paired by the nearest world origin.
- Some meshes are triangle strips (index counts that do not divide by 3 give them away). Redrawn as
  lists they fail the depth test, so they had no object motion: the grips and frame of the mounted
  gun in Chapter 12. The draw mode comes from `bind_pipeline_states` (primitive topology). User
  confirmed the fix (2026-12-22).
- Matching meshes by shape alone (count, first, base) is wrong: 11 different distant objects share one
  index count.
- Generated names must not contain two underscores in a row (GL reserves them; `_va_` starts with
  one), and the stored shader text ends in a zero byte that has to go.
- A swap of the development core hung the game once: its cleanup makes GL calls, ReShade raised a
  newly hooked event on the same thread, and that waited for the loader's gate. The loader now
  ignores events raised during its own swap.
- Chapter 12 cockpit: 58 moving meshes a frame, about 0.2 ms of CPU. With it on, the pilot's jacket
  patch is readable at Ultra performance; with camera motion only it smears. User confirmed
  (2026-12-22). Measured on a 32-frame recording: where objects
  move, reprojecting the previous frame is off by 5.9 (of 255) with object vectors and 13.4 with
  camera motion only. Not yet tried with several enemies of
  one type, ragdolls or fast fights. Particles, glass and other draws that do not write depth keep
  camera motion.

## Reflections in Super Resolution (2026-12-22, bug in 0.1.0 and 0.1.1)

The SSR trace `c038e9ce` runs over the full-size target and reads depth, normals and colour at full
texture coordinates, but with the engine's scale the scene only fills the render area. The composite
`bceef930` then shrinks the whole target into the render area. Reflections were computed for the
wrong places, and a copy of reflecting objects at the render scale showed towards the lower-left (a
faint TV screen at one third size). The add-on binds full-layout copies of the
three inputs for the trace (`stretched`), draws it into the render area only, and gives the composite
a full-layout copy of the result. The user confirmed at Ultra performance that the copy is gone and
the reflections are there (2026-12-22).

A first version traced at full size from the enlarged inputs: the copy went away, but so did every
reflection. The trace takes the surface direction from `dFdx`/`dFdy` of the reconstructed position,
and depth enlarged with nearest filtering has equal neighbours, so its test rejected each pixel.
Clearing stale target contents after a size change did not help either.
