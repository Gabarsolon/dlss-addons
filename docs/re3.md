# Resident Evil 3 (2020), DX11 non-RT and DX12 RT (RE Engine)

Add-on: [re3/](../re3/README.md). Everything here was seen on one PC (RTX 5060
Laptop, 2560x1440, Steam `dx11_non-rt`).

## Renderer

- The TAA resolve is a fullscreen pixel shader with named inputs: effect mask,
  depth, colour, history, velocity. DLSS replaces that draw.
- Depth is reversed. Velocity is `R16G16B16A16_SNORM`, previous minus current in
  NDC, stored in **G and B**, and it includes the projection jitter.
- The game jitters only about +-0.25 px (a Halton sequence at half width).
- Camera constants (`SceneInfo`, 512 bytes) are written with
  `UpdateSubresource`. Extra jitter is added there, to `viewProjMat`,
  `viewProjInvMat`, `projElement` and `projInvElements` together.
- Below 100% Image Quality one pass stretches the finished frame to screen size
  after tone mapping and before the HUD.
- The opaque geometry draws never reach ReShade's draw events: `re3_config.ini`
  has `UseVendorExtention=Enable` (NVIDIA multi-draw; the link is likely, not
  proven). A capture lists only about 260 draws, so a viewport offset on draws
  would miss most geometry.

## Met on the way

- **Sharpening artifact found while investigating dim neon:** raw DLAA
  output retained the lights, but the image written back at the TAA pass had
  coloured speckles and dark outlines. Replaying the add-on's old per-channel
  linear-HDR sharpen on the captured output reproduced that pass within about
  0.27 of an 8-bit display step on average. Its permitted overshoot amplified
  extreme neighbouring channel values before bloom and tone mapping. Changed
  the sharpen to luminance adjustment with hue preserved, fading its
  strength around HDR emitters. On the first captured-image replay, three neon regions kept
  their unsharpened luminance energy within 1%. The user tested the revised
  core and reported the original missing glow unchanged, especially the green
  Big Wave neon above the truck. The sharpening change therefore does not
  explain or fix that report; the confirmed exposure fix is described below.
  The user's bloom/highlight-limit and Extra jitter tests did not restore the
  glow. A separate lens-flare target was black in both on/off pass captures;
  its draw parameters matched, so it did not explain this comparison.
  The first luminance-only version was weak because it clipped all local
  extrema back to their neighbours' range. The control now uses stronger
  detail gain and limited luminance-only overshoot, still fading both around
  bright HDR emitters. GPU replay checked distinct output at 0, 0.5 and 1;
  the native-DLAA sign's luminance energy stayed within 1% at 0.5 and 1.
  The user subsequently reported the SR exposure and stronger-sharpness build
  was good in play.
- **Big Wave neon loses intensity with DLAA:** a fully settled native-TAA
  capture showed much more light than the same-frame native draw made while
  DLAA was active. That diagnostic draw inherited the previous DLAA output as
  history, so it was not a settled native reference. A GPU replay of three
  captured DLAA input frames reproduced the loss with independent automatic
  exposure. Supplying the game's exposure restored much of the emissive
  intensity while ordinary road lighting changed by about 1%. The checked TAA
  vertex shader (`3f48df32`) reads a raw WhitePt buffer at VS t0 and multiplies
  its first float by the adjustment in VS cb1 (or uses just the adjustment when
  native auto exposure is off). In this scene the product was about 0.0883891.
  Native DLAA now prepares that value into a 1x1 R32_FLOAT texture on the GPU
  and supplies it to NGX, disabling NGX's separate exposure estimate. Missing
  or unsupported bindings keep the previous automatic exposure path. Super
  Resolution uses a separate unit-exposure path, described below. The new GPU preparation/evaluation path matched
  the replay using an explicitly supplied exposure. The live log confirmed
  native 2560x1440 DLAA with the default model and game exposure, and the user
  confirmed that the missing neon glow was fixed. This confirms the reported
  scene in native DLAA; other scenes and graphics-option combinations have not
  been checked for this change. No new preset/model is forced. The replay and
  captured game data stay outside the repository.
