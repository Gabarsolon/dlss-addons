# The Evil Within DLSS 1.0.1 — Motion blur off support

The user confirmed DLAA with Motion Blur OFF in the new
hot-swapped development core. The exact single-file package has not been played.

## New in 1.0.1

- **Motion Blur OFF now works.** When the native camera-motion pass is absent,
  camera matrices and scene depth come from the existing lighting/fog passes.
- Retains previous-frame camera data on the GPU and reconstructs motion at the
  final composite. No CPU readback or forced motion-blur setting.
- Prefers the original native camera-motion pass when it is present.
- Resets history after missing camera frames, source changes and size changes.
- Overlay and log identify the motion source. Existing saved settings and the
  requested defaults are preserved: Extra jitter ON at 100%, Particle clarity OFF.

Keep the game's anti-aliasing set to **FXAA**. Motion blur may be on or off.
Install the single `tewdlss.addon64` with the game closed; keep `tewdlss.ini`.
ReShade with full add-on support and `nvngx_dlss.dll` are separate downloads.

## Validation

The blur-off capture showed the native camera-motion shader absent in all three
frames, with identical camera matrices still available in lighting and fog.
The new core was hot-swapped successfully; the user confirmed "DLAA runs with
blur off" after being asked to enable it and move the camera briefly. The log
confirmed lighting/fog camera history and successful DLSS evaluation at 2560x1440.
A later log also recorded evaluation at 852x479 to 2560x1440; its image quality
has not been separately confirmed.

An isolated D3D11 helper passed 16 synthetic camera/motion cases on WARP and the
NVIDIA GPU, including rotation, translation, nonzero jitter, missing frames,
resolution changes and different source-buffer sizes. It exercised the actual
GPU copies and unchanged motion shader; maximum motion error against an
independent CPU reference was below 0.000007 pixels. The D3D11 debug layer was
unavailable. The release build and all four HLSL shaders compile.

## Known limits

- Camera-only motion vectors: moving characters/effects can ghost.
- The 8-bit input and existing post-processing order are unchanged.
- Long sessions, repeated blur/scale/model switching, all quality presets,
  cutscenes, other resolutions/GPUs and HDR interoperability remain unverified.
- A prior crash while changing motion blur surfaced as corrupted heap state in
  a game allocation. Its cause is unresolved; this update does not claim to fix it.
- The previous memory-growth workaround remains included. Long-session stability
  and the remaining FPS/GPU-utilization bottleneck are not established.

No capture tools, benchmark polling, vendor runtimes, SDK files, game shader
bytecode or user configuration is bundled. See [INSTALL.txt](INSTALL.txt).
