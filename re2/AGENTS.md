# Resident Evil 2 development

Read the root AGENTS.md and this folder's README first.

- Target is the Steam `dx11_non-rt` branch in DirectX 11. Port of `re3/`; the two
  share the TAA shader hash `ddfad309`. Do not assume other RE3 facts hold: the
  low-render-scale missing-effects limit is not checked in RE2.
- Must work with REFramework and RenoDX HDR (`renodx-re2r-nonrt`). RenoDX's
  flip-model swap chain refuses `Present` after exclusive fullscreen: test in
  Borderless at the desktop resolution (`PCWindowMode=2`, `PCResolution=28` on
  the 1440p desktop).
- Development is hot-swappable: `src/core.cpp` reloads live, the loader and
  `src/host.h` need the user to exit the game. The user launches and closes it.
- F9 toggles DLSS (as in RE3), F11/F12 capture. No other development hotkeys.
- A successful build does not establish correct rendering.
