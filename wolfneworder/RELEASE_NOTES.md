# Wolfenstein: The New Order DLSS 0.1.2 — pre-release

Motion vectors for moving objects, and correct reflections in Super Resolution. To
update, replace `wnodlss.addon64`; your settings are kept.

## New

- **Object motion vectors.** Until now DLSS only knew the camera's motion, so anything
  that moved on its own left trails. Characters, the first-person hands and weapon,
  doors and vehicles now get their real motion, including skinned animation. On by
  default, with an **Object motion vectors** checkbox.

## Fixed

- **Reflections in Super Resolution** were computed for the wrong places and showed a
  faint small copy of objects towards the lower-left of the screen.

## Changed

- Sharpening starts at 0.50 on new installs (it was 0.30). Saved settings win.

## Tested

Played at 2560x1440 on an NVIDIA RTX card, mostly in Chapter 12 at Ultra performance.
The last release build played differs from this file only in the sharpening default.

## Known limits

- Smoke, fire, glass and other see-through effects still use camera motion and can leave
  slight trails.
- Not tested: AMD and Intel cards, the automatic MSAA switch against id5 Tweaker's
  default settings, other resolutions, long sessions.
- Reported and not reproduced: black speckles in bright areas of Chapter 12, and a
  crash with id5 Tweaker installed.
- Video cutscenes are not processed. The game's 60 fps cap is untouched.

## Requirements

ReShade with full add-on support (OpenGL), `nvngx_dlss.dll` from NVIDIA, an RTX
GPU, and **Screen Space Reflections on** in the game. See [INSTALL.txt](INSTALL.txt).
