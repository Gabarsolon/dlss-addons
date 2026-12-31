# Wolfenstein: The Old Blood (2015)

Same engine as The New Order (id Tech 5, OpenGL, x64, Steam build), so
[wolfenstein-tno.md](wolfenstein-tno.md) applies unless noted here. The add-on in `wolfoldblood/`
is a port of `wolfneworder/`.

**State (2026-12-24): the user finds DLAA, Super Resolution and object motion good, and confirmed
the shadow fix below. 0.1.0 was packaged on 2026-12-31 as a pre-release; that exact build is unplayed.**

## From the files, without running the game

- `WolfOldBlood_x64.exe` imports `opengl32.dll`; no D3D or Vulkan DLL name is in it.
- The names of these variables exist: `rs_enable`, `rs_forceFractionX/Y`, `r_multiSamples`,
  `r_postProcessDofMode`, `r_screenSpaceReflections`, `r_selfShadowLixelScale`,
  `r_dimShadowLixelScale`. Their records are not in the file's `.data`, so the layout can only be
  checked in the running game.
- `r_selfShadowResolutionCap` and `r_dimShadowResolutionCap` do **not** exist. There are
  `r_dimShadowCapFactor`, `r_dimShadowQuality`, `r_selfShadowQuality` and `r_*ShadowDensity` instead.
  The New Order's fix for face shadows in Super Resolution needs a new look here.
- Shader text is packed in the resource files; pass hashes have to come from a capture.

## Pass recognition

The core first tries The New Order's shader hashes, then the samplers a full-screen shader reads
(depth + normal + `samp_viewtarget` is the SSR trace, depth + colour + glare the grade). A trace found
by samplers is used for the camera only if its two matrices are each other's inverse. `wobdlaa.log`
names every pass found and how.

## From the first capture (2026-12-24, 2560x1440, reflections off)

- Same text as The New Order: SSR trace `c038e9ce`, SSR composite `bceef930`, haze flare `0088d2b1`,
  final copy `419dac37`, world vertex shader `d8b11a86`.
- The grade is `cf541362` here. It reads the same colour, depth, glare and distortion samplers, and
  `_fa_[1].zw` (window scale) and `_fa_[10].x` (depth of field blur size) mean the same. New: a radial
  blur (`_fa_[12..15]`, centre in `_fa_[14].xy`) that Super Resolution may have to correct. `6b40e27e`
  and `0b5a093c` also match the grade's samplers but were not in the captured frame.
- Screen Space Reflections are on only in the Ultra preset, and the video menu has MSAA (High 4x,
  Ultra 8x). MSAA must be off for the add-on.
- **Camera without reflections.** `d8b11a86` gets its 11 `_va_` constants in one upload: `_va_[2..5]`
  is object to clip, `_va_[7..9]` object to world. All 634 world draws of the frame had an identity
  object matrix and one shared clip matrix, so the add-on takes the camera from the first such draw
  into the full scene image. The SSR constants are only the fallback. The New Order has the same
  shader, so this could remove its reflections requirement too (not tried there).
- The development log grew to 728 MB: a capture taken while DLSS was not running left the per-draw
  explanation on, because only the object replay cleared it. It is now cleared every frame.

## Object motion

- Skinned meshes (hands, characters; VS `c237960c`, `35b28aca`, `3d08a286`) got no object motion at
  first: the bone block `matrices_ubo` is at uniform buffer slot 3, not 0 as in The New Order. The
  add-on now asks the linked program for the slot and block size. The log then shows their motion
  programs built; the effect on ghosting is not confirmed by the user yet (2026-12-24).

The user confirmed the object motion works (2026-12-24).

## Shadow patches flashing on characters (2026-12-24)

At Ultra performance, patches of shadow appeared on a guard's straps for single frames. Characters
receive their own "dim shadow": pass `8428b2c8` rebuilds each pixel's position from the scene depth and
`gl_FragCoord` and compares it with a 512x512 shadow map. The depth is jittered and the screen position
is not, so the position was up to half a render pixel off, differently every frame.

Counted on 32-frame recordings of one standing scene (6x8 px blocks that jump for one frame and
return): with jitter 3 to 7 frames of 30 had a jump, up to 86 of 255 levels; with jitter 0 none; at
DLAA nearly none. The lixel scales made no difference. The fix subtracts the jitter from the offset of
that coordinate (a `_fa_[n].xy` whose index is parsed from the shader text), also for the fog pass
`35c0528d`. After it, five
recordings had no jump above 13 levels, one frame in all; five recordings without it, alternated in the
same scene, each had several. The New Order has the same jitter method and may have the same fault; not
checked there.

