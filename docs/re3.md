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
- The opaque geometry draws never reach ReShade's draw events (suspected: vendor
  multi-draw), so a viewport offset on draws would miss it.

## Met on the way

- **Soft, distorted result in Super Resolution:** the game's lens distortion runs
  in the tone mapping pass, up to 17 render pixels at the sides, while depth and
  motion stay unwarped. Found by comparing dumped images of the raw frame and the
  DLSS input. Fix: clear the distortion bit for that draw and warp DLSS's output
  (the fix itself is not yet confirmed in play).
- **Thin fences lost when upscaling:** material samplers have a mip bias of 0 at
  every render scale; swap them after the game binds them.
- **Sharpening before DLSS** (the game's pass or RenoDX's RCAS) is skipped.
- **ReShade passes `UINT64_MAX` as the size** of a whole-buffer update, and the
  immediate context's updates arrive on `update_buffer_region`, not the
  `_command` event.
