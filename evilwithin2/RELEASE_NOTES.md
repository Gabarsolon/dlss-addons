# The Evil Within 2 DLSS 0.1.0 (pre-release)

First release: DLAA and DLSS Super Resolution (Quality, Balanced, Performance,
Ultra Performance) for The Evil Within 2 through ReShade. Replaces the game's
TAA; select TAA in the game.

- Full-resolution bloom and tone mapping after DLSS.
- Extra jitter (on by default), DLSS model choice, sharpening, sparks kept
  bright, F8 toggle.

## Testing

Played during development on one PC (RTX 5060 Laptop, 1440p, Steam version),
mostly Quality and Performance. The single-file release, without the capture and
test tools, was run briefly in DLAA mode.

Not rechecked since the last changes: Balanced and Ultra Performance, flames and
smoke, fire animation. Other resolutions and graphics cards are untested.

## Known limits

- At high frame rates the cost is large (200 FPS TAA against 108 FPS DLSS in one
  Performance-mode scene).
- With SSAO and Extra jitter, some shading near the screen edges is brighter.
