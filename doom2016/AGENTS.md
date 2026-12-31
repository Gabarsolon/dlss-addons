# DOOM (2016) development

Read the root AGENTS.md and `docs/doom-2016.md` first.

- One add-on file for both renderers: `src/core.cpp` (OpenGL, `DOOMx64.exe`; started from `wolfneworder/`) and
  `src/vk_core.cpp` (Vulkan, `DOOMx64vk.exe`; engine in `src/vk_dlss.h`, shaders in `src/shaders/`, rebuilt with
  `tools/build_vk_shaders.ps1`). `src/vk_layer.cpp` adds the device extensions DLSS needs; read "Vulkan set-up" in
  `docs/doom-2016.md`.
- `build_release.bat` links loader and cores into one file (`D16_STANDALONE`) and leaves out captures and test controls
  (`D16_RELEASE`). The version is in `src/version.h`; `tools/package_release.py` checks the file and makes the ZIP.
  In that build statics outlive a device: whatever `stop()` leaves behind must be reset there.
- `src/loader.cpp` is permanent; `src/core.cpp` reloads live. A change to the loader or `src/host.h`
  needs the game closed.
- The game folder is on a network drive (`Y:`, about 12 MB/s). Do not scan it; copy a file locally first.
- The user launches and closes the game. Never terminate it. Captures are manual (F11).
- `build_dev.bat core` then `tools/install_dev.ps1 -CoreOnly` is the live update. `SDK` must point at
  the ReShade/ImGui/NGX folder.
- Never patch game code or protection. The one hook is on ReShade's exported `vkCreateDevice`.
- Captures (`doomdlss_capture\` in the game folder) contain game GLSL: never commit; delete when done.
