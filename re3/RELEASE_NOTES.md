RE3 0.2.0 is a pre-release. One add-on now covers both versions of Resident Evil 3 (2020): the current **DirectX 12 version with ray tracing** and the Steam `dx11_non-rt` branch in DirectX 11.

**New: DirectX 12 (ray tracing) support**

- DLAA and DLSS Super Resolution, with the same menu as in DirectX 11: render scale presets, DLSS model, sharpness, highlight limit, extra jitter, texture mip bias, bloom and native resolution in cutscenes.
- Lens distortion and its colour fringing are applied after DLSS, with HDR on or off. Left before DLSS, they made roads and distant detail soft.
- **Borderless HDR (experimental)**, DirectX 12 only: keeps the game's HDR on in a borderless window. Set the game to borderless, tick the box, then turn HDR on in the game. The box is off at every start.

The DirectX 11 version has no intended changes.

**Installation**

Download the ZIP for the REFramework preset script and instructions. Extract beside `re3.exe`, keep your `re3dlaa.ini`, and select TAA in game. Requires ReShade with full add-on support and NVIDIA's `nvngx_dlss.dll` (not bundled). See `INSTALL.txt`. Play offline.

**Testing and limits**

- DirectX 12 was played with the development build on an RTX 5060 Laptop GPU at 2560x1440 with RenoDX HDR and REFramework. In DirectX 12 with HDR off, the lens distortion fix has not been confirmed in play.
- The single-file release has not been played yet, in either version of the game.
- DirectX 12: changes to render scale or mip bias reach textures only after a game restart. The "Mip bias applies to" choice exists only in DirectX 11.
- Borderless HDR was tried on one PC. Save before turning it on.
- Some effects, distant figures and contact shadows can disappear at low render scales even with the add-on disabled. Quality and Balanced preserve more detail.
