# The Evil Within 2 development

Read the root AGENTS.md, README.md and docs/evilwithin2.md.

Current state (2026-12-14): bush flicker and blocky edges were the volumetric
light (haze) map, render size and jittered, added after DLSS; postprocess.h
`smooth_light` fixes them (user: much better). The add-on's own particle and
foliage stabilization (effect_resolve.h, effect_mask.h) is removed: the user saw
it cause the Ultra Performance flicker at the windows beside the front door and
prefers the game without it. It had also carried the fire animation fix, so ask
the user to check fire before calling that solved. All shaders and real NGX mode
checks must pass. Captures remain manual. Install the core, but never launch the
game for them.

- Target is `TEW2.exe`, Direct3D 11, x64. No shader hashes or input layouts from
  the first game are assumed to apply.
- The user launches and closes the game. Never terminate it. Captures are manual.
- Loader/host changes require the game closed. Core changes can reload live:
  `build.bat core`, then `tools/install_dev.ps1 -CoreOnly`.
- The current core is an unreleased native-resolution DLAA prototype. Successful
  evaluation is logged; captures confirm restored lighting and nonzero bloom.
  The user reports remaining flicker after particle/alignment fixes. Capture 7
  confirms matching draw/reported offsets and near-zero stationary camera motion;
  capture 8 locates residual variation in opaque lighting, especially hands.
  The user confirms the flicker stops with extra jitter off. The latest core
  fixes double-corrected depth-blended model rays and missing projection
  consumers; the user reports no visible improvement in captures 11/12.
  Numeric probes locate the largest hand brightness fluctuation at AO application,
  after stable skin scattering. Depth copies alternate each frame: track their
  checked destination at PS ec3e551a before lighting, not only at late TAA.
  This fixes AO camera coverage but alone does not reduce measured variation.
  The current fix changes only HBAO neighbour sampling from point/clamp to
  point/border with far depth 1 while jitter runs: off-screen edge occluders
  caused the large hand fluctuation. (Replaced 2026-12-14: the border sampler
  made screen edges brighter. Native clamp stays and only the outermost AO depth
  texels are averaged over frames, `kStableEdge`; user confirms no hand flicker.) Live regional brightness phase range is
  95.4% lower on the left hand and 83.2% lower on the right. Window variation
  was unchanged in that numeric region. The user now confirms hand flicker is
  gone and the image is stable enough. Further work targets dim highlights/bloom.
  Temporary frozen-input trials are diagnostic only and must never be shipped.
  The newest exposure-input correction uses the checked game RG16F exposure.y
  from the previous completed frame instead of an independent NGX estimate.
  Captures 15/16 confirm the game guide is used (0.8330078125 exactly matches
  exposure.y); the user reports the missing highlight appears fixed. Native/DLAA
  lamp peaks are 0.5234/0.5917 in these separately timed captures. Never describe
  loading/evaluation alone as proof of visually correct rendering.
  SR is now implemented as an unreleased prototype: checked renderer data
  reduces actual scene rendering, NGX resolves to native output, and a bounded
  full-resolution colour/depth bridge preserves later post-processing. Live
  Quality logs confirm 1706x960 -> 2560x1440 and six expanded colour passes;
  Captures 17/18 expose a missed pixel-to-UV transform in the final colour pass
  7301aac6: it uses positiontoviewtexture, not renderpositiontoviewtexture.
  Reflection now recognizes both names and patches only their zw reciprocals.
  The actual captured final shader matches a native full-resolution reference
  at every test pixel on WARP and NVIDIA; corrected in-game visual/HUD/performance
  confirmation is pending. The user confirms this coordinate fix looks better.
  Captures 19 (Quality) and 20 (Ultra Performance) expose bloom widening with
  reduced rendering: retain the native output-based six-level bloom pyramid,
  including extraction, downsampling, Gaussian blur and temporal output/history.
  Reflect source texsize for 92f9235e/443747c6 and bloom texsize for d0f530bf.
  Only d0f530bf t3 may use the previous completed frame's bloom mirror; older or
  unrelated history is not substituted. The mirror count cap is now 24 (17 live),
  with the same 256 MiB aggregate cap. Actual captured convolution shaders give
  identical native-reference pixels across all four modes on WARP and NVIDIA.
  Live Ultra Performance confirms a 1280x720 extraction, 40x22 bottom level and
  640x360 temporal bloom, 23 expanded passes and 81,712,640 owned logical bytes.
  The user now confirms the bloom fix works. Capture 21 reports extra-jitter
  flicker around the house door, especially in Ultra Performance. Scalar probes
  find zero local motion, steady reconstructed opaque colour, and large variation
  in the separate transparent layer. The current fix composes opaque*layer.a +
  layer.rgb in kPrepare and resolves both through DLSS. The final display copy
  must not add transparency again. Original jitter/depth alignment is preserved.
  A private unjittered-transparency trial was reverted; do not ship it. The user
  now confirms the combined resolve fixes flicker, but reports fire animation
  retention in Ultra Performance; explicit K works. Captures 22/23 are both
  Default model, Performance/Ultra Performance respectively. The user also reports
  right-side bush flicker. Timing and optional-mask synthetic trials have no
  effect and are not shipped. Capture 24 is Default/Ultra Performance and confirms
  zero native motion on fire/bush regions despite changing combined colour.
  A motion-estimation attempt (animation_motion.h) never fixed either report in
  play and was removed on 2026-12-13; do not add it back without in-game proof.
  F10 (flicker_test.h) with tools/flicker.py compares settings on the bushes.
  At low SR sizes F11 records full-scene input/motion and three
  resolved_anim outputs within the existing 96 MiB cap; higher sizes retain the
  cropped path. The NGX motion is saved as flow_vectors when the
  complete set fits the same 96 MiB cap. Temporal capture works with jitter off
  as well. Preserve saved model/quality/sharpening/jitter choices and hotkeys.
  Temporal-input captures now save the prepared combined colour under the legacy
  opaque label, with TEMPORAL_COLOR includes_transparency=1. HDR focus stays raw.
  At the user's request, Mode controls actual render resolution even with F8 off.
  F8 switches reconstruction between native TAA and DLSS at that same input size.
  Recent native-TAA observation (g_taa_frame), not successful NGX evaluation,
  keeps render scaling active while disabled. Live off-mode changes confirm
  853x480 -> 1706x960 -> 853x480; F8 on keeps 853x480 in Ultra Performance.
  Saved enabled/mode/model/sharpening/jitter choices remain unchanged. Other graphics-option
  combinations, especially stencil-dependent post passes, are not established.
  Sharpening and explicit model selection are user-authorized; keep Default
  unforced and preserve saved choices. New defaults remain DLAA/Default/0%.
  Never ship private automatic scale-test cores; stop restores owned renderer
  data. Native scene extent changes reset a stale reported jitter offset.
