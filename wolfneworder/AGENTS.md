# Wolfenstein: The New Order development

Read the root AGENTS.md and `docs/wolfenstein-tno.md` first.

- OpenGL game: this is a ReShade **OpenGL** add-on (`device_api::opengl`), not D3D11.
- `src/loader.cpp` is permanent; `src/core.cpp` reloads live. A change to the
  loader or `src/host.h` needs the game closed.
- The user launches and closes the game. Never terminate it. Captures are manual (F11).
- `build_dev.bat core` then `tools/install_dev.ps1 -CoreOnly` is the live update.
  `SDK` must point at the ReShade/ImGui/NGX folder.
- Never patch executable code or protection.
- Captures (`wnodlaa_capture\` in the game folder) contain game GLSL: never commit; delete when done.
