Adds native DLAA and DLSS Super Resolution to theHunter: Call of the Wild.
The add-on uses the game's own TAA jitter, velocity and depth, with the HUD
composed after reconstruction.

- DLAA plus Quality, Balanced, Performance and Ultra Performance scale overrides.
- Ultra Performance verified at 853×480 → 2560×1440.
- A 0–100 sharpening slider for DLSS output or game TAA/FSR when DLSS is off,
  optional DLSS model hints and persistent settings.
- F8 main toggle, with an Enable hotkeys checkbox at the bottom.
- One release `.addon64`; no development loader, core DLL or capture tool needed.

Install ReShade **with full add-on support** for `theHunterCotW_F.exe`, extract
the ZIP beside it, and obtain `nvngx_dlss.dll` separately from
[NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel).
Select **FXAA+TAA** in-game. Open ReShade → Add-ons → theHunter DLSS.

Engine default follows the game's FSR setting; FSR Off selects native DLAA.
The render-scale override recognizes the tested Epic executable. Unknown
versions can use the engine's existing FSR modes instead.

Native DLAA, Performance SR and the Ultra Performance override have been checked
locally at 1440p, including the single-file build, model K/default switching,
disabled hotkeys and sharpening with DLSS on/off. Scope/binocular transitions,
comprehensive animal/foliage motion
coverage, other game builds and controlled FPS gains need further testing. Model
hint support depends on the selected DLSS runtime. This is a regular release.

Requires an NVIDIA RTX GPU, compatible driver and Microsoft Visual C++ x64
runtime. No ReShade, DLSS runtime, SDK or game shader bytecode is bundled.
Source is MIT; this software contains source code provided by NVIDIA Corporation.
