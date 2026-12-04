# AC Syndicate DLSS v1.1.4 — black DLAA output after SR switching

Fixes the reproduced black-world/HUD-only failure after switching from DLSS Performance to DLAA. The captured scene inputs were valid, while all twelve raw DLSS outputs were zero despite successful NGX results. Recreating the feature repeatedly did not recover it; a full NGX session reset did.

Feature replacement now waits for previous GPU evaluations to complete using a nonblocking D3D11 event query. New features request the documented FreeMemOnReleaseFeature hint to avoid reusing retained feature memory. While retirement is pending, the game keeps its original rendering path instead of marking DLSS permanently failed. No retirement query or flush is added to stable gameplay.

The user confirmed the world stayed visible through Performance/DLAA/Performance/DLAA. A final manual capture contains twelve nonblack native-DLAA outputs. Both builds pass; captured-input GPU replay with the disposal changes also passes. Tested at 2560×1440, SDR, updated Ubisoft Connect executable, Smooth Motion off and RenoDX unloaded. This is not a universal fix for every exposure or transition problem.

Includes v1.1.3's updated-build detection, Smooth Motion/jitter stability, native DLAA character vectors and supported HDR-video conversion fixes.

## Install

With the game closed, extract the ZIP beside ACS.exe, obtain nvngx_dlss.dll separately, and select FXAA. Replace our acsdlss.addon64 only. Development users must park/remove acsdlss_core.dll and install the single-file add-on. Optional NVIDIA VSR runtime and its license/notices are included.

## Remaining limits

- Exposure/lighting errors can still occur on some transitions. Switching quality and back may help once gameplay resumes.
- Smooth Motion with the tested RenoDX AnvilNext 2 profile still causes a separate black screen, including without our DLSS add-on. Leave Smooth Motion off with that HDR profile.
- Other GPUs/HDR profiles, all cutscene transitions and third-party NR/Frame Generation remain unverified. Existing ghosting and fine shadow/water shimmer limits remain.