- F11 captures; Enable hotkeys is persistent and disables all keyboard shortcuts.
  Continue tracking releases while disabled. F8 toggles DLAA.
- Extra projection jitter is opt-in/off by default; preserve saved choices.
  The current experiment shifts geometry viewports and patches camera constants
  through GPU copies recorded before each draw. Do not revive the CPU upload-cache
  approach: deferred contexts can have different versions of the same buffer,
  and capture 5 proves its copied geometry constants were unrelated/invalid.
  GPU tests and numeric lighting checks do not establish full visual correctness.
  Particle MVP rows can be x,y,w,z: identify viewport-shifted geometry without
  assuming row order, and align the separate transparent layer after DLAA.
  VS 811b0f06/27e099c6 derive ray varyings from their own unshifted MVP clip
  position. When their viewport is shifted, keep that inverse matrix unchanged;
  correcting it again double-shifts the reconstructed ray. Projected draws that
  read scene depth can need jitter even without the main scene DSV bound.
  GPU particle collision reads scene depth at t9; inspect all relevant SRVs,
  and correct forward projection in its PS together with the inverse matrix.
- Keep shader bytecode, disassembly, captures and local scanner/test artifacts
  out of git. Shader lifetime uses deduplicated private COM tags, never the
  global ReShade destroy_pipeline listener that caused RAM growth in TEW1.
- Captures export metadata, shader bytecode and up to 64 MiB of staged constants.
  Texture staging shares one 96 MiB cap. Default HDR focus records first-frame
  central-half opaque/layer/native/DLAA outputs, highlight and tonemap inputs,
  bloom and native/DLAA exposure, including with DLAA off. Labels are 24 bytes.
  Enable Capture temporal inputs to restore the older replay focus: DLAA+extra
  jitter exports three central-half opaque/motion pairs plus first-frame bloom;
  DLAA off exports native motion for three frames. Captures remain manual.
