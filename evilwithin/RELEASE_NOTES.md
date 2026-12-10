# The Evil Within DLSS 1.0.0

**Release 1.0.0.** The user installed the exact release binary and confirmed
that it works on 2026-12-10. This is a basic gameplay confirmation; duration
and mode coverage were not specified.

**Required game settings: FXAA and Motion Blur ON.** DLSS/DLAA does not currently
work with motion blur off.

DLAA and DLSS Super Resolution for The Evil Within (2014), Windows x64,
Direct3D 11, through ReShade with full add-on support.

- Native DLAA, Quality, Balanced, Performance, Ultra Performance and Custom
  render scales, plus the engine's own scale.
- DLSS model selection with the default left to DLSS, output sharpness,
  optional Particle clarity and texture mip bias during upscaling.
- Extra jitter defaults to on at 100%; Particle clarity and Sharpness default
  to off. Existing settings are preserved.
- F8 toggle and persistent Enable hotkeys control.
- Optional borderless window and Disable vsync controls.
- Single `tewdlss.addon64`; no development core DLL or test file polling.
  Capture tools, jitter inversion tests and memory CSV diagnostics are excluded.
- Includes the shader-lifetime fix for rapid RAM growth and a separate fix for
  unchanged, clamped sampler bias retaining references. No automatic shutoff.

## Testing evidence

The user played development and diagnostic standalone builds with DLAA and Super
Resolution at 2560x1440 output, including an Ultra Performance input of 852x479.
The user confirmed the earlier sampler-hook performance improvement and supplied
DLAA/FXAA comparison images. Texture detail with mip bias at Ultra Performance
was also user-confirmed. F8-off tests still had the add-on installed.

The shader-lifetime fix passed isolated reference/lifetime tests and an NVIDIA
D3D11 test using the installed ReShade DLL. In an initial gameplay check,
private memory dropped by approximately 342 MiB over 58 seconds while DLSS
continued evaluating. The user reported the former runaway no longer appeared.
This supports the fix in that observed session, not a long-session guarantee.

The latest diagnostic overlay was captured in game showing DLAA at 2560x1440,
Extra jitter at 100% and Particle clarity at 0. The release build removes test
tools but uses the same rendering code. After installing the exact release
binary, the user confirmed "works fine". Long-session stability and untested
modes remain unverified.

The ZIP and add-on are the same tested files staged on Nexus. The bundled docs
were written before this gameplay check; this dated confirmation supersedes
their earlier release-candidate/unplayed status.

## Known limits

- Camera-only motion vectors; moving characters and effects may ghost.
- DLSS reads the motion-blurred 8-bit scene. Use FXAA and keep motion blur on.
  The user reports that DLSS does not work with motion blur off; it is unsupported.
- The remaining FPS/GPU-utilization limit is unresolved. The earlier standalone
  build did not improve FPS over the development loader in the user's test.
- One early low-scale experiment crashed with heap corruption; the cause remains
  unknown. Do not treat subsequent short runs as proof that all switching is safe.
- Long sessions, repeated scale/model changes, all preset combinations,
  cutscenes, other resolutions/GPUs, borderless handling, non-default DLSS models
  and HDR compatibility have not been comprehensively verified.
- Another add-on using ReShade 6.8's global pipeline-destruction listener could
  still trigger the callback accumulation; this fix removes our subscription.

See [INSTALL.txt](INSTALL.txt). ReShade and `nvngx_dlss.dll` are separate downloads.
No vendor runtime, SDK files, game shader bytecode or user INI is bundled.
