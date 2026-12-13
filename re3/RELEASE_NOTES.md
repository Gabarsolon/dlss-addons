RE3 0.1.3 is a pre-release for the Steam `dx11_non-rt` branch of Resident Evil 3 (2020) running in DirectX 11.

- Improved neon glow and reduced flicker from bright highlights in DLAA and Super Resolution. Sharpening now preserves the colour of bright lights.
- Reduced GPU work in Super Resolution by skipping redundant colour writes, combining the final colour and depth draw, and skipping glow calculations in dark areas.
- **Mip bias applies to** now defaults to **Repeating trilinear only** to help preserve reflections. Existing selections are kept. If you never changed this dropdown, the new default applies automatically.
- F8 toggles DLSS. F9 still works. The Enable hotkeys checkbox controls both.

**Installation**

Download the ZIP for the REFramework preset script and instructions. Extract beside `re3.exe`, keep your `re3dlaa.ini`, and select TAA in game. Requires ReShade with full add-on support and NVIDIA's `nvngx_dlss.dll` (not bundled). See `INSTALL.txt`. Play offline.

**Testing and limits**

Tested with the development build on an RTX 5060 Laptop GPU at 2560×1440 with RenoDX. In one street scene, DLSS Quality averaged 8.20 ms per frame after optimization versus 8.46 ms before. Results vary by scene and GPU. Captures covered DLAA and all four SR presets. The single-file release has not been played yet.

Some effects, distant figures and contact shadows can disappear at low render scales even with the add-on disabled. Quality and Balanced preserve more detail. Other GPUs, resolutions, long sessions and cutscenes need further testing.
