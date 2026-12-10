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

- **Flicker from one-pixel glints (1.0.1):** at DLAA a single-pixel highlight
  (about 397 in the TAA input, present in one frame only) made DLSS's output
  swing between 328 and 544 around it, and one output block changed by a mean of
  21 between frames. The add-on's **Highlight limit** caps the luminance of the
  colour DLSS reads, so lowering it (20 to 60) stops the flicker; it dims real
  lights above the value. Confirmed in play at DLAA.
- **Bloom switch:** shader `629a5b35`, ported from RE3, was user-confirmed working
  in RE2 on 2026-12-11.
- **Taken from RE3, not checked in RE2:** the game-option upscale pass `42caa465`
  and the cutscene switch (the no-TAA-pass heuristic raises Image Quality to 100%).
  See [re3.md](re3.md).

## Release status and latest confirmation

GitHub release `re2-v1.0.1` contains the Highlight limit, Bloom switch, native
resolution in cutscenes and the game-Image-Quality upscale path. Highlight limit
at DLAA was user-confirmed. On 2026-12-11 the user also confirmed the Bloom switch
works in RE2; the mode was not specified. The cutscene option remains untested
in RE2, although the user reports it worked in RE3. That is not evidence that
the corresponding RE2 path works. The game-Image-Quality upscale path is also
unconfirmed separately from the earlier working Performance preset.

For Nexus, use the exact ZIP downloaded from GitHub, without rebuilding or
repacking it. The verified 1.0.1 ZIP SHA-256 is
`1446f6a27e41c6f4d78a6f5c21f43f512774a06273fa270d532472e3b1fe02eb`.
The newer Nexus authoring notes record Bloom's later confirmation; bundled
documentation predates that report. The Nexus 1.0.1 update is published at
https://www.nexusmods.com/residentevil22019/mods/3307 (file 9959).
The API confirms main category and primary status; the security scan was initially
unverified. The previous 1.0.0 version is no longer the primary download.
