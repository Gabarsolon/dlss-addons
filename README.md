# NFS 2015 DLAA

Real DLAA for Need for Speed (2015, PC), as a ReShade add-on. It replaces the
game's temporal anti-aliasing compute shader with NVIDIA DLSS at native
resolution, fed with the game's own colour, depth, motion vectors and camera
jitter. No optical-flow estimates.

**Status: early.** DLAA runs in game. Jitter handling and the sharpness slider
are new and not yet verified in game. Tested only with one install, at
2560x1440 on an RTX 5060 Laptop GPU.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `NFS16.exe` (Direct3D 10/11/12).
- `nvngx_dlss.dll` in the game folder, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.

## Install

1. Copy `nfs16dlaa.addon64` and `nvngx_dlss.dll` next to `NFS16.exe`.
2. Start the game and set anti-aliasing to **TAA**.

Remove other tools that hook DLSS or add their own DLAA (OptiScaler,
DLSS5-Feeder), or they will interfere.

## Controls

ReShade overlay, Add-ons tab, **NFS16 DLAA**:

| Setting | Key | Meaning |
|---|---|---|
| DLAA | F8 | Off gives you the game's own TAA, for comparison |
| Jitter | F9 | Sign of the jitter passed to DLSS. Leave on *Normal* unless it looks worse than another mode |
| Sharpness | | 0 (off) to 1, RCAS applied to the DLSS output |

Log: `nfs16dlaa.log` in the game folder.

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
the shader's constants. They are read back a few frames late to avoid stalling
the GPU, and the current value is predicted from the repeating sequence.

A game update that changes the shader would stop the add-on from finding it.
`tools\probe` is the capture add-on used to locate the pass.

## Warning

Need for Speed is always online. Running add-ons in an online game is at your
own risk, including the risk of an account ban.

Not affiliated with Electronic Arts, Ghost Games or NVIDIA.
