# Pitfalls, by symptom

What a thing looked like, what it turned out to be, and where. Check this before
spending an evening on a symptom that has been seen.

## Nothing happens

| Symptom | Cause | Game |
|---|---|---|
| Picture upside down after changing a viewport in Vulkan | ReShade reports Vulkan viewports flipped (y = H, height = -H); undo that before calling the driver | DOOM 2016 |
| Thin edges look jagged although DLSS's output is smooth | Two sharpening passes after DLSS, the add-on's and the game's | DOOM 2016 |
| Faint transparent rectangles or an old outline stuck on the screen after a live reload | The new core sets a shared hook, then the old core's stop clears it; a pass whose game draw was skipped then never updated its image. Clear only your own hook, and do not skip a game draw before its replacement has run | DOOM 2016 (Vulkan SR) |
| Wires thinner than a pixel stay stepped in DLAA, also with all sharpening off | DLSS keeps them in one pixel row, about like a box filter. Let DLSS write 1.5x the screen's size and scale down with Lanczos-3: about half the steps offline, no blur. Blurring edges instead looked too soft to the user | DOOM 2016 (user check open) |
| The game process ends with `0xc0000409` on exit, everything fine until then | A static `std::thread` that finished but was never joined; its destructor ends the process. Join it when the core stops, and do not let a static own it | DOOM 2016 |
| DLAA on, picture unchanged | Depth direction unknown: a gate waited for a depth clear that the loader filtered out (under 1280 wide, to skip shadow maps) | AC Syndicate |
| DLAA on, picture unchanged | The pass runs on deferred contexts; the add-on only looked at the immediate one | AC Syndicate |
| "Not running" in the overlay | Wrong anti-aliasing mode in the game, or a game update changed a shader (hash) | all |
| HUD draws vanish | Only draws with a known shader hash were forwarded; the HUD draws had hash 0 | AC Syndicate |

## Flicker or shimmer

| Symptom | Cause | Game |
|---|---|---|
| Flicker over the whole image | Jitter sign inverted, or extra offsets beyond half a pixel | AC Syndicate |
| Shimmer on every object, standing still | Motion vector texture includes the jitter, or is too coarse for the camera's slow sway | AC Syndicate |
| Horizontal shimmer and slight ghosting, jitter sign right | A float-precision value scaled the motion pass's uv (1.0003 instead of 1): up to 0.4 px of wrong motion, different every frame. Found by recording 32 frames of inputs and comparing the vectors with the real image motion | Wolfenstein TNO |
| Faint small copy of an object towards one corner, only with SR; reflections in the wrong place | The game's SSR trace samples the full target while the scene only fills the render area. Bind stretched, full-layout copies of its inputs for that draw | Wolfenstein TNO |
| Heavy blur outside one sharp rectangle, only with SR and depth of field on | A GL blit that stretches the scaled depth obeys the scissor test; the game has its scissor on the render area there, so depth outside it stayed 0 (nearest). Turn the scissor test off around every blit of your own and restore it | Wolfenstein TNO |
| Lit surfaces and headlights flicker | Shaders rebuild positions from depth that is shifted by the viewport offset | Watch Dogs |
| Small shading on flat ground fades at low SR scales, shadow maps identical | Ambient occlusion rays test a depth copy reduced below the render size, farthest pixel kept; give them render-size depth | DOOM 2016 |
| Sun shadows flicker | The same, in the shadow lookup | AC Syndicate |
| Fence gaps flicker | Depth correction extrapolated across a one-pixel gap to the far plane | Watch Dogs |
| Distant lights flicker in depth of field | The game's DOF blurs the jittered input | Watch Dogs |
| Neon loses its glow with native DLAA | DLSS's independent exposure estimate suppressed bright emissive detail; supplying the game's checked HDR exposure restored the glow in play | RE3 |
| Label in the HUD flickers | A mask lookup in render coordinates, HUD drawn at screen size | Watch Dogs |
| Grid pattern on a surface | Went away with jitter off; suspected the same depth reads (the depth correction was not separately checked against it) | Watch Dogs |

## Edges and lines

