# The Evil Within development

Read the root AGENTS.md and this game's README first.

- `src/loader.cpp` is permanent; `src/core.cpp` reloads live. A change to the
  loader or `src/host.h` needs the game closed.
- The user launches and closes the game. Never terminate it. Captures are manual.
- `build_dev.bat core` then `tools/install_dev.ps1 -CoreOnly` is the live update.
- Never patch executable code or protection.
- User-requested defaults: Extra jitter on at 100% strength; Particle clarity off.
  Preserve existing saved choices when changing defaults.
- Release: `build_release.bat`, then `python tools/package_release.py`.
  `TEW_RELEASE` removes development capture, inversion and benchmark tooling.
  Keep the exact release binary's gameplay status explicit in the notes.