## Slight jaggedness while the camera moves (2026-12-24)

The user sees it only with camera movement; the game's idle sway already moves the view 0.1 to 0.4 px a
frame. Checked on 32-frame recordings at DLAA: the reported jitter matches the input, and the motion
vectors match the measured movement (0.01 px rms vertically, output against output). DLSS output is
close to a supersampled image built from the jittered inputs; the rest is on thin high-contrast edges.
Jitter patterns of 8, 16 and 32 steps and models J, K, L and M showed no improvement over the defaults
(edge crawl followed the camera speed). So no input fault was found and nothing was changed for it.

The grade's far depth of field (`dof` 0.1 beyond 5478 units) runs after DLSS and softens the distance;
the final image had about 30% less fine contrast than the DLSS output.

## Sharpening

Same filter as The New Order, default 0.50. A stronger one (brightness only, 3x3 kernel, up to three
times the gain, less on hard edges) was tried on 2026-12-24 and taken out: the user preferred this one.

## Black picture with Super Resolution (2026-12-24, fixed)

With SR in a chapter 8 room only the reticle and menus were left on a black screen, while the DLSS output
was fine. The haze flare's blur step (`5b82374c`, 320x180) samples `samp_hazeflaremap` like the pass
that adds the flare (`0088d2b1`), so matching by sampler name took it for that pass and replayed it,
unblended, over the finished image. The replay now also requires the full-size target. It showed only
where the level uses haze flare, and only with SR. The New Order matches this pass by hash only.

## Lens flares flicker with Super Resolution (2026-12-24, fixed)

A lantern's glow and rays jumped between two strengths every few frames at SR Quality with the camera
still; DLAA and the add-on off were steady. The engine shows a flare as strongly as the number of
samples of a small quad at the light that pass the depth test (`8fcaad94`, `GL_SAMPLES_PASSED`, read two
to three frames later, about 80 quads a frame). At 0.667 the lantern's quad is about 10 samples, and the
jitter hid or showed rows of it: 9, 1, 10, 2. With jitter 0 the jumps nearly stopped (1 and 3 in 32
frames against 12 and 13).

`src/flares.h` gives the engine the average of the last 9 counts: it fills the engine's query with that
many samples, ends it, and starts a query of its own that takes the quad. Lights are recognised by world
position, since their order in the frame and their query names change. It runs only with SR and jitter.
Measured on two 32-frame recordings each (jumps above 12 levels): Quality 15 and 17 without, 0 and 0
with; Ultra performance 2 and 2 without, 0 and 0 with. A flare now takes up to 9 frames longer to appear
or disappear behind something. Development command `flares 0|1`; recordings also write `queries.txt`
(every draw inside an occlusion query, with its result). The New Order may have the same fault; not checked.

## RTX Video Super Resolution for the videos (2026-12-24)

All 19 videos are Bink 2, 1920x1080 at 30 fps. The game draws one full-screen quad to the back buffer
(vertex shader `7a97c7d4`, fragment shader `74af5057`: samplers `samp_binky`, `samp_binkcr`,
`samp_binkcb`, planes 1088 high of which 1080 are shown, gamma from `_fa_[0].x`), then the text.
`src/video.h` converts the planes to RGB at 1920x1080 on the shared D3D11 device, runs VSR to the size
of the picture on screen, and writes the result as three R16 planes that replace the game's textures for
that one draw. Position, gamma and text stay the game's. The plane height is rounded (1451 for 1440),
which moves the picture by up to a third of a pixel at one edge.

Controls: checkbox and quality list in the overlay, on at Medium by default (`VideoVSR`,
`VideoVSRQuality`), independent of F8. Building it needs `RTX_VIDEO_SDK` set to the RTX Video SDK 1.1
`sdk` folder; without it the add-on builds without VSR. `nvngx_vsr.dll` must be next to the game, and a
release has to ship it with NVIDIA's license, as Syndicate's does (`tools/package_release.py` adds both). Development commands: `vsr 0..4`,
`vsrdump` (one frame before and after, plus the screen), `findfs <text>` (shaders containing a text).

Checked in the game on a cutscene at 1440p, one frame each at Medium, Ultra and Low: VSR keeps the
video's colours (mean difference from a bicubic enlargement 0.3 to 0.5 of 255 after a slight blur), and
the screen equals the VSR picture with the game's gamma (1.08) to 0.3 of 255 on average. Subtitles are
drawn over it untouched. Fine detail against bicubic, different frames: Low 1.1x, Medium 1.4x, Ultra
2.2x. The game showed 30 fps, the videos' own rate. Not checked: GPU cost, other resolutions and aspect
ratios.
