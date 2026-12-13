RE3 0.1.4 is a pre-release for the Steam `dx11_non-rt` branch of Resident Evil 3 (2020) running in DirectX 11.

- **Mip bias applies to** has a new mode and default, **Selective material textures**: the texture mip bias now reaches only the alpha-test decision of recognised opacity maps. Fine fence openings stay, and reflections, colour and surface sheen are sampled as the game does.
- Existing selections are kept. If you changed the dropdown before, pick the new mode in the overlay. If you never changed it, you get it automatically.

**Installation**

Download the ZIP for the REFramework preset script and instructions. Extract beside `re3.exe`, keep your `re3dlaa.ini`, and select TAA in game. Requires ReShade with full add-on support and NVIDIA's `nvngx_dlss.dll` (not bundled). See `INSTALL.txt`. Play offline.

**Testing and limits**

The fence and reflections were checked in play with the development build on an RTX 5060 Laptop GPU at 2560x1440. Offline D3D11 tests cover sampler selection, restoration and the shader rewrite. The in-game performance cost of the new mode has not been measured, and only a few scenes were checked. The single-file release has not been played yet.

Some effects, distant figures and contact shadows can disappear at low render scales even with the add-on disabled. Quality and Balanced preserve more detail.
