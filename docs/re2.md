# Resident Evil 2 (2019), DX11 non-RT (RE Engine)

Add-on: [re2/](../re2/README.md). Ported from [re3](re3.md). Seen on one PC (RTX 5060
Laptop, 2560x1440, Steam `dx11_non-rt`, RenoDX HDR `renodx-re2r-nonrt` loaded).

## What carried over from RE3

- The TAA resolve pixel shader has the same bytecode hash (`ddfad309`) as RE3, so
  the RE3 core ran unchanged: DLSS created at 1280x720 to 2560x1440 and evaluated
  every frame (300 evaluations, 0 history resets in one log).
- Same `via.render.RenderConfig.ImageQualityRate` lever for the render scale.
- Not rechecked in RE2: input layout beyond what the TAA draw gave (it worked),
  the lens-distortion bit, the low-render-scale missing-effects limit in
  [re3.md](re3.md).

## Met on the way

- **Gray screen, then `DXGI_ERROR_INVALID_CALL` at `renderdevicedx11.cpp` 4216
  (`present failed`, `0x887a0001`):** RenoDX HDR10 output upgrades the game's blt swap
  chain to flip model (`swap_effect 0 -> 4`, format 24). When the game calls
  `SetFullscreenState(TRUE)` (render resolution lower than the desktop, so it
  uses exclusive fullscreen) `Present` is refused. RenoDX reports "occluded" for
  about 2000 frames, then passes the error on. Fix: Borderless at the desktop
  resolution. `re2_config.ini`: `PCWindowMode=2`, `PCResolution=28` for 1440p
  (23 is 1080p; the index is the same as in RE3 on this PC). The add-on does not
  touch the swap chain.
- **Scale jumped to Performance by itself:** development hotkeys inherited from
  RE3 (F8 ran an automated scale test, F10 forced Performance). Removed from RE2;
  F9 toggles DLSS as in RE3.
- Another DLSS mod for RE2 (REFramework plugin `re2r-dlss-fsr4` and its Lua UI)
  must be removed first; two DLSS paths fight over the TAA input.