- **Residual highlights brighter than native TAA after the exposure fix:**
  the user subsequently reported this in both DLAA and SR, with Highlight
  limit disabled. The exposure fix restored previously suppressed glow; that
  confirmation did not establish parity with native TAA's highlight response.
  A controlled native-resolution pair with Sharpness 0, Extra jitter off and
  Highlight limit 0 had nearly identical source radiance, but DLAA produced
  about twice the mean radiance in the Big Wave/circular-neon regions. The
  road differed about 6%, so a whole-frame brightness multiplier would not
  target the discrepancy correctly.
  An offline replay of the unmodified native TAA shaders on the same captured
  inputs isolated a major contributing mechanism: the native resolve compresses
  exposed HDR before history blending/clipping, then expands it. Changing only
  its pre-tonemap compression parameter to zero in the standalone replay raised
  Big Wave mean radiance from about 0.564 to 3.519 and circular-neon radiance
  from 0.122 to 0.566; road radiance stayed 0.210. DLSS K on the same replay
  inputs produced about 1.248/0.237 in those neon regions. The replay repeats
  three captured samples rather than the game's full live history, so it
  isolates the compression effect rather than reproducing every native pixel.
  This is a remaining highlight-filtering mismatch, not evidence that restoring
  exposure alone matches native TAA. In SR the pre-post TAA pass-through also
  lets unfiltered subpixel peaks reach effects/bloom. The existing Highlight
  limit is a coarse absolute ceiling, not the native exposure-dependent
  temporal response. No rendering change was made during this investigation;
  game shader/data files and the replay remain outside git.
- **Soft neon and lost glow during highlight correction.** Blending in a
  separate native TAA history met the initial energy and variance targets but
  blurred the letters. In SR this also overwrote reconstructed detail with an
  enlarged render-size image. Replacing that blend with a 5x5 energy ratio
  restored sharpness but dimmed the halo whenever a bright sample fell inside
  the window. Both approaches were rejected in play and removed.
  The current path compresses individual peaks in the existing pre-bloom blit.
  It uses the brightest exposed RGB channel to calculate a common gain. Using
  luminance for this step left the blue and pink circular neon too bright.
  Raw SR samples and resolved DLAA pixels have different distributions, so
  they use different curves. The manual luminance cap stays independent.
  Compare the final back buffer as well as the pre-bloom signal. Check the
  tube, surrounding glow, edge contrast and frame-to-frame changes separately.
  Small variation in a region's mean can hide shimmer on individual pixels.
- **Sharp letters with too little glow in DLAA and SR.** After removing the
  TAA blend, the immediate fringe around Big Wave was dimmer even though
  region averages looked bright. In the first ring outside the tubes, the
  shortfall was 18% in DLAA and 33% in Quality. The display shader now gathers
  bounded light from neighbouring reconstructed samples into darker pixels.
  It uses scene exposure in DLAA and unit exposure on the processed SR input.
  It runs outside DLSS history, follows Bloom independently of Sharpness and
  skips the encoded upscale path with HUD.
  In the first fringe test at 2560x1440 with the default model, Extra jitter on, Sharpness 0.5 and
  manual limit off, ten back-buffer samples per mode were compared with six
  TAA samples. After aligning the sign, threshold each frame separately and
  measure the first ring (1 to less than 1.9 pixels from a bright pixel).
  Big Wave reached 96% of TAA in DLAA, 93% in Quality and Balanced, 91% in
  Performance and 98% in Ultra Performance. Mean absolute vertical differences
  remained higher than TAA in every mode. The circular sign's mean brightness
  varied by 0.5% in Ultra Performance (standard deviation divided by mean).
  These short samples with slight camera drift cannot rule out individual
  shimmering pixels or establish stability in motion. Other scenes and
  independent Game/UI Brightness changes remain unverified.
- **Free Delivery, Toy Uncle and yellow facade too dim.** The first per-pixel
  curve treated whole emissive strokes like isolated spikes. Toy Uncle's peak
  red channel before post effects fell from about 52 to 10 in DLAA. At
  1706x960 the yellow facade peaked around 71 after TAA but only 19 after the
  SR pass-through. The blit now uses a 3x3 neighbourhood of compressed RGB
  samples to relax the ceiling on supported highlights. The current pixel
  supplies the colour. Raw SR gives the centre extra weight for thin strokes.
  The display shader allows a little more spill around bright SR edges.
  For the matched Quality test, both TAA and SR inputs were verified at
  1706x960 with 2560x1440 output. In ten back-buffer samples the yellow patch
  averaged about 95% of the TAA crop's brightest-channel signal, up from 73%.
  Toy Uncle's peak recovered, but the immediate fringe still averaged roughly
  22% below the softer TAA upscale. Free Delivery was partly obscured by hair.
  In DLAA against full-resolution TAA, Toy Uncle and Free Delivery reached
  about 86% and 93% of their respective crop means. The circular neon's mean
  varied by about 0.5% in ten Ultra Performance samples. No moving-camera
  comparison or HDR slider sweep was made. These are scene-specific checks.
