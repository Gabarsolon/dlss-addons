# Wolfenstein: The Old Blood DLSS 0.1.0 — pre-release

First release: DLAA and DLSS Super Resolution for the OpenGL game, as one ReShade
add-on. **This exact file has not been played yet**; development builds of the same
code were.

## What it does

- **DLAA** at 100% render scale, and **DLSS Super Resolution**: Quality 67%, Balanced
  58%, Performance 50%, Ultra performance 33%.
- **Works with Screen Space Reflections off.** The camera is read from the world
  geometry.
- **Object motion vectors** for characters, first-person hands and weapon, doors and
  vehicles.
- **RTX Video Super Resolution** for the video cutscenes, on at Medium. It works
  whether DLAA is on or off.
- DLSS model selector, sharpening, a depth-of-field switch, F8 to toggle.

## Tested

Development builds were played at 2560x1440 on one PC (RTX 5060 Laptop): DLAA, Super
Resolution and object motion looked right. The video upscaling was checked on one
cutscene.

## Known limits

- Frame rate cost has not been measured. DLAA adds DLSS on top of full-resolution
  rendering, and object motion draws moving objects a second time. If it is too slow,
  choose a Super Resolution mode or turn off **Object motion vectors**.
- Super Resolution was checked with one of the three versions of the game's final colour
  pass. A level that uses another may show wrong brightness or blur: please report it.
- Smoke, fire, glass and other see-through effects use camera motion only and can leave
  slight trails.
- In Super Resolution, a lens flare can take up to 9 frames longer to appear or vanish.
- Not tested: other resolutions, long sessions, HDR, OptiScaler, id5 Tweaker, AMD and
  Intel cards. The game's 60 fps cap is untouched.

## Requirements

ReShade with full add-on support (OpenGL), `nvngx_dlss.dll` from NVIDIA and an RTX GPU.
Remove any other DLSS add-on for this game first. See `INSTALL.txt` in the ZIP.

`nvngx_vsr.dll` in the ZIP is NVIDIA's, under the included NVIDIA licence, and is only
needed for the cutscenes. This software contains source code provided by NVIDIA
Corporation.
