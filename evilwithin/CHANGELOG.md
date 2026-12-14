# Changelog

## 1.0.2 — 2026-12-14

- Run DLAA and Super Resolution with the game's post effects off (`r_skipGlare 1`,
  as set by "no post processing" config edits). 1.0.1 never evaluated then.
- New **Disable game post effects** checkbox, off by default, applied live.
- User-confirmed in the development build; exact release binary unplayed.

## 1.0.1 — 2026-12-11

- Support motion blur OFF through lighting/fog camera history on the GPU.
- Preserve the native motion path when available and reset history across gaps,
  source changes and size changes. The overlay/log identifies the motion source.
- User-confirmed in the development core; exact single-file package unplayed.
- No settings reset and no change to the requested jitter/Particle clarity defaults.

## 1.0.0 — 2026-12-10

- Initial DLAA and DLSS Super Resolution package for The Evil Within (2014).
- Single-file release build excludes development captures and benchmark polling.
- Camera-derived motion vectors, matched extra viewport jitter and DLSS jitter.
- Output sharpness, Particle clarity, model selection and upscaling mip bias.
- Render scale presets, optional borderless mode, vsync control and F8 toggle.
- Fix accumulating ReShade pipeline-destruction callbacks by tracking shader
  lifetime with one private COM tag per shader.
- Fix sampler references retained when clamping produces an unchanged descriptor.
- Default Extra jitter to on at 100% and Particle clarity to off, as requested.
- Remove diagnostic automatic shutoff. Preserve saved settings.

The user confirmed the exact release binary works. Long sessions remain
unverified. Motion blur OFF is unsupported; keep motion blur ON.