- **SR frame cost.** In the neon street scene at 2560x1440 on an RTX 5060
  Laptop GPU, Quality rendered at 1706x960 using the player's model K,
  Sharpness 0.5, Bloom, Extra jitter and lens distortion. Temporary D3D11
  timestamp queries read back asynchronously gave these median costs in ms.
  Quality used 1,804 frames before and 659 after, excluding transitions and
  capture stalls. Laptop clocks varied between runs.

  | GPU work | Before | After |
  |---|---:|---:|
  | NVIDIA reconstruction | 2.227 | 2.210 |
  | Sharpening and glow | 0.310 | 0.167 |
  | Original upscale plus final colour and depth | 0.240 | 0.164 |
  | Early input preparation | 0.073 | 0.055 |
  | Exposure, highlight pass and sharpening bypass | 0.052 | 0.055 |

  SR packs only motion and depth during play. Captures still pack HDR colour
  for diagnostics. A conservative group test covers the glow taps, including
  their bilinear footprints. The pre-HUD upscale can write game depth together
  with final colour if depth always passes, writes are enabled and stencil is
  off. Other states use the original draw. Three frames per SR preset matched
  both original depth and final colour bit for bit. The display shader also
  matched in DLAA. Average frame time in Quality fell from 8.46 to 8.20 ms,
  Performance from 7.38 to 7.14 and Ultra Performance from 6.51 to 6.24.
  These are short scene measurements. Bright scenes can skip less glow work.
- **Super Resolution exposure handling:**
  the checked Quality capture uses `aff99b25` before HUD/output encoding, with
  a 1706x960 R11G11B10_FLOAT processed scene and 2560x1440 output. Exposure and
  tone mapping have already run there, so reusing raw-scene exposure would
  apply it twice. GPU replay with fixed exposure 1 instead of NGX auto exposure
  increased the green tube signal about 29-34% across three samples while road
  luminance changed about 1%. Both accepted upscale entry points now supply
  unit exposure through the existing GPU preparation path. Quality and
  Performance (1280x720 to 2560x1440) replay evaluations passed; the GPU unit
  texture was exactly 1 and Quality colour output matched the independently
  supplied unit-exposure reference. Live logs confirmed Quality and Ultra
  Performance using unit exposure; the user subsequently reported the SR
  exposure/sharpness build was good in play.
  The final, encoded-frame upscale path, other graphics-option combinations,
  and independent Game/UI Brightness changes have not been verified for this
  change. The existing final-path/HUD limitation still applies.
- **Reflections/effects disappear under broad texture mip bias:** the user
  reports that `Repeating trilinear only` restores effects missing under other
  sampler targets. This implicates the anisotropic branch of the broad sampler
  filter, but the affected reflection reads have not been isolated by pass.
  Version 0.1.3 defaults to `Repeating trilinear only` (target 2). The
  overlay writes the key only on a selection change. Upgrades with no saved
  target therefore pick up the default. The package does not ship an INI.
