# Changelog

## 1.0.2 — 2026-12-29

- Fixed a large frame rate loss on AMD graphics cards, present even with DLSS
  switched off. The add-on read back every constant buffer the game uploaded;
  it now reads only the 48 bytes it needs.
- Pre-release: measured in a synthetic test on a Radeon 610M (18.4 ms down to
  0.4 ms per frame for 1000 uploads of 1 KB). Not yet played in the game, nor
  tested on a desktop Radeon or with OptiScaler. DLSS itself still needs an
  NVIDIA RTX card.

## 1.0.1 — 2026-12-02

- Stronger DLSS/DLAA output sharpening: twice the filter gain with bounded edge
  overshoot, preserving HDR range and the zero-strength bypass.

- HDR-aware Super Resolution with the separate RenoDX theHunter HDR profile.
- Preserve extended-range post colour through linear HDR DLSS evaluation and
  encoded float composition, including the final RCAS replacement.
- Separate native/SR path selection from the NGX HDR feature flag.
- HDR remains optional; standalone SDR rendering keeps its existing path.
- Optimized single-file release; hot-swap cores and capture tools are excluded.

Known issue: some lamp shadows can still flicker at low render scales; also
observed with engine TAA/FSR. See [issue #9](https://github.com/Gabarsolon/dlss-addons/issues/9).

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

Known moon limitation: DLSS SR can show pixelated moon edges at reduced render
scales. The user reports a smoother moon with native DLAA (100%). This remains
unresolved.
