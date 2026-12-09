Pre-release for the Steam `dx11_non-rt` branch of Resident Evil 3 (2020), DirectX 11.

**New in 0.1.2**
- Bloom checkbox, Highlight limit slider (bloom flicker from one-pixel glints in Super Resolution; default practically off), Native resolution in cutscenes (needs REFramework), Super Resolution now also works when the scale comes from the game's own Image Quality option (the upscale is a different, later pass there; DLSS then sees the HUD too); the Keep particles sharp option is gone.
- Not played yet: the cutscene switch and the Highlight limit.

**What it does**
- DLAA, and DLSS Super Resolution with Quality, Balanced, Performance and Ultra Performance presets (presets need REFramework and the included script).
- DLSS model selector, sharpness, optional extra jitter (off by default), texture mip bias while upscaling (with a choice of which samplers it applies to).
- Lens distortion moved after DLSS and the game's sharpening skipped while upscaling.
- Works next to RenoDX HDR and REFramework.

**Tested** on one RTX 5060 Laptop PC at 2560x1440: DLAA in gameplay with RenoDX loaded; Super Resolution at Performance (fence and wall detail good with the game's Lens Distortion off); Ultra Performance and DLAA creation.

**Not yet confirmed in play:** the lens distortion handling with the option on, the sharpening skip, Quality and Balanced, long sessions, cutscenes, menus, motion of moving objects, other resolutions and GPUs, and the single-file release build itself (play testing used the development build).

**Known limits:**
- In Super Resolution the other post effects still run at render resolution before DLSS.
- At a lower render resolution the game itself draws some things less: parts of fire and smoke effects, distant figures and small contact shadows can be missing, and they fade in about a second after the scale is raised. It happens with the add-on off and at a native 1280x720 output, so it is the game's renderer, not DLSS. DLAA is not affected; Quality and Balanced keep more than Performance. No game setting I could reach changes it (see `docs/re3.md`).

Needs `nvngx_dlss.dll` (not included). See `INSTALL.txt`. Play offline.