- **Selective mip-bias investigation after 0.1.3:** the user confirmed that the
  first sampler/resource classifier improved fences, but still changed the sheen
  on the truck and the black garbage bag beside the bicycle. Protecting reflection
  resources alone was insufficient. Captured resource bindings show material
  samplers shared between BaseMetalMap, NormalRoughnessMap and
  AlphaTranslucentOcclusionSSSMap. Treating every static 2D texture as a candidate
  also affects material lighting inputs. These observations identify a limitation
  of the first classifier. They do not prove which draw produced every reported
  visual difference.
  The revised fourth target creates a private pixel shader for supported alpha
  tests. Recognised opacity reads use separate sampler slots in a duplicated
  calculation before the last discard. Native registers retain their original
  samples and continue to feed all material outputs. Only discard uses the
  duplicated result. This also avoids changing packed metalness, translucency,
  occlusion and SSS values. BaseMetalMap colour is left alone because it also
  influences metallic reflections. Unknown opacity layouts, subroutines, excess
  register requirements and unsupported operations fall back to the original
  shader. Driver shader creation must succeed before a rewrite is used.
  The core retains original shader identity for existing pass detection, restores
  shaders and samplers on disable/unload and retains sampler variants across
  settings changes so saved state can be resolved back to its original sampler.
  Shader bytecode is retained in process for lazy analysis and rewriting. It is
  never included in the repository or release packages.
  Offline tests verify changed alpha-test coverage with identical native material
  and lighting values in the retained pixel, including a shared sampler and
  packed texture. Original and rewritten shader selection, identity, disable,
  unload, rebinding retained sampler variants, new bias strength, reset, deferred
  contexts, command playback and COM ownership pass. All 1,766 captured shader
  checksums matched recomputation. The first alpha-test rewrite validated 325
  captured shaders on WARP. Stricter unsupported-operation handling is checked
  separately. These checks validate the mechanism, and cannot establish the
  appearance or performance of a particular RE3 material.
  Local A/B captures covered Balanced at 1484x835 reconstructed to 2560x1440,
  model K, sharpness 0.5 and extra jitter enabled. Bias was alternated through a
  development-only trigger and restored to the saved disabled state after each
  sequence. Captures contain animated light, fire and character changes, so whole
  image differences do not isolate reflection correctness. Truck/front and bag
  crops were inspected. The centre fence still lost its diamonds: its shader
  samples a separate opacity map with a bilinear sampler and branches around the
  discard. Covering both (bilinear point-mip opacity samplers, and a branch whose
  whole body is the discard) fixed it, and the user confirmed the result in play.
  0.1.4 ships this as the default (target 3). Cost, measured
  after the release (RTX 5060 Laptop, 2560x1440, camera still, four 600-frame
  turns per mode, frame times from a development core), mean frame time off
  / trilinear / selective: Quality 8.65 / 8.76 / 8.80 ms, Performance 7.51 / 7.45
  / 7.74 ms. Time in the bind callbacks, summed over threads, was about 0.44 ms a
  frame for off and trilinear and 1.24 ms for selective (about 6,000 calls).
  F11 now records the mip checkbox, target, bias offset, test sampler mask, scale,
  model and sharpness, plus geometry SRVs, texture flags and sampler settings.
  Development mip-test triggers honour Enable hotkeys. Host API version 4 was
  installed once with the game closed. Later revisions were core-only hot swaps.
  Streaming, RenoDX interaction, shader
  branching corner cases and real in-game cost still need verification.
- **Distant circular neon flickers in Ultra Performance:** the user captured
  the issue and suspects the Highlight limit control; DLAA looked fine.
  This association has not been independently verified. In the current core,
  the control clamps DLAA's prepared colour and SR's pass-through colour
  before post effects/bloom. It is not limited to SR. Very low limits also
  reduce real emissive light intensity.
- **Performance appears crisper than Quality on bicycle detail:** the two
  captures had identical projection jitter phase values in render-pixel
  units. Their mip-bias compensation differs as designed (about -1.09 for
  Quality and -1.50 for Performance with the saved extra bias -0.5). These
  captures do not establish which part of the apparent detail comes from
  texture filtering, DLSS reconstruction or aliasing. No jitter strength or
  preset/model was changed to address the sharpness report.
- **Soft, distorted result in Super Resolution:** the game's lens distortion runs
  in the tone mapping pass, up to 17 render pixels at the sides, while depth and
  motion stay unwarped. Found by comparing dumped images of the raw frame and the
  DLSS input. Fix: clear the distortion bit for that draw and warp DLSS's output
  (the fix itself is not yet confirmed in play).
- **Things missing at low render resolution, with or without the add-on:** flames
  behind the fence, distant figures behind it and a contact shadow vanish at
  50% Image Quality, and also at a native 1280x720 output with Image Quality at
  100%. So the engine decides by render pixel count. With the camera still the
  visible draw list is identical at both scales (261 draws), so the decision is
  made before submission, out of ReShade's sight. A pass dump (F12) of the same frame at
  both scales shows the fire effect polygon draws and a 21,246-vertex mesh differing, and
  flames fade back in over about a second when going back to 100%. Everything the game's
  managed scripts expose was identical at 100%, 50% and 33%: all plain fields of the first
  instance of 193 effect, post-effect, light, render and camera component types, the
  per-instance state of 153 effect objects, and the two quality balancers
  (`offline.qc.Gpu/CpuQualityPerformanceBalancer`: borders 30/28 and 24/22.5, counters 0,
  no triggers). So the decision is in native renderer code, below what REFramework Lua can
  reach. Not the cause: SSAO (full
  resolution, pixel radius, 10x intensity changed nothing visible), `ImageQualityRate`
  neighbours in `RenderConfig`, or `SceneInfo` culling constants (identical at all
  scales). `via.effect.QualitySettings` and `via.render.GlobalLodSettings` cannot
  be read from REFramework Lua (access violation). Open: engine LOD and culling by
  projected size. A fix would need changing game code, so Quality or Balanced
  presets are the practical answer.
