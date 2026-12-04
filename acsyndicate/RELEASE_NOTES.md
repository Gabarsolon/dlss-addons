# AC Syndicate DLSS v1.1.3 — updated builds and Smooth Motion stability

This release recognizes the updated Ubisoft Connect executable and fixes scene/camera frame counting with NVIDIA Smooth Motion. Generated presentations no longer repeatedly reset DLSS history, and camera uploads use the scene frame published by immediate-context draws rather than a stale thread-local counter.

The user confirmed working preset selection, correct image/HUD, working Smooth Motion frame-rate increase, and stable DLAA and DLSS Performance with Extra Jitter enabled on the updated Ubisoft build at 2560×1440. Other unfamiliar builds can calibrate through actual in-game resolution changes; ambiguous candidates remain disabled.

Also includes the previously tested character vectors in native DLAA, corrected RenoDX HDR pre-rendered-video conversion around VSR/video DLAA, and additional exposure-transition safeguards. Exposure problems are not universally fixed; if lighting remains incorrect after a quality/scene transition, switch quality and back once gameplay resumes.

## Install

With the game closed, extract the ZIP beside ACS.exe and obtain nvngx_dlss.dll separately from NVIDIA. Select FXAA in the game. Development users must replace the loader with this single-file add-on and park/remove acsdlss_core.dll; never load duplicate add-ons. The ZIP includes the optional NVIDIA VSR runtime and its license/notices.

## Limits

- Smooth Motion with the tested RenoDX AnvilNext 2 profile produces a black screen even with our add-on unloaded. Leave Smooth Motion off when using that HDR profile. This separate conflict is not fixed.
- Smooth Motion testing above used SDR with RenoDX unloaded. Frame pacing and FPS overhead were not benchmarked.
- Lecram Neural Rendering/Frame Generation compatibility, other GPUs and all preset/cinematic combinations are not certified by these tests.
- Existing ghosting, vehicle-vector, fine shadow/water shimmer and shader-coverage limitations remain.

Validation: development and single-file builds, shader compilation, camera-math checks and 50 resolution-lookup checks. The final standalone package receives a separate user launch check before publication.
