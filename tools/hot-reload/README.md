# Hot reload for ReShade add-on development

Change your add-on's code while the game keeps running. D3D11, x64.

A development tool only: ship your add-on to users as a single `.addon64`.

## How it works

- `loader.cpp` builds the add-on ReShade loads. It owns the hooks, the shader
  hashes and the overlay settings.
- `core.cpp` builds `core.dll`, where your code lives.
- The loader runs a **copy** of `core.dll`, so you can overwrite the original at
  any time. Within 30 frames it calls `core_stop` on the old copy and switches to
  the new one.
- Old copies are never unloaded, so no pointer can end up in unmapped code. They
  are freed when the game exits.

## Use

1. Build with `build.bat` (set `SDK` to a folder with `reshade\include` and `imgui`).
2. Copy `hotreload.addon64` and `core.dll` next to the game's ReShade.
3. Start the game.
4. Edit `core.cpp`, build, copy `core.dll` over the old one.

The overlay shows how many versions have been loaded.

## Rules

- Changes to `loader.cpp` or `host.h` need a game restart.
- `core_stop` must release everything the core created, including libraries such
  as NGX, or the next copy starts on top of it.
- State in the core is lost on every swap. Keep what must survive in `Host`.
- `core_draw` can run on several threads (deferred contexts).
- A crash in your new code still crashes the game.
- Delete the `core_loaded` folder when you are done.

The example loader forwards only draws. Add the events your add-on needs to it.
