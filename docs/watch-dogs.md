# Watch Dogs (2014)

Add-on: `watchdogs/`, released as v1.0.0 and v1.1.0. DLAA and super resolution.
Set the game's anti-aliasing to **Temporal SMAA**.

## The game

- D3D11 only, no native DLSS. The main module (`Disrupt_b64.dll`) is protected
  with VMProtect: its code cannot be read from the file or patched at run time
  (a patch was refused with an access error; the add-on does not try to get past
  that). Options are FXAA, SMAA, Temporal SMAA, MSAA and TXAA; the engine imports
  the TXAA resolve.
- **Temporal SMAA does not jitter the camera**: the matrices show none. The
  add-on injects the jitter itself.
- Velocity: written by skinned meshes and cars from their previous bone and world
  matrices. Convention: `current UV - previous UV`; an x above 1 means "subtract 2"
  (a flag), and y equal to -1 means "none written": use camera reprojection from
  depth and the previous view-projection matrix.

| Pass | Hash |
|---|---|
| Temporal resolve (inputs: depth R24G8, linear HDR colour before exposure, velocity R16G16F, history) | `3b0f9412` |
| Copy of the result back to colour | `bb902126` |
| Resolve variant used when rendering below native (no history blend) | `679f923e` |
| Spatial SMAA | `8a42a2cd`, `071e184d`, `1a091913` (the last blends) |
| HUD | draws with a `FireUiPrimitive` constant buffer into the render-size target |
| Final copy to the back buffer | `d7160b9a` |
| Depth of field downsample / composite | `fc0ef966` / `e5da6ffc` |
| RenoDX's output shader | `dbb1e269` |

## The render scale lever

The hard part. Findings, in the order they came:

1. `OutputScalingFactor="0.667"` in `GamerProfile.xml` had **no effect**. Neither
   did re-applying the resolution in game.
2. The engine's frame setup has a supersampling path (render size times a
   factor). `SuperSampling="1"` in the profile did not turn it on, and a patch to
   force it was refused (code is locked).
3. A data route: the render size lives in the view object the renderer keeps. A
   live write was accepted but the engine put 2560x1440 back within a second
   (refilled every frame, source not found).
4. **Solved.** The view setup does: if `OutputScalingFactor` is **above 1**, render
   size = surface size / factor. So `1.5` is 67% (0.667 was the wrong direction).
   No patch needed.
5. Live change: write that float into the running game's config object after
   checking it. Memory layout belongs to one build.
6. The engine keeps its own copy of the saved factor, so a preset chosen in the add-on
   was not remembered. The add-on now saves it in the ReShade settings and
   re-applies it at the first scene.

## How it was built

- **DLAA** first: the add-on injects an 8-phase Halton jitter as a viewport offset on
  scene-depth draws and replaces the resolve with DLSS. "Works quite good."
- A one-pixel blue line at the bottom and right (negative viewport offset leaves
  the first row and column unwritten): the add-on copies the neighbour in.
- **Super resolution, design A:** skip the resolve and spatial SMAA, run DLSS on the
  tonemapped frame before the HUD, redirect the HUD to a display-size target, let
  the game's last copy show it. Design B (DLSS at the resolve, NFS style, resize
  the later passes) was kept as the fallback and never needed. Live quality
  switching, the HUD and pause menu looked right from the first try.
- Which draws to jitter was first "more than 4 vertices", then "the vertex shader
  uses a projection matrix" (tried against the headlight flicker; the depth
  correction below was the real fix).
- Phase count grows with the square of the scale.

## Flicker, in the order it was found and fixed

| Symptom | Cause | Fix |
|---|---|---|
| Car headlights and lit surfaces flicker, grid on a kerb | Shaders rebuild positions from depth assuming no jitter | **Depth correction**: shaders that read scene depth get a copy with the offset removed. Only the slots still holding the add-on's copy are restored (first try turned the picture red by overwriting newly bound slots) |
| HUD label ("Explode") flickers when upscaling | The HUD mask lookup is in render coordinates | Rescale that constant per masked HUD draw on the GPU |
| Fence flickers when upscaling | Depth correction extrapolated across one-pixel gaps and pushed surfaces to depth 1 (sky) | Thin features use slope 0; never promote to sky |
| Distant lights flicker in the depth of field blur | The game's DOF blurs the jittered input | **Stable depth of field**: temporal accumulation of the DOF downsample input. First version ghosted: added depth rejection, a tighter clamp and motion weighting |
| NaN/negative values at the resolve | Hypothesis for black rectangles in the headlight pool | Cleanup at the resolve (not separately confirmed) |
| Power lines look jagged in DLAA | RCAS sharpening at 0.5 hardened thin wires (simulated offline) | Lower the sharpness; suggested, outcome not recorded |

Also added because the game has none: a **depth of field** switch (pass-through of
the composite).

## Texture mip bias

`log2(render / output)` plus an offset, default -0.5. The sliders for jitter
strength and the mip offset were added to diagnose; the offset had no visible
effect on the kerb pattern, and lowering the jitter strength to 0.18 stopped the
flicker but looked bad (the depth correction was the real fix).

## HDR with RenoDX

- RenoDX widens the frame to 16-bit **linear**. Its output shader applies the
  sRGB encode itself. The add-on's own gamma 2.2 on top made darks crush under
  DLSS. Fixed: the add-on's HDR path treats the frame as linear.
- The first picture was blurry when the game started on an upscaling preset:
  DLSS was created before the HDR frame existed (the SDR path rejects a 16-bit
  frame). Fixed by creating it after.
- Below native, the add-on swaps in RenoDX's output shader for the game's final
  copy.
- Both confirmed in game.

## OptiScaler and DLSS 5 Neural Rendering

Many OptiScaler builds were tried; most crashed or gave a black screen at first.
The root cause of the freezes was the add-on, not the builds: **it cast OptiScaler's
D3D12 command lists to D3D11**. Fixed with `device_api` checks (the released
v1.0.0 has the bug).

- NR then worked. RenoDX plus NR reported "a shader could not compile": all of
  OptiScaler's D3D12 `CreateRootSignature` calls failed while RenoDX was loaded.
  With RenoDX parked, NR worked. The fix is a copy of RenoDX with its ReShade
  handlers patched to skip D3D12 devices (57 handlers; the stub code was tested
  offline). Confirmed in game: HDR, NR and DLSS together. Reapply the patch after
  any RenoDX update.
- Layout that worked: OptiScaler as `winmm.dll`, ReShade as `dxgi.dll`; or
  OptiScaler as `dxgi.dll` with ReShade renamed `ReShade64.dll` and `LoadReshade`
  on (needed with one fork, which crashed when hooking the DXGI factory).
- Installing NR needs `nvngx_dlssnr.dll`; settings `Dx11Upscaler=dlss_12`.

## Not fixed

- Text on slowly turning tyres is blurry (probably no vectors for wheels; not
  investigated).
- A little flicker on very small distant things; fence mesh can shimmer in fast
  motion.
- Graphics settings other than Ultra are untested.
- Frame generation: the user asked about a DLSS-G integration; a small proof was
  proposed, not started.
