# Watch Dogs DLSS

DLSS for Watch Dogs (2014, PC), as a ReShade add-on: DLAA at native resolution,
or DLSS upscaling with the HUD and menus drawn at screen resolution. It uses the
game's own colour, depth and velocity buffers. No optical-flow estimates.

**Status: early.** Tested on one PC only: 2560x1440 SDR, RTX 5060 Laptop GPU,
Ubisoft Connect version.

## Requirements

- An NVIDIA RTX card.
- [ReShade](https://reshade.me) **with full add-on support**, installed for
  `bin\Watch_Dogs.exe` (Direct3D 10/11/12).
- `nvngx_dlss.dll` in the `bin` folder, from NVIDIA's
  [DLSS repository](https://github.com/NVIDIA/DLSS). Tested with 310.8.0.

## Install

1. Copy `wddlss.addon64` and `nvngx_dlss.dll` into the game's `bin` folder.
2. Start the game and set anti-aliasing to **Temporal SMAA**.

Remove other tools that hook DLSS or add their own DLAA (OptiScaler,
DLSS5-Feeder, DLSS 5 add-ons), or they will interfere.

## Controls

ReShade overlay, Add-ons tab, **Watch Dogs DLSS**:

| Setting | Key | Meaning |
|---|---|---|
| DLSS | F8 | Off gives you the game's own picture, for comparison |
| Jitter | F9 | Sign of the camera jitter. Leave on *Normal* |
| Quality | | DLAA 100%, Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%. Applies at once |
| Jitter strength | | Leave at 1.0 |
| Texture mip offset | | Texture sharpness when upscaling, default -0.5. Higher is blurrier |
| Depth correction | | Leave on. Off brings back flicker in lights |
| Sharpness | | 0 (off) to 1, RCAS applied to the DLSS output |

Log: `wddlss.log` in the `bin` folder.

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
- Not tested with HDR mods. RenoDX for Watch Dogs changes the frame formats the
  add-on looks for.
- Passes are found by a hash of their shader. Graphics settings other than the
  ones tested (Ultra) may use shaders the add-on does not recognise.

## How it works

- **Jitter.** The game's Temporal SMAA does not jitter its camera, so scene
  geometry is drawn with a sub-pixel viewport offset.
- **Depth correction.** The game turns depth back into positions assuming no
  jitter, which made lit surfaces flicker. Shaders that read the scene depth get a
  copy with the offset removed. DLSS gets the real one.
- **DLAA.** DLSS replaces the temporal resolve, on the linear HDR frame.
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

## Warning

Watch Dogs has online features. Running add-ons in an online game is at your own
risk, including the risk of an account ban. Play offline.

Not affiliated with Ubisoft or NVIDIA.
