# NFS 2015 DLSS

DLSS for Need for Speed (2015, PC), as a ReShade add-on: DLAA at native
resolution, or super resolution when the game renders below it. It takes the
place of the game's temporal anti-aliasing and is fed the game's own colour,
depth, motion vectors and camera jitter. No optical-flow estimates.

**Status: early.** Tested on one PC only: 2560x1440, RTX 5060 Laptop GPU, EA app
version, together with RenoDX HDR for this game. DLAA, upscaling, the garage and
switching modes in game work there.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `NFS16.exe` (Direct3D 10/11/12).
- `nvngx_dlss.dll` in the game folder, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.

## Install

1. Copy `nfs16dlss.addon64` and `nvngx_dlss.dll` next to `NFS16.exe`.
2. Start the game and set anti-aliasing to **TAA**.

Remove other tools that hook DLSS or add their own DLAA (OptiScaler,
DLSS5-Feeder), or they will interfere.

## Super resolution

Pick a **Mode** in the overlay. It applies at once:

| Mode | Render scale |
|---|---|
| DLAA | 100% |
| Quality | 67% |
| Balanced | 58% |
| Performance | 50% |
| Ultra Performance | 33% |

The add-on writes the new scale into the running game's render settings, and to
`Render.ResolutionScale` in `user.cfg` for the next start (the original file is
kept as `user.cfg.bak`). The texture mip bias is set when the game creates its
samplers, so it follows only after a restart. If the game's settings are not
where the add-on expects them, nothing is written to memory and the overlay asks
for a restart. Below 1 the game
renders and runs its post-processing small as before; DLSS writes a display-sized
copy at the TAA point, the full-resolution post passes are repeated on it, and the
engine's two-pass upscale is replaced with the result.

## HDR

Works with the [RenoDX](https://github.com/clshortfuse/renodx) add-on for this
game. When upscaling, the add-on's draws run after other add-ons' so the repeated
tonemap pass uses RenoDX's shader. With DLSS switched off (F8) below native scale
the picture is the game's own, where RenoDX cannot upgrade the smaller targets.

## Controls

ReShade overlay, Add-ons tab, **NFS16 DLSS**:

| Setting | Key | Meaning |
|---|---|---|
| DLSS | F8 | Off gives you the game's own TAA, for comparison |
| Jitter | F9 | Sign of the jitter passed to DLSS. Leave on *Normal* unless it looks worse than another mode |
| Sharpness | | 0 (off) to 1, RCAS applied to the DLSS output |
| Shortcuts | | Turns the F8 and F9 keys off if they clash with something else |

Log: `nfs16dlss.log` in the game folder.

## Build

Visual Studio 2022 Build Tools (x64). Point `SDK` at a folder containing:

- `reshade\include` from [crosire/reshade](https://github.com/crosire/reshade)
- `imgui` (headers, version 1.92.5) from [ocornut/imgui](https://github.com/ocornut/imgui)
- `ngx` (headers) and `ngx\libs\nvsdk_ngx_d.lib` from [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)

Then run `build.bat`. None of these are included here.

## How it works

The TAA resolve is a single compute shader, found by a hash of its bytecode:

| Slot | Game resource | DLSS input |
|---|---|---|
| t0 | depth (reversed) | depth |
| t1 | velocity, NDC, current minus previous | motion vectors, scale `(-0.5 W, +0.5 H)` |
| t3 | HDR colour | colour |
| u2 | TAA output | output |

Jitter comes from the jittered and unjittered inverse view-projection matrices in
the shader's constants, read from the constant buffer's mapped memory. A delayed
GPU copy of the same constants checks that read; the overlay shows mismatches.

The garage uses a second resolve with depth of field; both are hooked.

A game update that changes the shader would stop the add-on from finding it.
`tools\probe` is the capture add-on used to locate the pass.

## Warning

Need for Speed is always online. Running add-ons in an online game is at your
own risk, including the risk of an account ban.

Not affiliated with Electronic Arts, Ghost Games or NVIDIA.
