Adds HDR-aware DLSS Super Resolution for the separate RenoDX theHunter HDR profile. Extended-range float colour is decoded before HDR NGX evaluation and encoded again for game composition. Native/SR selection is independent of the HDR feature flag.

The same 1.0.1 update also strengthens output sharpening: double the filter gain
and bounded edge overshoot make the slider more effective. Zero still bypasses
the pass, HDR values remain unclipped, and the five-sample filter is retained.
The stronger filter was checked in-game. High settings can emphasize noise or
edge halos.

Without the HDR profile, the existing SDR path remains available. No new setting or additional runtime dependency is introduced. Existing scale overrides, sharpening, model selection and optional F8 shortcut are retained.

- Install the single `hunterdlss.addon64` beside `theHunterCotW_F.exe`.
- Keep FXAA+TAA enabled. Obtain `nvngx_dlss.dll` separately from NVIDIA.
- HDR output requires the separate RenoDX theHunter HDR add-on and Windows HDR.
- Development core DLLs and F11 capture tools are excluded.

HDR feature creation/evaluation and the corrected HDR SR image were checked locally at 1440p on the Epic build. The user confirmed the road artifacts and lighting flicker disappeared after the RenoDX resource-phase correction. Other builds, all scope/menu/video transitions and controlled GPU timings still need broader testing.

### Known issue

Some lamp shadows can flicker at reduced render scales, especially Ultra
Performance. The same patch also flickered with the game's original TAA/FSR
at the same resolution and with RenoDX scene upgrades bypassed. The exact
cause remains under investigation: [issue #9](https://github.com/Gabarsolon/dlss-addons/issues/9).
The rejected extra-TAA and shadow-pattern experiments are excluded.

Known moon limitation: DLSS SR can show pixelated moon edges at reduced render
scales. The user reports a smoother moon with native DLAA (100%). This remains
unresolved.
