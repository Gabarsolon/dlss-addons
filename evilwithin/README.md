# The Evil Within (2014) DLAA and Super Resolution

[GitHub download](https://github.com/Gabarsolon/dlss-addons/releases/tag/evilwithin-v1.0.2) · [Nexus Mods](https://www.nexusmods.com/theevilwithin/mods/76)

**Pre-release 1.0.2.** [Download](https://github.com/Gabarsolon/dlss-addons/releases/tag/evilwithin-v1.0.2).
Works with the game's post effects off and with motion blur off. Both were
user-confirmed in development builds; the exact 1.0.2 binary has not been played.
Keep the game's anti-aliasing set to **FXAA**. See [INSTALL.txt](INSTALL.txt) and
[RELEASE_NOTES.md](RELEASE_NOTES.md) for setup and tested limits.

## Install

Requires the Windows x64 Direct3D 11 version of **The Evil Within (2014)**,
an NVIDIA RTX GPU, [ReShade with full add-on support](https://reshade.me),
the x64 Microsoft Visual C++ Redistributable, and `nvngx_dlss.dll` from
[NVIDIA](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel).
ReShade, the DLSS runtime and SDK files are not included.

With the game closed, extract the release ZIP next to `EvilWithin.exe` and
place `nvngx_dlss.dll` there too. Install ReShade for Direct3D 10/11/12.
Set the game's anti-aliasing to **FXAA**. Motion blur may be on or off.
Open ReShade with Home, then **The Evil Within DLSS**. Choose **DLAA (100%)**
or a Super Resolution render scale. F8 toggles the add-on.

The release is one file, `tewdlss.addon64`; no core DLL, REFramework, proxy
DLSS mod or configuration file is needed. Settings save to `tewdlss.ini`.
Upgrades preserve existing choices. Remove an older development loader/core
before installing; do not keep two active copies of this add-on.

| DLSS input | Source |
|---|---|
| Colour | 8-bit input of the final post pass (after motion blur, before grain and grading) |
| Depth | The game's scene depth |
| Motion | Camera only: native camera-motion pass when present, otherwise lighting/fog camera history. Moving characters have none |
| Jitter | **Extra jitter** is on by default at 100% strength and shifts the scene geometry viewport by under a pixel |

**Sharpness** (off by default) sharpens the DLAA output, before grain and
grading. **Particle clarity** (off by default) marks thin effects such as rain, tells DLSS to rely
less on earlier frames there and blends the current frame back in; 0 turns it off.

## Overlay

- **Render scale**: Engine's own scale, DLAA (100%), Quality (67%), Balanced (58%),
  Performance (50%), Ultra performance (33%) or Custom. The add-on writes the engine's
  `rs_enable`, `rs_forceFractionX` and `rs_forceFractionY`; DLSS upscales the result at
  the final pass. Engine's own scale puts back the values found at start.
- **DLSS model**: Default (DLSS decides), E, F (deprecated), J, K, L, M. The
  add-on sets the preset hint; Default sends none.
- **Sharpness**, **Particle clarity**, **Extra jitter** (jitter phases grow as the
  render scale falls).
- **Texture mip bias (upscaling)**: while rendering below the output size the
  game's samplers get a negative mip bias of `log2(scale) + extra`. The game's
  textures are virtual textures sampled through a page table; its sampler is not
  anisotropic, so only **Every sampler with mips (page tables too)** (the default)
  sharpens them. The other targets leave them blurry.
- **Disable game post effects** (off by default): sets the game's `r_skipGlare`
  live, removing its final grading, grain, glare and lens pass. DLSS then runs at
  the final screen blit. Unticked, a value set in the game's own config stays.
- **Borderless window**: drops the window frame and moves it to the monitor's top left.
  Keeps the client size; set the game's resolution to the desktop's. Untested.

In the game set anti-aliasing to **FXAA** (its pass is skipped while DLAA runs).
Version 1.0.1 accepts motion blur on or off. Version 1.0.0 required it on.

## Defaults

These apply to a new INI or a missing setting. Existing saved choices take precedence.

| Option | Default |
|---|---|
| DLSS/DLAA enabled | On |
| Render scale | Engine's own scale (no override) |
| Custom scale | 100% |
| DLSS model | Default (DLSS decides) |
| Sharpness | 0 / off |
| Particle clarity | Off (0%) |
| Extra jitter | On at 100% strength |
| Texture mip bias | On while upscaling |
| Extra mip bias | -0.50 |
| Mip bias target | Every sampler with mips, including page tables |
| Borderless window | Off |
| Disable game post effects | Off |
| Disable vsync | Off |
| Enable hotkeys | On |
| Development jitter inversion X/Y | Off; not saved |

## Development install

### Motion blur off support

Version 1.0.1 reconstructs camera motion from lighting/fog
camera history when the motion-blur pass is absent. Keep the game's FXAA selected;
Motion Blur can remain off. The overlay reports **Motion: lighting/fog camera
history** when that path is active. The native camera-motion pass is preferred
when present. First use, missed camera frames, source changes and resolution
changes reset temporal history.

The user confirmed the hot-swapped development core runs DLAA with blur off.
The shader math passed isolated D3D11 software and NVIDIA hardware checks.
The exact single-file 1.0.2 package remains unplayed; gameplay testing used the development core.
It does not establish a fix for the crash reported while changing motion blur.

### Build and hot reload

The public package is built with `build_release.bat`, then
`python tools\package_release.py`. Output is in `build/release/1.0.2/`.
This uses the same rendering path as the standalone build below, but compiles
out F11 captures, development inversion controls, draw diagnostics, benchmark
file polling and memory CSV diagnostics. F8 and Enable hotkeys remain available.
The source build requires C++20 with the Visual Studio 2022 x64 build tools.

Next to `EvilWithin.exe`: ReShade 6.8 with add-on support as `dxgi.dll`,
`nvngx_dlss.dll`, `tewdlss.addon64` and `tewdlss_core.dll`.

```
build_dev.bat                      rem loader and core
build_dev.bat core                 rem core only
tools\install_dev.ps1 -CoreOnly    rem safe while the game runs
```

A change to `src/loader.cpp` or `src/host.h` needs the game closed and the full
install (`tools\install_dev.ps1`).

### Automated performance checks

`tools/benchmark.py` controls the running development or standalone test build through
files. It needs no keyboard input, focus change or windowed mode. Leave the game
in one scene: a paused or minimized game may stop presenting, and a moving camera
or changing focus makes comparisons unreliable.

```
python tools/benchmark.py --game "<game folder>" --cases baseline
```

Measurements have a warmup and a bounded duration. The harness changes no renderer
settings, engine variables, saved choices or CPU affinity. Requests expire after
ten seconds if not accepted. Earlier engine-variable experiments were withdrawn
after rapid RAM growth was reported. Allocation tracing and a standalone
reproduction later identified accumulating ReShade 6.8 pipeline-destruction
callbacks triggered by our global listener. Shader lifetime tracking now avoids
that path. The initial fixed gameplay run no longer showed the former runaway
growth; longer-session coverage remains unverified.

Measurements require at least 8 GiB of available RAM and commit capacity to start.
While presenting, they check memory every 100 ms and stop if private memory grows
by more than 256 MiB or either reserve falls below 6 GiB. This stops measurement,
not the game or an independent memory leak. These guards are not yet verified in
game. Frame timing, focus state, DLSS activity and memory readings go to
`tewbenchmark/results-v3.csv`; GPU samples go to a separate CSV. These are timing
measurements, not shader/frame captures. Keep local request files and renderer
data out of git. GPU samples are device-wide, so other GPU work can affect them.

`build.bat` builds `build/standalone/tewdlss.addon64`: the same renderer linked into
one DLL without the development loader's per-callback hot-reload lock. Install
with `tools/install_standalone.ps1` while the game is closed. It does not use
`tewdlss_core.dll` and cannot reload core changes live. This is an unpublished test
build. The user reported the same FPS as the development build before the RAM
fix. The initial gameplay check supports the RAM fix; its performance effect has
not been measured. Shader lifetime tags keep the loader module mapped until process
exit; development core hot reload remains supported.

For passive memory monitoring, `build.bat memory` produces
`build/memory-diagnostic/tewdlss.addon64`. With the game closed,
`tools/install_standalone.ps1 -Diagnostic` installs it. It records process memory,
DLSS feature/camera creation, shader bytecode size and sampler-cache counts every
two seconds in `tewdlss-memory.csv`; it makes no captures or automatic test changes.

The earlier automatic memory shutoff has been removed. Logging never disables
the add-on, changes settings or terminates the game. The legacy `stopped` CSV
column is kept for compatibility and is always zero in new runs. The separate
benchmark's memory checks stop timing measurements only; they do not disable DLAA.

`build.bat memory-native` and `tools/install_standalone.ps1 -NativeDiagnostic`
prepare/install a narrower comparison: DLAA at the game's own render size, with
no engine scale/vsync writes, borderless changes, added jitter, sampler bias or
particle snapshots. Saved choices remain in the INI; its overlay offers only
DLAA and hotkey toggles. The earlier native comparison also reproduced the RAM
growth; this mode remains available for diagnostics.

`SDK` points at the ReShade, ImGui 1.92.5 and NGX files (default `external\`):

```
%SDK%\reshade\include\reshade.hpp
%SDK%\imgui\imgui.h
%SDK%\ngx\nvsdk_ngx.h
%SDK%\ngx\libs\nvsdk_ngx_d.lib
```

The benchmark does not run in the release build.

## Controls

- **F8**: DLAA on or off.
- **F11** (development/test builds only, or the overlay button): capture three frames into `tewcapture\` in the
  game folder. Captures contain game shader bytecode; keep them out of git.
- **Enable hotkeys** at the bottom of the overlay disables all add-on shortcuts.

## Known limits

- Motion vectors describe camera motion only. Moving characters and effects
  can leave trails; per-object motion is not reconstructed.
- DLSS reads the 8-bit scene. With motion blur enabled it receives the blurred
  image; blur off uses lighting/fog camera history. That path is initially
  user-confirmed at DLAA; long sessions and broad mode coverage remain unverified.
- Low render scales do not guarantee high GPU utilization or an FPS gain.
  The remaining bottleneck has not been isolated.
- One early Ultra Performance experiment crashed with heap corruption; its
  cause was not established. Later low-scale sessions ran, but long sessions,
  repeated scale changes, cutscenes, other GPUs and resolutions remain unverified.
- The previous rapid RAM growth was traced to pipeline-destruction callbacks.
  The fix passed isolated tests and an initial gameplay check. This does not
  establish long-session stability or a fixed memory ceiling.
- Borderless handling, non-default DLSS models and HDR interoperability have
  not been separately validated. No RenoDX HDR package is included.

For reports include `tewdlss.log`, `tewdlss-loader.log`, `ReShade.log`, GPU,
driver, output resolution, render scale, motion-blur setting and reproduction steps.

Play offline.
