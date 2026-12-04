# Changelog

1.1.4
- Fixes a reproduced black-world/HUD-only output after switching Performance to DLAA.
- Waits nonblockingly for earlier GPU evaluations before releasing a DLSS feature.
- Requests release of cached NGX feature memory during feature disposal.
- Verified two Performance-to-DLAA cycles and twelve nonblack captured output frames in SDR.
- Keeps the existing exposure and RenoDX/Smooth Motion limitations documented.

1.1.3
- Recognizes the updated Ubisoft Connect executable (PE timestamp 0x6932e389, image size 0xA422000).
- Adds checked, read-only calibration for unfamiliar renderer settings layouts.
- Fixes repeated DLSS history resets under Smooth Motion by counting recognized game scene passes.
- Fixes intermittent SR/Extra Jitter instability by advancing camera uploads from an atomic immediate-scene frame.
- Enables character motion vectors in native DLAA; vehicle vectors remain SR-only.
- Corrects supported HDR video processing around VSR and native video DLAA.
- Adds exposure-transition safeguards; exposure remains a known limitation.
- Smooth Motion with the tested RenoDX HDR profile still causes a separate black screen. Use Smooth Motion off with that profile.

1.1.1
- Added RenoDX AnvilNext 2 20250615 gameplay compatibility while keeping FXAA selected for DLSS.
- Fixed the HUD disappearing with RenoDX HDR and DLSS Super Resolution.
- Preserved float HDR values through DLSS output, sharpening and HUD composition.
- Corrected face and building corruption caused by half-float storage of packed RGB8 normals.
- Confirmed the fix in evening and daylight gameplay on the test PC.
- No RenoDX binary was modified; install this update to the DLSS add-on and keep the original HDR add-on.
- Steam preset detection is unchanged; unsupported executable builds still need investigation.
