# Changelog

## 0.1.0 — 2026-12-21

- First pre-release: DLAA and DLSS Super Resolution for the OpenGL game through
  ReShade, with the D3D11 DLSS evaluation shared through WGL_NV_DX_interop2.
- Camera motion vectors from the SSR pass's matrices, combined in double precision.
- Viewport jitter on every camera-transformed scene draw, including the skin mask
  and the depth pre-pass (fixes hand flicker).
- Super Resolution: full-size grade replay, virtual-texture LOD, skin scattering
  step, shadow resolution caps and lixel scales corrected for the render scale.
- DLSS model selector, sharpening, depth-of-field switch, F8, Enable hotkeys.
- Development builds played at 2560x1440; the exact release binary is unplayed.
