# Changelog

## 0.1.0 — 2026-12-31

- First pre-release: DLAA and DLSS Super Resolution for the OpenGL game through
  ReShade, ported from the New Order add-on.
- The camera is read from the world geometry, so Screen Space Reflections can stay off.
- Motion vectors for moving objects: characters, hands and weapon, doors, vehicles.
- The character shadow pass is corrected for the jitter (patches of shadow flashed at
  low render scales).
- Lens flares get an averaged visibility in Super Resolution (they flickered).
- RTX Video Super Resolution for the video cutscenes.
- DLSS model selector, sharpening, depth-of-field switch, F8, Enable hotkeys.
- Development builds played at 2560x1440; the exact release binary is unplayed.
