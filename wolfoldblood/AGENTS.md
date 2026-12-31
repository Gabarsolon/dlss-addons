# Wolfenstein: The Old Blood development

Read the root AGENTS.md, `docs/wolfenstein-tno.md` (the engine findings) and
`docs/wolfenstein-tob.md` (what differs here) first.

- Port of `wolfneworder/`: OpenGL, ReShade **OpenGL** add-on (`device_api::opengl`).
- `src/loader.cpp` is permanent; `src/core.cpp` reloads live. A change to the
  loader or `src/host.h` needs the game closed.
- The user launches and closes the game. Never terminate it. Captures are manual (F11).
- `build_dev.bat core` then `tools/install_dev.ps1 -CoreOnly` is the live update.
  `SDK` must point at the ReShade/ImGui/NGX folder.
- Never patch executable code or protection.
- Captures (`wobdlaa_capture\` in the game folder) contain game GLSL: never commit; delete when done.
