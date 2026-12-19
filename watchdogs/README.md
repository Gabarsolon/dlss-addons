# Watch Dogs DLSS

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/watchdogs-v1.2.5) · [Nexus Mods](https://www.nexusmods.com/watchdogs/mods/630)

DLSS for Watch Dogs (2014, PC), as a ReShade add-on: DLAA at native resolution,
or DLSS upscaling with the HUD and menus drawn at screen resolution. It uses the
game's own colour, depth and velocity buffers. No optical-flow estimates.

**Version: 1.2.5.** Tested on one PC only: 2560x1440, SDR and HDR (RenoDX),
RTX 5060 Laptop GPU, Ubisoft Connect version.

Version 1.2.5 fixes flickering along the bottom and right edges of the screen with
motion blur on, when upscaling or with Windy City II. Stabilize distant lights is
now off by default; a saved choice is kept.

Version 1.2.4 stops profiler wires and other world markers showing through walls
and characters, and finds the render scale setting in an older build of
`Disrupt_b64.dll` (linked 2014-10-08), so the quality presets work there too.

Version 1.2.3 improves Windy City II light stability and HDR neon glow without
lowering jitter strength. Native DLAA now includes the mod's late light effects;
HDR reconstruction normalizes exposure to RenoDX's diffuse-white setting.
The user confirmed improved SR glow, steadier DLAA and stable shadows/AO in the
tested scene. The motel-transition fix from 1.2.2 remains included. The optional
RenoDX download stays at 1.2.1 and does not need replacing for this update.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `bin\Watch_Dogs.exe` (Direct3D 10/11/12).
- `nvngx_dlss.dll` in the `bin` folder, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.
- The [Microsoft Visual C++ x64 Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/).

## Install

1. Copy `wddlss.addon64` and `nvngx_dlss.dll` into the game's `bin` folder.
2. Start the game and set anti-aliasing to **Temporal SMAA**.

Remove other tools that add their own DLSS or DLAA (DLSS5-Feeder, DLSS 5
add-ons), or they will interfere. OptiScaler is optional and not needed.

## HDR

The base game was tested with the 2025-06-15 RenoDX build, including upscaling.
**Windy City II 1.3.0 needs the separate optional RenoDX compatibility build**
provided with this release: the original RenoDX shaders do not match that mod.
Its HDR brightness controls were confirmed working in DLAA and SR. Replace the
old RenoDX add-on; keep only one RenoDX Watch Dogs add-on active.

The compatibility build is a modified build of
[RenoDX](https://github.com/clshortfuse/renodx), not an upstream release. Its
source patch, build base and license are in [renodx-compat](renodx-compat).
It retains D3D11-only callbacks to avoid interfering with OptiScaler's D3D12
device. Neural Rendering with this new build has not been separately verified.

If the original optional 1.2.0 HDR file fails to load with **error 126**, its
Debug CRT dependencies are a known packaging error. A runtime-fix candidate
removes those dependencies; see [renodx-compat](renodx-compat). Ordinary VC++
Redistributable installation does not supply the developer-only Debug DLLs.
The 1.2.1 optional package retains that runtime correction and adds the
user-confirmed motion-blur-off scene shader fix.

### DLSS startup diagnostics

"DLSS failed to start" covers NGX initialization, capability detection, D3D11
state setup, shader/resource creation and DLSS feature creation. It does not
identify one cause. Report the exact RTX model, driver version, DLSS DLL version,
`bin/wddlss.log` and the relevant add-on entries from `bin/ReShade.log`.

Version 1.2.1 stores NGX temporary data under
`%LOCALAPPDATA%/DLSS-addons/WatchDogs/NGX`, keeping `bin` as the DLSS DLL search
directory. NVIDIA requires write access for the data path; a protected game
installation directory may not provide it. If the game-folder log cannot be
opened, the add-on writes `wddlss.log` in that per-user directory instead.
It also logs the D3D11 adapter, runtime-file presence, individual NGX startup
results, driver capability requirements and D3D11.1 context-state setup.

## Controls

ReShade overlay, Add-ons tab, **Watch Dogs DLSS**:

| Setting | Key | Meaning |
|---|---|---|
| DLSS | F8 | Off gives you the game's own picture, for comparison |
| Jitter | F9 | Sign of the camera jitter. Leave on *Normal* |
| Quality | | DLAA 100%, Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%. Applies at once and is remembered |
| DLSS model | | Default, J, K, L, M or legacy E. Defaults to the runtime's choice. Remembered; changing it recreates DLSS with a fresh history without restarting. Runtime support and driver overrides determine the effective model |
| Jitter strength | | Default 1.0. Leave at 1 for full temporal sampling; reducing it is a diagnostic tradeoff that can worsen image quality |
| Texture mip offset | | Texture sharpness when upscaling, default -0.5. Higher is blurrier |
| Depth of field | | The game has no option for it. Off removes the blur of distant things |
| Stable depth of field | | Stops distant lights flickering in the blur when upscaling. Defaults off with Windy City II because its accumulation can ghost |
| Stabilize distant lights | | Windy City II filter, off by default. Accumulates slow highlights feeding depth of field and bloom, including nearby street/shop lamps; some flicker can remain |
| Car headlight shadows (Windy City II) | | Optional prepared asset switch. Restores the ten ordinary headlight shadow flags; changes apply at the next game launch |
| Depth correction | | Leave on. Off brings back flicker in lights |
| Sharpness | | 0 (off) to 1, RCAS applied to the DLSS output. Lower it if thin wires look jagged |
| Enable hotkeys | | On by default. Off disables the add-on's F8/F9 shortcuts and development F10 capture; overlay controls still work. Remembered across restarts and core reloads |

Log: `wddlss.log` in the `bin` folder.

### Windy City II headlight shadows

Windy City II 1.3.0 disables `bCastShadow` on its ten ordinary vehicle headlight
presets. To expose the optional checkbox, close the game and prepare the
installed mod once with Python 3:

```powershell
python tools\prepare-headlight-shadows.py '<Watch Dogs>\data_win64\mods\tfowc2' --enable
```

This validates the database and checks that only those ten flags change. It
appends the modified database to `tfowc2.dat`, preserving all original bytes,
and saves `tfowc2.fat.wddlss-original`. The checkbox switches the archive entry
between the original and appended databases. It does not change the auxiliary
GI lights or cinematic presets. Turning it off restores the original archive
entry. The setting takes effect at the next game launch; core hot reload does
not reload the engine's lighting database. More shadow-casting lights can cost
performance. The user confirmed the restored headlight shadows after restarting.

The add-on refuses to switch an archive whose other entries or prepared data
have changed. After updating/reinstalling Windy City, remove the old
`wddlss-headlights.bin` and `tfowc2.fat.wddlss-original` before preparing the new
version. To remove the prepared switch completely, with the game closed restore
the matching FAT backup and remove the manifest; the unreferenced appended data
can remain. Mod-manager integrity checks may report the intentionally changed
FAT. Game assets and the generated manifest are not part of add-on packages.

## "DLSS failed to start"

Check that you have an NVIDIA RTX card with a current driver, that
`nvngx_dlss.dll` is in the `bin` folder next to the add-on, and that no other
DLSS mod is installed. If it still fails, open an issue with `bin\wddlss.log`.

## Render scale

The game has a hidden render scale: `OutputScalingFactor` in
`Documents\My Games\Watch_Dogs\<id>\GamerProfile.xml`. Above 1 the game renders
at screen size divided by it (1.5 is 67%). Values below 1 do nothing.

The **Quality** list writes that number into the running game's settings in
memory, and the game saves it with the profile. No game code or file is patched.
The memory location belongs to one build of the game: on another one the overlay
says the setting was not found, and you can edit the profile by hand with the
game closed. Set it back to `1` if you remove the add-on.

## Known issues

- Text on slowly turning tyres is blurry.
- A little flicker can remain on very small, distant things.
- Fence mesh can shimmer in fast motion on the upscaling presets.
- Passes are found by a hash of their shader. Graphics settings other than the
  ones tested (Ultra) may use shaders the add-on does not recognise.

## How it works

- **Jitter.** The game's Temporal SMAA does not jitter its camera, so scene
  geometry is drawn with a sub-pixel viewport offset.
- **Depth correction.** The game turns depth back into positions assuming no
  jitter, which made lit surfaces flicker. Shaders that read the scene depth get a
  copy with the offset removed. DLSS gets the real one.
- **DLAA.** Base-game DLAA replaces the temporal resolve on the linear HDR
  frame. Windy City II DLAA resolves later, after lighting/bloom and before
  the HUD, at native resolution, so late emissive effects also get filtered.
- **Upscaling.** The resolve and the spatial SMAA are skipped. DLSS runs on the
  tonemapped frame just before the HUD, the HUD is redirected to a screen-sized
  target, and the game's last copy shows that target.
- **Motion vectors.** The game's velocity buffer, with camera reprojection where
  no object velocity was written.

## Build

Visual Studio 2022 Build Tools (x64). Point `SDK` at a folder containing:

- `reshade\include` from [crosire/reshade](https://github.com/crosire/reshade)
- `imgui` (headers, version 1.92.5) from [ocornut/imgui](https://github.com/ocornut/imgui)
- `ngx` (headers) and `ngx\libs\nvsdk_ngx_d.lib` from [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)

Then run `build.bat`. None of these are included here. `tools\probe` is the
capture add-on used to find the passes.

### Development with hot reload

`build_dev.bat` builds a stable `wddlss.addon64` loader and a
`wddlss_core.dll` from the same rendering source as the single-file build.
With the game closed, install both:

```powershell
.\tools\install-dev.ps1 -GameBin '<Watch Dogs>\bin'
```

After that, rendering and shader-recognition changes can be installed while
playing:

```powershell
.\build_dev.bat core
.\tools\install-dev.ps1 -GameBin '<Watch Dogs>\bin' -CoreOnly
```

The loader checks every 30 frames, validates the new core, stops the old one
and replays the surviving game shaders into the new one. The overlay displays
the loaded version and core build time; `wddlss-loader.log` records swaps.
Settings are reloaded from the existing `WDDLSS` configuration. GPU resources
and temporal history are recreated, so a brief hitch/history reset is expected.
Changes to `src/dev_loader.cpp` or `src/dev_api.h` still require a restart.

For diagnosis, press **F10** or use the development overlay's capture button.
`wddlss-trace.log` records one frame's shader hashes, HUD detection, composition
state, viewport and render-target/input sizes, including draws before any
recognised resolve. Used pixel/vertex shader bytecode is saved privately in
`wddlss-pass-capture` to diagnose missing shader variants. The same action saves four
consecutive frames in `wddlss-sequence-capture`: scene colour after the resolve
and before depth of field, original/stabilized blur and bloom inputs, bloom at
tonemapping, pre-UI colour, DLSS output before/after sharpening, final UI colour,
motion, depth and the engine's resolve constants. Manual captures also work
with DLSS disabled for engine-AA comparisons, recording the pre-resolve scene,
native resolve and tiny engine-exposure texture. Motion/depth and DLSS outputs
are saved only when produced that frame; old files in the folder can remain,
so use `frames.txt` and timestamps to identify valid stages. Readbacks cause
capture hitches and can use several hundred MB; these are development diagnostics.
The binary textures have five little-endian uint32 header values (magic
`0x57444831`, width, height, depth, DXGI resource format), then tightly packed
rows. The resolve constants are raw buffer bytes; `frames.txt` records jitter
and mode. An empty `wddlss_capture_sequence` file arms an image sequence. The
older `wddlss_trace` trigger arms only metadata at the next SR gameplay frame.

Version 1.2.3 lighting path: Windy City native DLAA now resolves after the
late lighting/bloom effects, before the HUD, at native resolution. HDR late
DLAA/SR use exposure normalized to RenoDX's diffuse-white setting, read on the
GPU from its settings buffer. Missing/invalid settings fall back to neutral
exposure. Base-game early DLAA retains its previous placement/exposure fallback.
The existing distant-light checkbox now covers more visible street/shop lights
in the blur/glow inputs. No model is forced; models that require auto-exposure
can ignore an external value. All eleven compute shaders compile/create; GPU
checks cover normalization and stabilization/rejection. The user confirmed
improved SR glow and steadier native DLAA with a correct HUD/image, then reported
stable shadows/AO with the camera still. Exact standalone gameplay and broader
scene/settings/model validation remain pending.

The installer backs up replaced files in `bin\_wddlss_dev_backups`. To restore a
single-file build, close the game, restore that backup's `wddlss.addon64` and
remove `wddlss_core.dll` and `wddlss-development.json`. Old loaded copies in
`wddlss_loaded` may be removed with the game closed. Release packages continue
to use the single-file `build.bat` output.

## Warning

Watch Dogs has online features. Running add-ons in an online game is at your own
risk, including the risk of an account ban. Play offline.

Not affiliated with Ubisoft or NVIDIA.
