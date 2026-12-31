# DOOM (2016) DLSS 0.1.0 — pre-release

First release: DLAA and DLSS Super Resolution for DOOM (2016), as one ReShade add-on for
both renderers, OpenGL and Vulkan. **This exact file has not been played yet**;
development builds of the same code were.

## What it does

- **DLAA** at 100% render scale, and **DLSS Super Resolution**: Quality 67%, Balanced
  58%, Performance 50%, Ultra performance 33%.
- **One file for OpenGL and Vulkan.** It detects the renderer; no start script and no
  setting.
- Works with the game's **TAA (1TX)** and **TSSAA (8TX)**.
- Uses the game's own motion for moving objects.
- Optional: supersampled edges, more jitter positions, DLSS model selector, sharpness.
  F8 toggles the add-on.

## Read this first: frame rate

This is an image quality mod. On the test PC (RTX 5060 Laptop, 2560x1440, Vulkan) the
frame rate was **lower with DLSS on in every mode**: about 180 FPS off, 107 to 143 in
DLAA, 140 to 146 in Ultra performance. The scenes differed, so the numbers are rough.
Other cards are not measured.

## Tested

- Development builds, played at 2560x1440 on one PC: DLAA and Super Resolution looked
  right in OpenGL and worked in Vulkan.
- The release file, in test programs only: DLSS ran in OpenGL and Vulkan with the right
  picture in DLAA, and the programs closed cleanly.

**New in this file and not played:** how the Vulkan half enables DLSS. Development
builds needed a start script for it; the release does it by itself. The clean shutdown
in OpenGL is new too. If Vulkan does not start or DLSS is not available there, please
report it with `doomdlss-layer.log`; OpenGL does not depend on that part.

## Known limits

- Thin wires and fences can still show steps.
- With TAA (1TX) the add-on ran in the game, but the picture has not been judged.
- Do not use tools that force a borderless window: the 3D picture went black with one.
- Not tested: other resolutions, long sessions, HDR, OptiScaler, SnapMap, AMD and Intel
  cards.

## Requirements

ReShade with full add-on support, `nvngx_dlss.dll` from NVIDIA and an RTX GPU. See
`INSTALL.txt` in the ZIP. Single-player only, play offline.