- **Super Resolution did nothing with the game's own Image Quality:** when the
  scale comes from the REFramework script the upscale draw is `aff99b25` (source
  in `t1`, before the HUD). When it comes from the game's option, the upscale is a
  later pass `42caa465` (source in `t0`, after tone mapping and HUD), so the
  add-on never saw its pass and left the game's TAA running ("waiting for the
  upscale pass"). Both are accepted now; DLSS in the second case sees the
  finished picture, HUD included (not judged in play). RenoDX was loaded in both
  captures and does not mention `42caa465`, so it is not the cause.
- **Bloom:** its chain (bright pass `eb1e43cf`, downsamples `f76db36a`, composite
  `629a5b35` at half size) reads the TAA output, so it runs after DLAA as usual.
  With DLAA the highlight energy matched the game's own TAA in a car-light scene
  (within 4%). In Super Resolution at Performance a one-pixel glint on a poster
  swung 16x between frames at render size (peak 115, 29, 458); bloom turned that
  into visible flicker, and the flicker was gone with bloom off. The add-on has a
  **Bloom** switch (skips the composite draw) and a **Highlight limit**, which
  caps the luminance of the TAA input in the pass-through while upscaling.
  Whether the limit helps in play is not confirmed.
- **Cutscenes have no TAA draw** (`ddfad309` never runs), so DLAA and Super
  Resolution cannot run in them; the game's bilinear upscale `aff99b25` shows the
  low resolution frame. The add-on asks the REFramework script for Image Quality
  100% while no TAA draw has been seen for 20 frames, and restores the scale
  when it returns (menus switch too). Depth and velocity do exist in cutscenes
  (motion blur reads them), but there is no jitter; a cutscene DLSS entry point
  was not built.
- **Thin fences lost when upscaling:** material samplers have a mip bias of 0 at
  every render scale; swap them after the game binds them.
- **Sharpening before DLSS** (the game's pass or RenoDX's RCAS) is skipped.
- **ReShade passes `UINT64_MAX` as the size** of a whole-buffer update, and the
  immediate context's updates arrive on `update_buffer_region`, not the
  `_command` event.

## DirectX 12 (ray tracing version)

Measured on the same PC, with RenoDX HDR and REFramework.

- **Soft roads and colour-split edges in Super Resolution:** lens distortion and
  chromatic aberration were still in DLSS's input. The DX11 fix clears a bit in
  `CBControl`, which in DX12 sits in a descriptor table the add-on does not follow, so
  the fix silently never ran. Writing an unused `distortionType` into
  `LensDistortionParam` (a root constant buffer view) does the same. The red/blue split
  in DLSS's input went from about 0.6 px near the edges to 0.01 px.
- **Still soft with HDR off:** SDR uses another tone mapping shader with the same
  bindings. DX11 finds the pass by its bindings, not its hash.
- **Jitter check:** 16 consecutive inputs regressed against the reported jitter gave a
  slope of -1.0 and r2 of 0.98 to 1.00 without frame lag, with extra jitter on.
- **Mip bias applied twice:** ReShade 6.8 sends static samplers through
  `create_sampler` and rebuilds the root signature. Changing them in
  `create_pipeline_layout` as well doubles the bias.
- **Glow around lights flickering for single frames, at random:** extra jitter wrote into
  the wrong constant buffer. `SceneInfo` was recognised in the game's upload memory by its
  screen size at byte 368 and its projection. That memory is reused, so a 16-byte buffer
  bound over the start of an old `SceneInfo` passed too, and the soft bloom's texel size
  got the jitter added. Every light's glow moved sideways at once while the lights stayed
  sharp, already in DLSS's input. Fix: `whole_camera()` requires `viewProjMat` to equal
  view times projection. Found by comparing 16 consecutive inputs and outputs.
- **Borderless HDR:** the game drops HDR unless `GetFullscreenState` says fullscreen.
  Answering TRUE to every caller recurses, because DXGI asks itself inside
  `GetContainingOutput`. Only calls returning into ReShade's module (the game's) get
  the altered answer, and the game's `SetFullscreenState(TRUE)` is swallowed.
