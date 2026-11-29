# AC Syndicate DLSS add-on

ReShade add-on for Assassin's Creed Syndicate (D3D11, x64, C++20): DLAA and DLSS
upscaling. `README.md` here is the user-facing description; `../docs/` has what
is known about the game and how the add-on works. Read both before changing it.

## Rules

- Never bypass or patch the game's copy protection, and never patch its code.
  The add-on reads and writes data values in its own process on an official copy,
  and changes draw calls through ReShade; nothing else.
- Do not close the game while the user is playing. Change `core.cpp` and hot
  swap it. If `loader.cpp` or `host.h` must change, say so and wait for the user
  to close the game.
- Releases are a single `.addon64`, like the Watch Dogs and NFS add-ons.
- Tune for the DLSS default model; do not force another preset.
- Say what was tested in the game and what was not. A clean build proves only
  that it compiles.
- Game shader bytecode and disassembly stay out of git, docs and commit
  messages. Hashes are fine.

## Two builds from one source

| | Development (`build.bat`) | Release (`build_release.bat`) |
|---|---|---|
| Output | `build\acsdlss.addon64` (loader) and `build\acsdlss_core.dll` | `build\release\acsdlss.addon64` |
| Define | `ACS_DEV` on the core | `ACS_SINGLE` on both files |
| Core | loaded by the loader from a copy of the DLL, swapped live | linked in, called directly, no lock per draw |
| Test code | built | left out |

- Anything for testing goes between `#ifdef ACS_DEV` and `#endif`. A release
  build must contain none of: capture, `run_*` trigger files, perf timing,
  hotkeys that beep. Check with a search of the built file for those strings.
- Nothing the release needs may live inside `ACS_DEV`.
- Changes to `loader.cpp` and `host.h` need a game restart in the development
  build too.

## Layout

- `src/loader.cpp`: what ReShade loads: hooks, shader hash table, settings,
  overlay. Passes the game's draws, sampler binds and depth clears to the core.
- `src/core.cpp`: everything else. Exports `core_draw`, `core_samplers`,
  `core_clear_depth`, `core_stop`.
- `src/host.h`: shared by both. New settings can use `Host::extra` without
  changing the layout (0 preset, 1 choice counter, 2-3 screen size, 4-5 game
  resolution, with 5 negative while switching, 6 DLSS model, 7 jitter choice).
- `tools/`: `check_shaders.py` (compile every HLSL string; run it after any shader
  edit, the shaders are compiled at run time and `build.bat` does not), `arm.py`
  and `perf.py` (start a test once the game has focus), `compare_*.py` (read the
  captures). Set `ACS_DIR` to the game folder.

## Build and deploy

```powershell
$env:SDK = '<folder with reshade\include, imgui and ngx>'
.\build.bat                # development
.\build_release.bat        # release
Copy-Item build\acsdlss_core.dll '<game folder>' -Force   # development: live, loads within 30 frames
```

The log line `core built <date time>` confirms a swap. To switch a game folder
between the builds, put `build\acsdlss.addon64` and `acsdlss_core.dll` (development)
or `build\release\acsdlss.addon64` (release) there, with the game closed, and
remove the other build's files. ReShade ignores files that do not end in
`.addon64`.

## Tests (development build)

Create the trigger file in the game folder; the game must have the focus and the
user must keep still, because the game pauses without focus and Windows gives a
background game less GPU time, which falsifies speed numbers.

| File | What it does | Read it with |
|---|---|---|
| `run_variants` | lines `mip_offset extra`: a DLAA reference, then each at half resolution, three frames each | `tools\compare_variants.py`. Use a quiet scene |
| `run_switch` | render widths in a row, an input picture after each; negative = switch directly. Hands off | the captures: a mean of 255 or near 0 is a bad picture; the log shows exposure |
| `run_perf` | eight configurations, 6 s each | the log lines `perf test:`, or `tools\perf.py` which adds the card's load |
| `run_ghost` | bias off, half, full, six frames each | `tools\compare_ghost.py <folder>` |

Keys: F3 block-matching motion estimate (off, looked worse), F6 moving-object
bias 0 / 0.5 / 1, F7 extra jitter, F8 on/off, F9 jitter sign, F10 model sweep,
F11 capture 12 frames into `capture\` (width, height, format, rows).

## How the game renders

- Anti-aliasing must be **FXAA**: FXAA (`05551a09`), then the game's temporal
  pass (`48f1ac4e` / `c3b53fc5`), HUD blend (`06a98a66`), and below native a
  copy to the screen (`3fc07d53`).
- Constants of the temporal pass hold the jitter change; two positions, a quarter
  pixel each way. DLSS gets the real value.
- The motion texture is camera only, coarse, and includes the jitter. The core
  recomputes motion from depth and the matrices of the motion pass (three
  variants) and the temporal pass, then adds twice the jitter. Moving objects
  have no vectors. Checked on a running character: the values on her fit the
  camera's, not her own motion.
- Geometry and the motion pass are recorded on deferred contexts. Depth is
  reversed. The HUD is a 2-sample layer on the immediate context.
- Resolution: two int32 in the exe's data, found by the PE timestamp
  `0x57b2e43b` and the adapter vendor id 32 bytes before. The game rebuilds its
  targets when they change.
- The map, the title screen and the loading room draw without the temporal pass.
  The core takes the game to 100% there (FXAA seen without the temporal pass, or
  over 1500 draws) and back afterwards.

## Pitfalls already met

- Going straight from one resolution to another can leave the picture dark
  (ambient light missing). Switching goes through half resolution and waits at
  least 75 frames and 2.5 s there; shorter waits brought it back.
- After a switch the automatic exposure (pass `bcf349ae`, a 1x1 float) sometimes
  runs away (past 100000, white picture). Writing the old value back does not
  help; another resize does, which the core does when it reads a bad value.
- Waiting on a GPU read back (`Map` without `DO_NOT_WAIT`) and per-draw work
  cost a lot. Mip bias used to run on every draw: it queued every recording
  thread on one lock (about 6 ms of thread time a frame). It now runs when the
  game binds samplers, through ReShade's `push_descriptors`, with a per-thread
  cache.
- Extra viewport jitter flickered over the whole image when it went past half a
  pixel in total. A negative viewport offset leaves the first row and column
  unwritten; fog and motion blur smear that into a wide band. Offsets are
  positive and within 0.5, and their middle is taken off what DLSS is told.
- Extra jitter made the sun shadow passes flicker. Their depth gets the offset
  taken out along each pixel's own surface slope (`kShadowPasses`); borrowing the
  neighbour's depth put dark rims on edges. The corrected depth is reused until
  the scene depth is drawn into again.
- A core loaded below 1280 render width never learned the depth direction, because
  the loader ignores clears under 1280 wide; it now assumes reversed.
- Editing source with Python in a shell: backslash escapes eat paths (`\v`
  became a tab). Write scripts to a file.

## Open

- Performance: at 1440p Performance on an RTX 5060 Laptop the frame was about
  5.5 ms longer than the game at 1280x720 without the add-on. DLSS (default
  model) 3.5 ms; model E about 1 ms but not the default. Shadow depth correction
  about 0.9 ms. The rest is not accounted for. The processor is not the limit.
- Characters ghost on their own animation; no data for them in the game.
- Compute passes that read depth are not corrected (the loader does not forward
  dispatches); nothing visible from that so far.
- Tested on one PC and one exe build, 1440p 16:9.
