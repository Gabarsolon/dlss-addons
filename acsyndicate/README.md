# Assassin's Creed Syndicate DLSS

DLSS for Assassin's Creed Syndicate (2015, PC), as a ReShade add-on: DLAA at
native resolution, or DLSS upscaling with the HUD and menus drawn at screen
resolution. It uses the game's own depth and camera matrices. No optical-flow
estimates.

**Status: early.** Tested on one PC only: 2560x1440, SDR, RTX 5060 Laptop GPU,
Ubisoft Connect version. HDR was not tried.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `ACS.exe` (Direct3D 10/11/12; it becomes `dxgi.dll` next to the exe).
- `nvngx_dlss.dll` next to `ACS.exe`, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.
- The Microsoft Visual C++ x64 runtime (nearly every gaming PC has it).

## Install

1. Copy `acsdlss.addon64` and `nvngx_dlss.dll` next to `ACS.exe`.
2. Start the game and set anti-aliasing to **FXAA**. With any other setting the
   overlay says *Not running*.

Remove other tools that add their own DLSS or DLAA (OptiScaler, DLSS5-Feeder),
or they will interfere.

## Controls

ReShade overlay, window **AC Syndicate DLSS**:

| Setting | Key | Meaning |
|---|---|---|
| DLAA | F8 | Off gives you the game's own picture, for comparison |
| Jitter | F9 | Sign of the camera jitter. Leave on *Normal* |
| Quality | | DLAA 100%, Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%. Remembered. Greyed out with *Switching, please wait...* while it changes |
| DLSS model | | *Default* is what the add-on is tuned for. The others are for experiments |
| Extra jitter | F7 | On by default. Adds the add-on's own sub-pixel offsets to the game's two. Off looks softer |
| Sharpness | | 0 (off) to 1, default 0.5. RCAS applied to the DLSS output |

Log: `acsdlss.log` in the game folder.

## Quality list

The game has no render scale slider that reaches every preset, so the **Quality**
list writes the render resolution into the running game's settings in memory.
Changing it takes a few seconds: the game is taken to 50% first and then to the
target, because going straight there sometimes left the picture without ambient
light. No game code or file is patched.

The memory location belongs to one build of the game, the one whose `ACS.exe`
has the PE timestamp `0x57b2e43b`. On another build the overlay says so and the
list is not shown; the game's own resolution menu still works, and the add-on
upscales whatever size the game renders at.

The title screen, the loading room and the map are drawn without the game's
temporal pass, so DLSS cannot work on them. The add-on takes the game to 100%
there and back to your preset afterwards.

## "DLSS failed to start"

Check that you have an NVIDIA RTX card with a current driver, that
`nvngx_dlss.dll` is next to `ACS.exe`, and that no other DLSS mod is installed.
If it still fails, open an issue with `acsdlss.log`.

## Known issues

- Characters' own movement (a swaying cloak, the emblem on her coat) ghosts a
  little: the game gives its characters no motion vectors of their own, only the
  camera's. An estimate of that motion made things worse and is left out.
- Performance and Ultra Performance are softer than native DLAA. The game only
  jitters between two positions, so the add-on adds more of its own.
- The frame rate gain is smaller than the render scale suggests. On the test PC
  at 1440p Performance, a frame took about 5.5 ms longer than the game rendering
  at the same 1280x720 without the add-on; DLSS itself was about 3.5 ms of that.
  This is being looked into.
- After changing the quality, the picture can come out with the wrong brightness
  (white or black) for a few seconds. The add-on notices and resizes again, which
  puts it right. If it stays wrong, pick another quality.
- Passes are found by a hash of their shader. Settings other than the ones
  tested may use shaders the add-on does not recognise.
- The game has online features through Ubisoft Connect: play offline, add-ons
  are at your own risk.

## Build

Visual Studio 2022 Build Tools (x64). Point `SDK` at a folder containing:

- `reshade\include` from [crosire/reshade](https://github.com/crosire/reshade)
- `imgui` (headers, version 1.92.5) from [ocornut/imgui](https://github.com/ocornut/imgui)
- `ngx` (headers) and `ngx\libs\nvsdk_ngx_d.lib` from [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)

Then run `build_release.bat`: one `build\release\acsdlss.addon64`. `build.bat`
makes the development build instead, with a hot swappable core and the test code;
see `AGENTS.md`.

## How it works

The game runs FXAA and then its own temporal pass. The add-on turns the FXAA draw
into a plain copy and has DLSS replace the temporal draw.

- **Depth.** Reversed. The add-on keeps the game's depth for DLSS and for its own
  motion pass.
- **Motion vectors.** The game's own motion texture is camera only, ten bits and
  coarse, which is too little for the slow camera sway. The add-on works the
  motion out again from depth and the game's camera matrices at full precision.
  Characters have no vectors; their pixels are marked in DLSS's bias mask, so
  history counts for less there.
- **Jitter.** The game's temporal pass jitters a quarter pixel between two
  positions. DLSS is told the real value, which the add-on reads from that pass's
  constants. On top of that the geometry is drawn with a sub-pixel viewport
  offset that follows a Halton sequence. Offsets stay positive and within half a
  pixel (a negative one left the first row and column undrawn, and the game's
  motion blur smeared that into a wide band); their middle is taken off the jitter
  given to DLSS.
- **Shadows.** The sun shadow passes rebuild a pixel's position from depth, which
  the viewport offset throws off and made shadows flicker. They get a copy of the
  depth with the offset taken out, along each pixel's own surface so that edges
  stay clean.
- **HUD and menus.** The HUD is a 2-sample layer. Its draws are redirected to a
  layer at screen size and blended over the DLSS output. A menu with no scene
  gets the same treatment with a smooth upscale.
- **Textures.** Samplers get a negative mip bias of `log2(render / screen)` when
  the game binds them, so textures stay sharp at lower render scales.
- **Brightness.** After a resolution change the game's automatic exposure
  sometimes ends up wrong. The add-on watches it and resizes again if it does.

`docs/ac-syndicate.md` in the repository root has the details, including what was
tried and did not work.

## Warning

Add-ons in an online game are at your own risk, including the risk of an account
ban.

Not affiliated with Ubisoft or NVIDIA.
