# theHunter: Call of the Wild

Initial D3D11 integration, verified locally against the Epic build `3366163`.
The user's AA choice is FXAA+TAA. The installed shader bundle and live captures
both identify the temporal resolve; shader names alone were not used as proof
that it executes.

## Confirmed temporal inputs

TAA pixel hash `04bebc56` executes on the immediate context before tone mapping.
Its bindings are scene colour at t0, history at t1, velocity at t2, and device
depth at t3. At native 1440p the colour is R11G11B10_FLOAT, velocity is
R16G16_FLOAT, and the depth resource is R32G8X24_TYPELESS. Depth is reversed.

The resolve reprojects by subtracting velocity from UV. The add-on converts
velocity to DLSS pixel motion as `-velocity * render_dimensions`. Saved static
frames contain zero motion on stationary geometry and nonzero motion in animated
regions; full creature, weapon and vegetation coverage remains unverified.

The first two floats of pixel cb1 are twice a centered Halton sample in clip
axes. Three captured consecutive samples matched the jitter in the vertex
projection. DLSS receives `(0.5*x, -0.5*y)` in render pixels. The core marks the
buffer bound at the resolve, and from then on the loader copies its first 48
bytes before Unmap; the game's TAA runs for the one frame before the first copy.
Up to 1.0.1 every constant buffer was copied whole, which is very slow on AMD
(`pitfalls.md`, "Frame rate"). The core validates the stored render-size fields
before using them. No additional viewport jitter is injected.

## Native and SR paths

Native DLAA replaces the HDR temporal resolve. A compute pass converts scene
colour to RGBA16_FLOAT, velocity to pixel units, and depth to R32_FLOAT. NGX uses
HDR, auto exposure, low-resolution motion and reversed-depth flags. Its output
is drawn back into the original temporal target, preserving the later game pass
sequence and HUD.

For SR, the temporal point saves the same frame's depth/motion/jitter and copies
the current scene into the game's low-resolution temporal target. The original
low-resolution post chain continues. At the final FSR EASU pixel pass
`e37b3c6f`, DLSS reconstructs the finished SDR picture using the saved inputs.
The following RCAS pass `140f74bf` presents the reconstructed result without
adding the game's sharpening again. Optional add-on sharpening operates once
after NGX and is kept out of its history.

The 1.0.1 sharpening revision keeps the five-sample output pass but doubles
its unsharp gain. The former strict min/max neighbourhood clamp suppressed
local extrema; a strength-scaled allowance of up to 25% of local colour range
now permits controlled overshoot. Negative values are clamped to zero, with no
upper SDR-white clamp, and alpha is retained. Zero still bypasses the pass.
The slider and saved 0�1 setting keep their format; game TAA/FSR mapping with
DLSS disabled is unchanged.

The experimental RenoDX integration keeps a separate SR/HDR flag; the NGX HDR
flag alone no longer identifies native DLAA. Its C interface exchanges versioned
flags and retained D3D11 views, avoiding ReShade class ABI differences between
the add-ons. HDR SR requires FP16 post color, decodes extended sRGB before NGX
and encodes the output into RenoDX's prepared float target. Successful HDR SR
evaluation was logged at 1280x720 and 1484x835 to 2560x1440. Manual captures
identified aliased HDR/G-buffer textures causing bright polygons and lighting
flicker before DLSS. A hot-loaded RenoDX core resets its post-color clones at
presentation, retaining original geometry formats until the next tone-map pass.
The user confirmed both artifacts disappeared and the HDR image looks good.
Broader HDR validation remains open. The final 1.0.1 standalone build and optimized RenoDX HDR release were then
installed without development cores/DevKit, and the user confirmed DLAA, SR,
lighting and brightness controls still work.

The manual Performance capture confirms 1280×720 input, 2560×1440 output, and
HUD composition after the upscale. This avoids replaying the post chain at full
resolution. Its remaining temporal artifacts and GPU cost need live profiling;
there is no measured FPS gain yet.

## Render scale

The engine's built-in FSR fractions observed in live logs are approximately
0.77, 0.67, 0.59, 0.5, and native. Its renderer settings hold requested/current
scale, mip bias and a target-rebuild flag. `src/render_scale.h` accesses only
these data fields after checking the PE timestamp, module bounds, writable data
pages, finite scale/bias ranges, and the live settings pointer. It does not
change executable instructions or read/write the user's save files.

Overrides include 1, 2/3, 0.58, 0.5 and 1/3. The last was live-confirmed to create
an 853×480 scene and a successful 2560×1440 DLSS output. Engine default restores
the original requested scale/bias while the add-on still owns the value.
Unknown executable versions disable this override, leaving engine FSR scaling
available for the initial integration.

## Sharpening control

The ReShade 0–100 slider also updates the version-checked renderer data used by
the game's TAA-sharpening buttons. The renderer maps a normalized amount `x` to
TAA strength `0.75*x` and FSR sharpening parameter `2-2*x`. With DLSS off those
game filters use the changed values; with DLSS on the original temporal/upscale
filters are replaced and the same amount controls the add-on's output filter.
This keeps sharpening out of DLSS history. The add-on saves its own preference;
the game menu can still display its previous saved setting. Original renderer
values are restored on shutdown while still owned. Unknown versions retain only
the add-on output slider. No preference/save files are rewritten.

## Development and validation

The stable loader owns shader bytecode/hashes, bound-shader metadata and CPU
constant-buffer snapshots. Core swaps keep this metadata, stop NGX and release
the old core's resources before a replacement initializes them. Metadata event
handlers never enter the render/reload gate or call D3D with their mutex held.
Rendering callbacks reject reentrancy from the add-on's own work.

All HLSL strings and both C++ components built successfully. The user manually
captured normal native DLAA and Performance SR, then confirmed the 853×480
override. The user also played the single-file release, checked model K/default
switching and disabled hotkeys, and confirmed the updated sharpening slider with
DLSS enabled and disabled. NGX reported successful initialization, availability, feature creation
and evaluation. These checks do not establish all model hints, animal motion,
scope/binocular behavior, other resolutions/builds, HDR-display support or FPS
improvements. Raw captures, game shaders/disassembly and private analysis tools
remain outside git. See [theHunter README](../thehunter/README.md).
