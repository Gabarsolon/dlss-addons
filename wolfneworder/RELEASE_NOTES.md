# Wolfenstein: The New Order DLSS 0.1.0 — first pre-release

DLAA and DLSS Super Resolution for the OpenGL game, as one ReShade add-on. The
development builds were played; the exact single-file package has not been, so
this is a pre-release.

## What it does

- **DLAA** at native resolution, replacing the game's own post anti-aliasing.
- **Super Resolution**: Quality 67%, Balanced 58%, Performance 50%, Ultra
  performance 33%, through the engine's own resolution scale. DLSS runs before
  the colour grade, which is then drawn again at full resolution.
- **DLSS model** selector (Default leaves it to DLSS) and **Sharpening**.
- **Disable depth of field** checkbox.
- In Super Resolution, texture detail and character shadow-map sizes are kept at
  the output resolution's level.
- **F8** toggle and an **Enable hotkeys** checkbox.

## Requirements

ReShade with full add-on support (OpenGL), `nvngx_dlss.dll` from NVIDIA, an RTX
GPU, and **Screen Space Reflections on** in the game: the camera is read from
that pass. See [INSTALL.txt](INSTALL.txt).

## Known limits

- Camera motion only: characters and moving objects can leave slight trails.
- Untested: cutscenes, menus in Super Resolution, long sessions, other
  resolutions and GPUs, HDR, Screen Space Reflections off.
- The game's 60 fps cap is untouched.
