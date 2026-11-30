# Watch Dogs DLSS

## 1.2.0 pre-release — 2026-11-30

- Add Windy City II 1.3.0 shader support in DLAA and all SR presets.
- Fix missing HUD/menus in Windy City SR by recognizing its filtered final pass.
- Fix pause-background flicker in DLAA and SR. Normal gameplay jitter resumes
  when the pause grid effect disappears; DLSS remains enabled throughout.
- Default the full-frame stable-DOF history off for Windy City to avoid ghosting.
  Add a separate far-highlight filter for DOF and bloom. Some flicker remains.
- Add the optional, reversible car headlight shadow switch for Windy City II,
  with a preparation tool. Changes apply at the next game launch.
- Add a remembered Enable hotkeys checkbox below Sharpness for F8/F9 and the
  development-only F10 capture. Overlay controls remain available when disabled.
- Recognize the output shaders in the optional Windy City RenoDX compatibility
  preview, preserving the high-resolution HUD in HDR SR.
- Add a development loader and four-frame GPU diagnostics in source builds.
  The player download remains one add-on file, without development capture code.

Validation: repeated live development-core swaps; user-confirmed DLAA/SR HUD,
pause-menu stability, hotkey controls, HDR brightness sliders and restored car
headlight shadows; compiled single-file and development builds; all ten compute
shaders compiled; checked headlight data round-trip and on/off restoration.
The exact standalone release binary has not yet had a separate gameplay session.

Known limits: residual distant-light/bloom flicker, fence shimmer, tyre-text blur,
one tested PC/game build, and unverified combinations of the new RenoDX preview
with OptiScaler Neural Rendering. Fourteen rarer Windy City UI shader variants
are not covered by the RenoDX preview. No reflection/sharpening change was made
for the car-speckle report; the user asked to leave that investigation.

## 1.1.0 — 2026-11-29

HDR integration, remembered quality presets, DOF controls, D3D12 device guards,
and upscaling flicker fixes. See the tagged GitHub release for the original notes.
