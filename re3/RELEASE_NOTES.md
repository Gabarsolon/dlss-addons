Pre-release for the Steam `dx11_non-rt` branch of Resident Evil 3 (2020), DirectX 11.

**What it does**
- DLAA, and DLSS Super Resolution with Quality, Balanced, Performance and Ultra Performance presets (presets need REFramework and the included script).
- DLSS model selector, sharpness, optional extra jitter (off by default), texture mip bias while upscaling.
- Lens distortion moved after DLSS and the game's sharpening skipped while upscaling.
- Works next to RenoDX HDR and REFramework.

**Tested** on one RTX 5060 Laptop PC at 2560x1440: DLAA in gameplay with RenoDX loaded; Super Resolution at Performance (fence and wall detail good with the game's Lens Distortion off); Ultra Performance and DLAA creation.

**Not yet confirmed in play:** the lens distortion handling with the option on, the sharpening skip, Quality and Balanced, long sessions, cutscenes, menus, motion of moving objects, other resolutions and GPUs, and the single-file release build itself (play testing used the development build).

**Known limit:** in Super Resolution the other post effects still run at render resolution before DLSS.

Needs `nvngx_dlss.dll` (not included). See `INSTALL.txt`. Play offline.
