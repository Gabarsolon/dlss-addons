# Resident Evil 3 development

Read the root AGENTS.md and this folder's README first.

- Targets: the DirectX 12 ray tracing version (`src/*_d3d12.h`) and the Steam
  `dx11_non-rt` branch in DirectX 11, from one add-on. Keep both menus in the same
  order.
- Must work with REFramework and RenoDX HDR. The RenoDX source is
  `Documents\GitHub\renodx\src\games\re3-nonrt`; it replaces the tonemap, CAS
  and HDR output shaders, so do not rely on those hashes being the game's.
- Write our own implementation; do not build on RE3DLSS-DX11.
- Development is hot-swappable: `src/core.cpp` reloads live, the loader and
  `src/host.h` need the user to exit the game. The user launches and closes it.
- A successful build does not establish correct rendering.
