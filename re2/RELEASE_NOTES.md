DLAA and DLSS Super Resolution for the Steam `dx11_non-rt` branch of Resident Evil 2 (2019), DirectX 11. Ported from the Resident Evil 3 add-on; the game shares its TAA shader.

**New in 1.0.1**
- Highlight limit slider (stops one-pixel glints flickering at DLAA and in Super Resolution; default practically off), Bloom checkbox, Native resolution in cutscenes (needs REFramework), Super Resolution with the game's own Image Quality option; the Keep particles sharp option is gone.
- Tested in RE2: the Highlight limit at DLAA, and the Bloom switch (user-confirmed 2026-12-11; mode unspecified). Not confirmed in RE2: the cutscene switch and the game-Image-Quality upscale pass. The user reports the cutscene switch worked in RE3; this is not RE2 validation.

**What it does**
- DLAA, and DLSS Super Resolution with Quality, Balanced, Performance and Ultra Performance presets (presets need REFramework and the included script).
- DLSS model selector, sharpness, optional extra jitter (off by default), texture mip bias while upscaling (with a choice of which samplers it applies to).
- Lens distortion moved after DLSS and the game's sharpening skipped while upscaling.
- Works next to RenoDX HDR and REFramework.

**Tested** on one RTX 5060 Laptop PC at 2560x1440, Borderless, with RenoDX HDR loaded: Super Resolution at Performance (1280x720 to 2560x1440) in a short session of the development build, and the F9 toggle.

**Not confirmed in play:** the lens distortion handling with the option on, the sharpening skip, Quality, Balanced and Ultra Performance, motion of moving objects, long sessions, cutscenes, menus, other resolutions and GPUs, and the single-file release build itself (play testing used the development build). DLAA confirmation above covers the Highlight limit check; broader coverage is not established.

**Known limits:**
- In Super Resolution the other post effects still run at render resolution before DLSS.
- With RenoDX HDR, use Borderless at the desktop resolution. At a lower resolution the game enters exclusive fullscreen and RenoDX's HDR output can show a gray screen, then close the game (`DXGI_ERROR_INVALID_CALL`). The add-on does not touch the swap chain.
- The RE3 low-render-scale limit (some effects drawn less by the game) has not been checked in RE2.

Needs `nvngx_dlss.dll` (not included). See `INSTALL.txt`. Play offline.
