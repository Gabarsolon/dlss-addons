# Resident Evil 3 (2020), DX11 non-RT (RE Engine)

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
- **Thin fences lost when upscaling:** material samplers have a mip bias of 0 at
  every render scale; swap them after the game binds them.
- **Sharpening before DLSS** (the game's pass or RenoDX's RCAS) is skipped.
- **ReShade passes `UINT64_MAX` as the size** of a whole-buffer update, and the
  immediate context's updates arrive on `update_buffer_region`, not the
  `_command` event.
