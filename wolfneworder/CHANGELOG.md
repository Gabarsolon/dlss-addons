# Changelog

## 0.1.2 — 2026-12-22

- Motion vectors for moving objects: characters, hands and weapon, doors, vehicles.
  "Object motion vectors" checkbox, on by default.
- Fixed: wrong reflections in Super Resolution, visible as a faint small copy of objects.
- Sharpening defaults to 0.50 on new installs.

## 0.1.1 — 2026-12-22

- Fixed: heavy blur in Super Resolution while depth of field is active. The blit
  that stretches the scene depth obeyed the game's scissor rectangle.
- Fixed: flickering menus. Jitter runs only while DLSS processes frames.
- Fixed: motion vectors off by up to 0.13 px far from a level's origin. The add-on
  inverts the camera matrix itself, in double precision.
- Fixed: a failed DLSS start left jitter and the lower render resolution on.
- MSAA (`r_multiSamples`) is set to 0 while DLSS is on, with a warning in the panel.
- OptiScaler menu window, only when OptiScaler is installed.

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
