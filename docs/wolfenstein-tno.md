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