| Symptom | Cause | Game |
|---|---|---|
| One-pixel blue line at the bottom and right | Negative viewport offset leaves the first row and column unwritten | Watch Dogs |
| Bright band along the bottom and right while moving | The same, smeared by fog and motion blur. Fill the row and column before the game's motion blur, not just before DLSS | AC Syndicate, Watch Dogs |
| Dark rims on edges | Depth correction took the neighbouring pixel's depth | AC Syndicate |
| Black horizontal stripes in DLSS output (one frame in twelve) | Jitter given to DLSS beyond about half a pixel; suspected | AC Syndicate |

## Ghosting

| Symptom | Cause | Game |
|---|---|---|
| Ghost on every object | Coarse motion vectors, camera sway | AC Syndicate |
| Ghost on a character's own animation | No motion vectors for characters | AC Syndicate |
| Ghost after a stable depth of field accumulation | No rejection; added depth rejection, a tighter clamp and motion weighting | Watch Dogs |

## Colour and brightness

| Symptom | Cause | Game |
|---|---|---|
| Crushed shadows in HDR | The add-on applied a gamma curve to RenoDX's linear frame | Watch Dogs |
| Blurry first picture in HDR | DLSS created before the HDR frame existed | Watch Dogs |
| Picture turns red | A restore at the next draw overwrote slots the game had bound since | Watch Dogs |
| Picture dark, ambient light missing, after a resolution change | A direct jump from one size to another; go through 50% and wait | AC Syndicate |
| Picture white after a resolution change | The game's auto exposure ran away (over 100000); another resize cures it | AC Syndicate |
| Black output from DLSS, success reported | Needed the feature created again | AC Syndicate |

## Freezes and crashes

| Symptom | Cause | Game |
|---|---|---|
| Freeze with OptiScaler | The add-on cast OptiScaler's D3D12 command lists to D3D11. Check `device_api` | Watch Dogs, probably NFS |
| Crash after loading | A lock re-entered from ReShade's `destroy_resource` | NFS 2015 |
| Hang leaving the garage | ABBA deadlock between the add-on's lock and D3D's, in `destroy_resource` on a loading thread | NFS 2015 |
| Black screen with OptiScaler | The EA app's in-game overlay | NFS 2015 |

## Memory growth

| Symptom | Cause | Game |
|---|---|---|
| RAM grows even after DLSS evaluations stop; shader/sampler caches stay constant | A global `destroy_pipeline` listener makes ReShade 6.8 append destruction-notifier callbacks to repeatedly requested, cached blend/depth/rasterizer states. Track shader lifetime with a deduplicated private COM tag instead. Reproduced without the game or DLSS; the first fixed gameplay run no longer showed the runaway | The Evil Within |

## Frame rate

| Symptom | Cause | Game |
|---|---|---|
| Large frame rate loss on AMD only, the same with DLSS toggled off | The add-on read every mapped constant buffer back on Unmap. AMD's immediate context maps dynamic buffers write-combined, where a read costs about 14 µs per KB (Radeon 610M; about 0.02 µs on an RTX 5060). Read back only the bytes needed, from the one buffer the pass uses. The RE2 and RE3 loaders still copy every buffer | theHunter |
| Low GPU use, poor frame rate | A blocking `Map` every frame, and a system call per draw | AC Syndicate |
| 6 ms of render-thread time a frame | Texture mip bias applied at every draw: all recording threads queue on one lock. Do it when the game binds samplers, with a per-thread cache | AC Syndicate |
| Less gain than the render scale suggests | DLSS (default model about 3.5 ms at 1440p on the test card) plus the add-on's own passes | AC Syndicate |

How to tell GPU bound from processor bound: switch to a cheaper DLSS model. Its
GPU time falls; if the frame rate stays and the card's load falls, the processor
is the limit. Time the add-on's draw hook per thread to see whose.

## Tooling traps

- Python edits to source through a shell: backslash escapes eat the file (`\v`
  became a vertical tab inside a path). Write scripts to a file.
- HLSL is compiled at run time; a clean build proves nothing about it. Compile every
  shader string with `D3DCompile` after editing. `cbuffer Pass` is a reserved name.
- A game that loses focus pauses itself and runs slower in the background: speed
  tests need the window focused.
- Hot-swapping code while the game runs: whatever the new core needs to know
  (the depth direction, say) must be learnt again or kept in the loader's state.
- Nothing in these notes needs a code patch, and the add-ons do not make one.
