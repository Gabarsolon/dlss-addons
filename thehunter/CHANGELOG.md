# Changelog

## 1.0.0 — 2026-12-02

- Native DLAA using the game's own TAA jitter, velocity and depth.
- DLSS Super Resolution using the engine's FSR scaling and a native-resolution
  output before HUD composition.
- Optional render-scale overrides: DLAA, Quality, Balanced, Performance and
  Ultra Performance, including a verified 853×480 input at 1440p output.
- Persistent sharpening, model selection, main switch and Enable hotkeys control.
- A 0–100 sharpening slider controls DLSS output or game TAA/FSR sharpening when
  DLSS is disabled, replacing repeated game-menu button presses.
- Single-file release; hot swapping and manual diagnostics remain development
  features.

Verified locally on the Epic build at 2560×1440. Broader animation coverage,
scope/binocular transitions, other builds and controlled FPS results remain
untested.
