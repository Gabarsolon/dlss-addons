# The Evil Within 2



## Initial investigation (2026-12-11)



The installed `TEW2.exe` is x64, reports product The Evil Within 2, file version

1.0.0.0, and is 41,462,992 bytes. It imports `D3D11CreateDeviceAndSwapChain` from

`d3d11.dll` and `D3DCompile` from `D3DCOMPILER_47.dll`.



The executable contains native TAA-related setting names `r_TAASampleNum` and

`r_showRenderParmMotion`. This does not identify a usable motion texture or prove

the input layout. The first game's `mvpmatrixx`, `inverseviewprojectionmatrixx`

and `prevmvpmatrixx` names were not found in the executable; no first-game shader

hashes or camera layouts are carried over as rendering assumptions.



The game folder initially had no ReShade DLL, add-on or log. A separate

`evilwithin2/` development loader/core is prepared for manual capture. It reuses

the first game's deduplicated shader lifetime tracking with a distinct private

GUID, avoiding the global destroy_pipeline event and its ReShade 6.8 memory-growth

path. That initial capture-only core has since been replaced by the DLAA prototype

described below. It does not write engine settings.



Initial captures export pass metadata, shader bytecode and bounded constant

buffers only: at most 64 MiB pending staging and no texture readbacks. This is

enough to begin identifying TAA, camera matrices and velocity/depth bindings

without the large general texture exports used in the first game's investigation.

Captures are manual. Shader bytecode/disassembly and local captures stay out of git.



The initial loader/core built successfully and were installed with the game

closed. Installed hashes matched the build outputs. The user's existing local

ReShade 6.8.0.2155 DLL was copied into the previously clean game folder and

hash-verified. No game configuration was written and the game was not launched

by the agent.



## Native TAA and DLAA prototype



Captures 0–2 were unpaused gameplay, with TAA selected. Pixel shader `b5059b1a`

is a combined temporal resolve, transparent compositor and motion/blur export.

The core leaves this native draw running and replaces only visible HDR (MRT1),

preserving native temporal history (MRT0) and auxiliary motion/depth (MRT2).



| Binding | Meaning |

|---|---|

| TAA t0 | Standard depth; R32G8X24 typeless resource, depth SRV reads x |

| TAA t1 | Object motion, RG16F; native shader also reconstructs camera motion |

| TAA t2 | Current unfiltered opaque HDR, RGBA16F |

| TAA t3 | Separate transparent/additive layer, RGBA16F |

| TAA MRT0 | Native opaque temporal history, RGBA16F |

| TAA MRT1 | Visible HDR with transparent layer, R11G11B10_FLOAT |

| TAA MRT2 | Combined camera/object UV motion in xy, blur/linear depth in zw |



Native MRT2 xy is current-minus-previous in UV units. DLSS motion is its negative

times (width,height). Sky can have infinite linear depth in w; this must not

invalidate otherwise finite xy. Native visible composition is

`opaque × layer.a + layer.rgb`, clamped to 0–1024. The prototype applies that

composition after DLAA.

DLSS uses HDR, automatic exposure, standard depth and its default model/preset.

The NGX SDK maps zero-initialized exposure/pre-exposure fields to 1 internally;

those fields are not evidence of an exposure bug.



Build and all three embedded shader compilation checks pass. A private 32×32

GPU test of the actual preparation/composition shaders passes on WARP and NVIDIA:

HDR range, standard depth, motion scale/sign, non-finite motion handling and

R11G11B10 composition/clamping. Runtime logs confirm successful NGX initialization,

DLAA creation and evaluation at 2560×1440. The user reports that the image changes,

but bloom seems missing. Therefore visual correctness remains unverified.



## Sampling investigation



The native TAA CB0 phase and offset fields vary as a Halton sequence. They are

read from a bounded CPU update shadow (64 candidate buffers), matched to the

currently bound TAA constant buffer without GPU readback stalls. They are TAA

parameters, not sufficient evidence of actual rendered sampling offsets.



In stationary captures, native camera inverse matrices remain identical and the

motion-export geometry's current MVP equals its no-jitter MVP. An independent

opaque-geometry projection comparison found offsets below 0.001 pixels. Motion

xy is finite throughout and predominantly stationary. Viewport origins are zero.

The initial prototype therefore reported zero jitter to DLSS. The additional

sampling implementation below follows the user's request for more jitter and

changes actual scene sampling, camera reconstruction and matching DLSS inputs,

rather than merely feeding the varying native phase fields to DLSS.



## Bloom and DOF-off capture



Capture 3 is gameplay with DOF off and DLAA on. The combined TAA shader and its

bindings are unchanged. The DOF shader chain is absent. Native motion downsampling

and two motion-blur composites still run before luminance/bloom.



The luminance pass `2053a6e5` and bloom extraction `92f9235e` read visible HDR

downstream of the replaced MRT1. Bloom extraction also reads separate transparent

emission and effect buffers. Bloom downsampling/blur and final tone-map shader

`6003b880` remain present; the latter reads the final 640×360 R11G11B10 bloom

texture at t2. This rules out the entire bloom chain being skipped, but metadata

alone cannot determine where intensity is lost.



Core generation 5 adds same-frame colour evidence to the next manual F11 capture:

with DLAA on, first-frame opaque HDR, transparent layer, native visible HDR before

replacement, DLAA visible HDR after replacement and final bloom. With DLAA off,

the previous three-frame native-motion capture remains available. Both share the

existing 96 MiB texture staging cap; constant staging remains capped at 64 MiB.

The 1440p colour set uses 89,395,200 bytes. Other texture exports remain disabled.

Staging is released on capture completion/abort/reload. Captures still require

2 GiB physical/commit headroom and must be user-triggered.



`tools/analyze_hdr.py` reads these private RGBA16F/R11G11B10 exports (including

pitch), reports luminance/bright-pixel statistics and compares native/DLAA values.

Capture 4 confirms nonzero bloom. Mean native/DLAA visible HDR luminance is

0.0484802/0.0479301 (about 1.1% lower with DLAA). The native brightest 1% averages

1.01507/0.999887 (about 1.5% lower). This does not support a wholesale loss of the

bloom chain or justify blindly boosting exposure. These are measurements in that

scene, not proof that all bloom-related visual differences are resolved.



## Additional jitter: failed CPU copies and GPU replacement



The first experiment stored CPU constant-buffer uploads by resource pointer,

then bound private copies for draws. Capture 5 shows opaque HDR almost entirely

black (mean luminance 0.00045732), while unfiltered transparent fire remains

visible. Captured geometry constants include unrelated data and invalid matrix

values. A zero missing-input counter only proved a cache entry existed, not that

it represented the draw's GPU buffer version. It was rolled back. Per-thread

versions also left missing inputs and reduced scene lighting; this approach is

not used in the replacement.



The replacement shifts scene-geometry viewports and copies camera constants

through a private raw GPU buffer in the same command stream as the affected draw.

A small compute shader adjusts checked inverse/current/previous projection rows,

then copies the result to an add-on constant buffer. Native buffers remain

unchanged. Graphics viewport/constant bindings and all touched compute state are

restored before returning. The cache holds at most 32 contexts' private buffers

(maximum 8 MiB for two raw/copy pairs at 64 KiB each), and 1024 reflected shader

layouts. It does not retain native contexts or their potentially large state.

Resize/device destruction/core stop releases GPU ownership.



An eight-phase Halton sequence supplies pixel offsets. Strength scales the actual

viewport shift, inverse-camera corrections, previous projection adjustments and

NGX-reported offset. The native object-motion values remain unjittered. At the

native TAA pass, previous positions are projected with this frame's screen shift

so camera motion also excludes the added jitter. Other previous-frame projection

consumers use the previous frame's shift. Added jitter only runs with active DLAA.

It defaults off with 100% strength; the user's saved choice is preserved.



Private GPU tests on WARP and NVIDIA verify all eight phases at full and quarter

strength, actual rasterized sample locations, inverse-camera reconstruction,

stationary camera motion, graphics/compute state restoration and buffer versions

when another worker records competing uploads to the same logical resource.

These tests reproduce the versioning hazard without relying on game bytecode.



The live GPU implementation reports around 1200 projected draws and 17 camera

copies per frame, with zero missing inputs. Numeric opaque HDR measurements match

the no-jitter baseline. Manual capture 6 confirms restored scene lighting and

nonzero bloom; the user reports improved image quality but flicker. Its mean

native/DLAA luminance is 0.0644975/0.0636910; bloom mean is 0.00470771.



## Remaining flicker: jitter convention and transparent composition



The first GPU version treated the NGX offset as the sample footprint's movement,

opposite the actual rasterized projection offset. A headless test using the real

installed DLSS runtime and default model compared identical static scene samples

with the two signs: temporal variance was 0.000294907 versus 0.0000811093 (about

72.5% lower with the correct convention), across 64 measured frames after warm-up.

The rendered viewport and NGX now use the same screen-space offset. Inverse-camera

and previous-projection corrections follow that sign. The user confirms reduced

flicker after the correction, with some remaining.



Capture 6 also identifies an incomplete projected-draw test: particle shaders

such as VS `777db6d1` store MVP rows in x,y,w,z order. Requiring a contiguous

x,y,z,w matrix excluded these draws from viewport jitter even though their

projection is used. Geometry identification now checks the used x/y/w variables

independently; only camera buffers that are actually patched require checked row

offsets. The separate transparent layer is sampled at pixel + rendered offset

with a clamped bilinear sampler before composition, aligning it to DLAA's resolved

opaque output. With zero added jitter, this samples original pixel centers.



WARP/NVIDIA checks cover the particle row order and alignment of a transparent

HDR gradient across eight offsets, within R11G11B10 storage precision. The latest

particle/composition change was installed; the user still reports flicker.

F11 records the actual rendered jitter alongside native TAA parameter diagnostics.

Shader compilation checks pass.



## Capture 7: remaining flicker not localized yet



The three captured frames report rendered jitter (0.125,0.277778),

(-0.125,-0.277778), and (0.375,0.055556). Both immediate and deferred geometry

draws match these offsets. Evaluating the captured current inverse and previous

projection matrices over a 5×5 screen grid at three depth values gives maximum

stationary camera-vector magnitudes of 0.000118, 0.000175 and 0.000117 pixels.

These observations do not support another sign/phase error or a camera-motion

correction as the next fix. Native TAA history is not consumed by an earlier

opaque pass in this capture, so the proposed SSR/history-feedback explanation

is also unsupported. Only one HDR image was exported; temporal image variation

cannot be measured from it.



The new F11 mode, selected when DLAA and extra jitter are on, exports opaque

input and resolved opaque output from each of three frames. It crops the central

half-width rather than raising the existing staging cap. At 1440p the six

1280×1440 RGBA16F crops plus first-frame bloom total 89,395,200 bytes. Crop origin

and frame are recorded as TEMPORAL_ROI. The resolved captures precede transparent

composition and the game's post effects, allowing the next investigation to

determine whether visible flicker is already present in DLAA's opaque output.

`tools/analyze_hdr.py` reports adjacent/temporal differences and also compares

raw input aligned by the recorded jitter. The game was not running when this

diagnostic core was installed; next-launch loading/capture is pending.



Numeric energy diagnostics read back four floats at startup and every 300 frames,

without starting an F11 capture or saving images. They helped catch broken scene

lighting, and do not prove temporal or overall visual correctness.



## Capture 8: lighting variation and offline replay setup



The three colour/output pairs are valid and finite. Whole-crop temporal luminance

RMS is 0.019326 in raw input, 0.013472 after aligning raw samples by recorded jitter,

and 0.001342 in DLAA's resolved opaque output. In the inspected narrow window area,

aligned input RMS is 0.027230 versus 0.001882 resolved. A nearby wall area is

0.042221 versus 0.001961. These reductions do not establish that the remaining

visible variation is acceptable.



The user's reported hand fluctuations are stronger: the inspected left hand

region has aligned input mean luminance 0.05382/0.04399/0.05444 across the three

frames, versus 0.05110/0.04436/0.05118 resolved. Local temporal RMS is 0.011445

input and 0.008038 resolved. The right forearm region is 0.004897 versus 0.003064.

The variation therefore starts before DLAA and is suppressed less on the hands.

The user confirms it does not happen with native TAA. This rules out dismissing

it as an acceptable fire-light effect, but does not yet distinguish inadequate

motion/timing inputs from a renderer-specific denoising requirement.



Native object-motion export multiplies current-minus-previous UV by a captured

scale of 1. The native TAA blur-step flags are all 1 in these frames, so the

known blur-off zeroing condition is not active. The native subsurface-scattering

passes are present before TAA, but their presence alone does not establish cause.

No additional rendering filter has been added on these observations alone.



The next manual F11 mode replaces the resolved-image crop with native MRT2 motion

and linear depth, retaining the colour crop and the 96 MiB staging cap. Present

timing and full render extents are logged as REPLAY_INPUTS. `tools/prepare_replay.py`

converts these private crops into replay binaries, preserves velocities in full

render pixels despite cropping, and reconstructs standard device depth from

linear depth. Depth has captured half-float precision, and repeating three frames

does not recreate the game's exact existing history; offline trials are diagnostic.

A private headless NGX helper can compare the current path with measured frame

timing using these actual inputs, without changing game settings or forcing a

DLSS model/preset.



While inspecting the diagnostic CPU TAA parameter shadow, full-buffer updates

were found to use UINT64_MAX even for small constant buffers. The reader now

checks the actual constant-buffer extent before accessing the 176-byte layout.

This changes diagnostics only, not rendering or jitter decisions. The core

build passes and the installed file matches the build output.



## Captures 9/10: extra-jitter-only fault and ray correction



Both captures contain valid colour/motion/linear-depth crops. In capture 10,

maximum motion magnitudes are 1.078, 1.074 and 1.205 pixels; the static window

region has zero motion. Hand medians are around (0.14–0.21,-0.23–-0.28) pixels

on the left and (0.39–0.41,-0.10–-0.14) on the right. No implausible large vectors

were observed. Reconstructed standard depth spans 0.955151–1. Captured frame

times are 14.872, 32.996 and 30.260 ms.



Headless replay with default zero timing and recorded timing produces identical

results: whole-crop temporal RMS 0.00136115; left hand 0.00528464; right hand

0.00557455; window 0.00213974. Do not treat frame timing as a proven fix. The

user explicitly confirms that turning off only extra jitter stops the flicker.

That narrows this to jitter integration; adding a blur/temporal filter to hide

it would not address the established trigger.



Two concrete projection-consumer defects were found and corrected:



- GPU particle/collision simulation reads scene depth at t9 in PS `9ad9eeec`.

  The depth-consumer check only examined t0–t3. It now checks t0–t15, and pixel

  shader forward MVP projection is corrected together with its inverse.

- Depth-blended model VS `811b0f06` and `27e099c6` derive near/far ray varyings

  from their own MVP clip position before the viewport transform. Moving their

  viewport already makes these unmodified rays follow the sampled scene point.

  Applying the inverse-camera correction again displaced those rays twice.

  Keep the inverse unchanged for these identified shaders when their geometry

  viewport is shifted. Also recognize projected draws reading scene depth even

  when the main scene DSV is not bound, as in the latter model pass.



A synthetic GPU test now covers the model's clip-derived ray as well as PS

projection/reconstruction. Restoring the old double correction reproduces an

incorrect 0.015625 normalized ray component at one test phase. The corrected

case passes all eight phases at full/quarter strength, on immediate/deferred

contexts, on WARP and NVIDIA. A scene-depth consumer using t9 with no DSV is

covered too. Native bytecode/disassembly remains private; the regression uses

our own generated shaders.



The corrected core is installed and loaded (generation 4 in the current game

process). Extra jitter remains at the user's saved 100% setting; live coverage

reports 1435 projected draws, 16 camera copies and zero missing inputs in the

observed scene. No additional image filter or DLSS preset/model change was made.

The user reports no visible improvement; captures 11/12 were made after this change.





## Captures 11/12: AO localization and alternating depth copies



A bounded private numeric probe samples four regions through successive lighting

passes for 64 frames, reading only 64 bytes per stage. It never starts F11 or

exports images. The first coarse stage label included AO after skin scattering;

finer measurements rule out scattering itself as the large hand fluctuation.

Across the eight jitter phases, left-hand mean luminance has range 0.000451 after

scattering (mean 0.086807), then 0.011770 immediately after AO multiplication

(mean 0.062476). Before TAA the range remains 0.009806 (mean 0.051725).

This implicates AO integration, not the fire animation alone.



Corrected deferred-submission diagnostics show zero phase mismatch, zero mixed

recordings and zero frame age across 4,776 observed projected submissions.

An earlier diagnostic failed to erase recycled command-list addresses for lists

without geometry; its apparent mismatches were stale sidecar records.



Capture 12 shows PS `ec3e551a` copying the main scene depth into alternating

full-resolution depth destinations before AO. PS `c563eb0a` reads the current

copy, while the sampling guard previously remembered only the previous frame's

copy from late TAA. Its scene-resource gate therefore skipped the AO camera

correction every frame. Track the checked copy destination immediately, requiring

the known main-depth source, matching full extent, single mip/array/sample and

expected typeless depth format. Own references are released on replacement/reset.

A GPU regression switches to a new depth alias before lighting, removes every old

depth binding and confirms actual projected/reconstructed output remains correct;

an unrelated copy cannot replace the recognized alias. WARP and NVIDIA pass.



The live probe confirms AO camera correction now runs, but this alone leaves

hand brightness variation unchanged. A private full-resolution neighbour-depth

trial changed mean occlusion but did not reduce the fluctuation and was removed.





### Off-screen AO neighbours: measured correction



Further isolation holds one AO input fixed at a time, using bounded GPU-only

copies, then removes all frozen inputs. Holding only the packed normals or

centre depth leaves the fluctuation. Holding only the quarter-resolution

neighbour depth reduces left-hand pre-TAA luminance phase range to 0.000273.

This is an isolation experiment, never a production solution for a moving camera.



The native AO neighbour sampler is point/clamp. Large-radius hand samples leave

the screen and repeatedly use its final depth texel as an occluder. Jitter changes

that edge footprint. A live trial changing only sampler s3 to point/border with

far/empty standard depth 1 reduces the left-hand phase range from 0.0098095 to

0.000455 (95.4%); right-hand range falls from 0.0017516 to 0.0002944 (83.2%).

AO raw left-hand range falls from about 0.032 to 0.000827. The identified window

region's range remains about 0.00339, so its reported flicker is not yet proven

fixed. These are phase ranges of regional mean input brightness, not per-pixel

resolved-image flicker scores or a complete visual validation.



The production correction runs only with active added jitter, the checked HBAO

shader and a matching scene-depth consumer. It requires the expected reduced-size

single-sample R32_FLOAT neighbour texture and native point/clamp sampler. It keeps

all other sampler fields, the original texture, in-bounds depth samples, AO kernel

and native blur/exponent passes. No temporal image filter, frozen input, quality

preset/model override or reduction in jitter strength is introduced. One owned

sampler is cached, rebuilt if its native descriptor changes and released on reset.

The original binding is restored immediately after the draw. Periodic sampling

logs include ao_edges=1 when this guarded correction runs in the observed scene.



WARP and NVIDIA tests use our own shader to verify unchanged in-bounds depth,

far depth outside the image, original SRV/sampler restoration and untouched native

clamp behaviour with jitter disabled. They also retain the early alternating-depth

and camera-copy regression cases. All five production HLSL strings compile.

The clean core is built/installed after the temporary numeric probe is removed;

The user subsequently confirms that hand flicker is gone and the image is stable

enough; further defects will be reported as found.





## Captures 13/14: small highlight intensity and exposure integration



The user now reports that the car's narrow left brake-light highlight lacks

intensity/bloom. Capture 13 contains jittered opaque/motion crops and bloom;

capture 14, with DLAA off, contains native motion/depth only. The older temporal

focus cannot support a direct native-versus-DLAA HDR/bloom pixel comparison.

The checked bloom-extraction and final tone-mapping shader hashes and their used

bloom parameters match between the captures. Nonzero bloom alone does not prove

that small highlights retain the right intensity.



Private offline NGX replay reproduces diminished intensity in the lamp before

bloom. In a 50x50 area around it, automatic exposure gives peak luminance 0.3692

and mean 0.004462. Explicit exposure 1 gives 0.5581 and 0.007917; exposure 16 gives

0.4364 and 0.005028; exposure 64 gives 0.2807 and 0.003592. Scene mean varies much

less (about 0.02377–0.02469). These are diagnostic exposure trials, not tuned values

to ship. The replay repeats three cropped frames and reconstructed half-float

depth, lacking the game's exact full-scene history and exposure. A separate native

TAA replay using private captured bytecode has peak around 0.486 in that area,

with synthetic outside-crop colour, transparent identity, stationary object motion

and approximate stencil/history; it is not the missing native capture.



The current core supplies the game's own exposure guide to NGX instead of choosing

an arbitrary scalar. The verified native exposure pass `d9a4d372` writes log

luminance in x and final linear exposure in y to a 1x1 RG16F texture. Bloom shader

`92f9235e` and tone mapper `6003b880` consume its exposure channel. The core tracks

that checked SRV at bloom extraction, validates format/extent/single sampling and

same-device ownership, then converts y to its own 1x1 R32F texture during the next

DLAA preparation dispatch. Exposure is calculated later than TAA, so the guide is

from the immediately preceding completed frame. An absent/stale guide preserves

the original NGX automatic fallback. Feature recreation resets temporal history

when changing between automatic and game exposure. No game bloom strength,

brightness slider, jitter strength or model/preset is overridden.



Owned exposure data is one tiny texture and one retained native 1x1 view. View

replacement, reset, matching device destruction (including before NGX is started)

and core stop release ownership. The GPU conversion requires positive finite

exposure; invalid values become 1. GPU tests on WARP and NVIDIA distinguish the

RG16 channels, verify invalid-value handling, rejected texture layouts and view

ownership. A headless test using the real installed NGX runtime verifies first-

frame automatic fallback, game-exposure evaluation and a deliberately stale-source

fallback/recovery. All five HLSL strings and the core build pass. In-game input

selection, actual native exposure values and the visual highlight result remain

unverified until the user next launches and captures gameplay.



F11 now defaults to HDR/bloom focus, independent of DLAA being enabled. Full-size

images retain original pixels from the central half-width. It saves opaque,

transparent, native TAA HDR, DLAA resolved HDR, composed DLAA HDR, highlight input,

pre-tone-map colour, bloom, native RG16 exposure and the R32 exposure actually

supplied to DLAA. CAPTURE_MODE/HDR_ROI/DLAA_EXPOSURE record mode, crop and source

frame. At 1440p the complete DLAA set is 74,649,608 logical bytes (71.2 MiB), below

the existing 96 MiB cap; constants retain their separate 64 MiB cap and the 2 GiB

RAM/commit guard remains. The persistent Capture temporal inputs checkbox restores

the old temporal replay/native-motion focus. Long labels now have 24 bytes so

stage names are not truncated. The reader decodes RG16F/R32F exposure captures.

A private GPU check confirms exact crop pixels, intact RG16 exposure and long

labels, first-frame-only staging, refusal at the budget and staging cleanup.

Captures remain user-triggered; no automatic screenshot/export loop is added.





## Captures 15/16: game exposure and highlight result confirmed



Capture 15 is DLAA with extra jitter at 100%; capture 16 is native TAA. Both use

the new HDR focus. Capture 15 records DLAA_EXPOSURE source=game, with source frame

39072 used at frame 39073. The converted R32F guide is exactly 0.8330078125,

matching the game's RG16F exposure.y. Capture 16's exposure is 0.82470703125.

The input selection and channel conversion are therefore confirmed in gameplay.



The narrow left lamp (crop x706–725, y631–656) has composed HDR peak luminance

0.591709 with DLAA versus 0.523419 with native TAA, and mean 0.022268 versus

0.016930. These separately timed captures differ in subpixel sampling and fire

animation; they do not prove exact pixel equality. They do show that the formerly

suppressed highlight is present. In capture 15's same-frame native/DLAA outputs,

the brightest 1% averages 1.088526/1.076318 (1.1% lower), while whole-crop HDR is

0.054319/0.054731. Final bloom mean is 0.00476292 versus 0.00474995 across captures

15/16 (0.27% difference). The user reports that the missing intensity appears fixed.

Keep this exposure integration and the confirmed hand-flicker correction.



The optional pre-tone-map scratch export has non-finite RGB in both modes (about

4.7%/4.0%); do not use that export for mean-luminance comparisons or treat the

successful preceding stages as proof that every exported scratch pixel is valid.

No speculative rendering change is made from that observation.



The next user-authorized task is DLSS Super Resolution. Start by establishing an

actual reduced engine render extent, preserving output/UI resolution and the

working DLAA path. Merely shrinking already-rendered native inputs is not evidence

of render-cost savings and is not an SR implementation.



## DLSS Super Resolution, model selection and sharpening (2026-12-12)

The user explicitly requests SR and optional sharpening/model selection. Defaults
remain DLAA, the runtime's default model and no added sharpening; saved choices
are preserved (the active user has selected 50% sharpening). The explicit model
request permits nonzero hints only when chosen by the user. E/F are labelled
deprecated; J/K/L/M and Default are also exposed. No vendor DLL is redistributed
or replaced, and no model is forced while Default is selected.

### Native scene resolution

Read-only renderer analysis identifies a native fixed-resolution-scale control.
The current Steam executable is checked by x64 PE signature, timestamp 0x5bc06a5b
and SizeOfImage 0x472e000. Its renderer data at RVA 0x3773430 contains an integer
mode, fixed X/Y scales and neighbouring DRS thresholds. Validate the full layout,
finite ranges, writable committed data and the expected neighbouring values
(15 ms, 0.11, 13 ms, 0.06, five recovery frames). Mode 1 accepts fixed axis scales
in (0,1]; the unrelated adaptive mode's 50% clamp is not used. No instructions,
branches, protection flags or console restrictions are modified.

A controlled numeric trial confirms actual engine scene allocations, TAA viewport
and reciprocal-size constants change from 2560x1440 to 1706x960 with a two-thirds
scale while the window remains 2560x1440. Returning to the original data restores
2560x1440. Static fields are published with scaling disabled, then both floats
written, then fixed mode enabled. Disable, native mode, core stop and device
destruction restore owned original values only if the fields still match our
request, preserving external changes. Unknown executable/layout fails closed.
Quality/Balanced/Performance/Ultra Performance request 2/3, 0.58, 1/2 and 1/3 scales.

DLSS input allocations and motion conversion use actual reduced render extents;
output allocations and composite use native window extents. Quality selection is
derived from the input/output ratio. Transparent colour stays in reduced scene
coordinates and is sampled with the corresponding input-pixel jitter scaled to
output coordinates. With optional jitter enabled, sequence length grows from
8 in DLAA to approximately 8 times the output/input pixel-count ratio (18, 24,
32, 72 for the standard SR modes). Strength still scales rendered sampling and
matching camera/NGX inputs. On a scene-extent transition, newly created geometry
textures were not recognized/jittered earlier in that frame: clear the stale
reported offset rather than misreporting the old extent's sample to NGX.

### Full-resolution post-processing bridge

Native SR otherwise leaves the engine's visible HDR/post-processing targets at
reduced resolution, so simply producing a full-size NGX output is insufficient.
The bridge seeds a full-size visible HDR target and follows only used pixel-shader
colour inputs through the post-TAA graph. It redirects matching colour SRVs and
full-scene colour targets, expands viewports and scissor rectangles, and adjusts
only the reflected renderpositiontoviewtexture/positiontoviewtexture reciprocal
fields in GPU-copied constant buffers. Game buffers are unchanged; each original SRV, RTV, DSV,
constant-buffer range, viewport and scissor rectangle is restored after the draw.
Unused/stale texture bindings must not make an unrelated pass part of this graph.
Deferred/pre-TAA draws do not acquire the bridge lock or get redirected.

The first live attempt evaluated SR successfully but expanded zero colour passes:
the game keeps read-only low-size depth bound to full-screen motion-blur passes,
and some later viewports overscan the target by one pixel. Handle the actual
read-only depth comparison by point-expanding standard depth to a full-size D32
surface once per frame. Keep the native depth state; never discard an active
comparison. Depth/stencil writes and stencil-enabled passes are not generalized
by this first bridge. Preserve the observed one-pixel overscan and scale its
scissor coverage as well. Small bloom/luminance/exposure targets retain their
native sizes and sample the full-resolution colour where appropriate. This was
the first SR implementation; the later capture-19/20 correction below moves the
bloom pyramid to output-based sizes. Luminance/exposure targets stay unchanged.

The corrected live Quality trial evaluates 1706x960 -> 2560x1440, with six expanded
colour passes, four colour mirrors and the depth surface totalling 73,728,000
logical bytes (70.3 MiB). Counters remain stable through the trial and return to
zero after restoring DLAA. Mirror/depth ownership has a 256 MiB logical cap and
24 colour-resource cap (originally 16, before bloom expansion); shader-layout caches cap at 1024 and camera buffers at
64 KiB. Reset/stop releases all ownership. This is measured pipeline behaviour,
not proof of final visual correctness, native HUD appearance or an FPS gain.
User visual/capture confirmation for SR and other graphics-option combinations
is still pending. Native DLAA's hand-flicker and highlight fixes remain in place.

### Sharpening and model controls

Optional bounded HDR sharpening runs after NGX on its resolved opaque output,
before the separate transparent layer is composed. It leaves NGX history and
native HUD alone, preserves zero-strength identity and clamps to a finite
half-float-safe range. The extra output texture is allocated only when requested.
The model selector supplies documented NGX render-preset hints and recreates the
feature on a change; returning to Default clears the requested hints. On the
installed runtime, explicit E/F/J/K/L/M queries return 5/6/10/11/12/13. After Default
creation NVIDIA resolves the queried hint to 0x8000000b rather than literal zero;
do not mistake that vendor-resolved default for our forcing a preset. Failed
feature creation can be retried by selecting another mode/model; scale returns to
the owned native setting while evaluation is failed rather than leaving a low-res
scene behind a nonworking feature.

Private WARP/NVIDIA fixtures verify exact full-size colour gradients through an
intermediate and the final native blit, all touched state restoration, read-only
depth comparison coverage, one-pixel overscan, scissor expansion, frame isolation
and ownership cleanup. Sampling tests cover eight and eighteen phases at full and
quarter strength with immediate/deferred buffer versions. GPU sharpening tests
check identity at zero, unchanged constant channels and bounded finite detail.
Real NGX tests evaluate all four SR modes and every exposed non-default model,
check finite full-size output/native exposure/sharpening, and recover Default.
All eight embedded HLSL strings and the core build pass. The clean core is installed
without private probes or automated scale transitions; the loader/host ABI stays
unchanged. Current saved DLAA/Default/50% sharpening choices are retained.

F11 HDR captures now collect bloom/tone inputs after bridge bindings are applied,
so they reflect the actual consumed full-size colour. Native TAA and SR outputs
have different extents; the reader skips invalid direct pixel comparisons.
DLSS_EXTENTS records actual render/output sizes; offline replay scales UV motion
using the render size, not the native display dimensions. No automatic screenshots
or texture captures were introduced.

### SR final-colour coordinate regression (captures 17/18)

The user reports a broken SR image. The final colour/noise shader 7301aac6 uses
`positiontoviewtexture`, while the earlier colour shaders name the same SV_Position
to UV transform `renderpositiontoviewtexture`. The bridge expanded its viewport
and colour target but reflected only the latter name. Capture 18 event 1634
therefore shows a 2560x1440 viewport with steps 1/1706 and 1/960. This samples past
the full colour image and produces a zoomed/cropped/clamped final result. Six
expanded passes and successful NGX evaluation did not establish correctness.

Recognize both checked names in CB0 and scale their zw components through the
existing GPU buffer copy, preserving xy and unrelated constants. A private GPU
fixture runs the actual captured final shader through the bridge and through a
native full-size reference (including its gamma transform). All 1024 output pixels
match on WARP and NVIDIA; existing depth/scissor/state/ownership checks also pass.
The capture also contains strong camera motion blur before bloom; the final UV
bug is independently proved by the consumed constants, rather than assuming every
blurred pixel is caused by SR. Corrected final presentation remains unverified
until the user checks it or provides a new manual capture. No graphics preferences
were changed. Temporary numeric blur probes must be removed from the installed core.

### SR bloom radius and warm haze (captures 19/20)

The user confirms the final-coordinate fix looks better, then reports progressively
wider/orange bloom toward Ultra Performance. Capture 19 uses Quality, capture 20
Ultra Performance, both at 2560x1440 output with 50% sharpening and Default model.
Native exposure is 0.84375 versus 0.837890625 (under 1% apart), while final bloom
shrinks from 426x240 to 213x120. Mean bloom luminance actually drops from 0.004069
to 0.003570, but median rises from 0.00000481 to 0.00031489: spread, not a global
brightness increase. Native blur coefficients are identical while their pixel
steps double. The fire colour therefore spreads farther as render size shrinks.

Keep only the checked bloom graph at its native output-based dimensions:
92f9235e extracts at half output; 443747c6 builds the six-level pyramid; deacb90d
blurs/recombines it; d0f530bf writes quarter-output temporal bloom. Checked native
input pyramid dimensions map to the corresponding output dimensions using integer
halves (including odd/small extents). Each draw uses its own destination ratio
for viewport/reciprocal/scissor corrections. Source texsize is updated for the
extract/downsample shaders; temporal bloom's texsize refers to its current bloom
input at t2. Gaussian weights, threshold, intensities and exposure are unchanged.
Scene depth/motion/TAA history remain at the actual render size.

Allow d0f530bf t3 to consume only the previous completed frame's bloom mirror.
Other draws and older/unwritten histories retain native bindings. All GPU buffer
copies preserve unrelated constants and restore original state after drawing.
The aggregate 256 MiB allocation cap remains; the resource-count cap rises from
16 to 24 for the bloom chain. The live Ultra Performance diagnostic confirms
1280x720 extraction, down to 40x22, with 640x360 temporal bloom and 23 expanded
colour passes. All 17 colour mirrors plus expanded depth total 81,712,640 logical
bytes (77.9 MiB), about 7.6 MiB more than the earlier full-colour bridge.

A private fixture uses the actual captured 16-pass extraction/downsample/blur/
upsample shaders and coefficients, feeding identical synthetic HDR colour. All
6,144 final bloom pixels match a native output-resolution reference exactly for
Quality, Balanced, Performance and Ultra Performance on both WARP and NVIDIA.
A second fixture checks the actual temporal shader's current/previous SRVs,
rejects older history, and verifies copied texsize and untouched camera constants.
Existing colour/final-noise/depth/scissor/state-restoration fixtures and all eight
embedded shaders pass. These fixtures establish the corrected sampling path;
visual equivalence in the running scene still needs the user or a new manual
capture. The temporary numeric-only live probe is replaced with the clean core.
No automatic screenshots, scene textures, saved setting changes or new hotkeys.

### Capture 21: extra-jitter flicker around the house door

The user confirms the output-based bloom fix, then reports extra-jitter flicker
around the door, mild in DLAA and obvious in Ultra Performance. Capture 21 is HDR
focus at 853x480 -> 2560x1440, Default model, 100% jitter and 50% sharpening. It
contains one colour frame, so it alone cannot establish temporal differences.
The bloom is now correctly 640x360 and the exposure guide matches 0.8369140625.

A private scalar-only probe samples five door/window/garage regions over 144
frames (two 72-phase cycles) without changing focus or exporting scene textures.
The raw lighting repeats almost exactly by phase. Native/DLSS local motion is
zero. Reconstructed opaque colour varies only about 2.9-3.6% in regional mean,
whereas the separate transparent layer varies 20.7-159% in several regions
(with still larger relative variation in a nearly empty control region). The
transparent layer was added after the temporal resolve and therefore kept its
jitter-dependent coverage/intersection changes. The earlier helper's pre-Guard
bloom/tone measurements read original low-size resources, not the bridge inputs;
do not use those numbers as evidence of actual final presentation stability.

An experiment leaving transparency unjittered reduced some terms but retained
depth-test disagreement against jittered opaque coverage. It is not the shipped
solution: restore the previous sampling code, camera conventions and depth tests.
Instead, kPrepare now applies native opaque*layer.a + layer.rgb at the matching
render texel before NGX. Both layers share actual raster jitter and depth testing,
and DLSS reconstructs their composition. The display copy no longer adds a
second layer. Native TAA still runs unchanged for its auxiliary motion/depth
and fallback. No extra full-scene texture allocation or preset forcing is added.
Sharpening consequently applies to the complete resolved scene; HUD stays native.

The combined resolve's live unsharpened regional range is 6.27/2.78/4.66/3.87/3.46%
in the same five regions. A synthetic real-NGX static transparent-pattern test
compares the old separate layer with the new combined input: temporal variance
falls from 0.00687718 to 0.0000801466 (98.8% lower), while SSAA-reference RMSE
increases from 0.04024 to 0.05643. This is a stability/filtered-detail tradeoff in
that fixture, not a claim of perfect reconstruction. Moving particles still use
the existing opaque-surface motion/depth; particle ghosting/disocclusion must be
checked visually. The user has not yet confirmed the corrected door appearance.

WARP/NVIDIA preparation tests check premultiplied composition before NGX, unchanged
motion/depth/exposure handling, finite HDR, sharpening and no double composition.
Real NGX fixtures pass DLAA and all four SR modes with the game exposure guide,
sharpening and finite output. Existing final-colour/depth/scissor/state restoration
and captured bloom-chain fixtures pass. The original jitter sampling test remains
in force after reverting the experimental transparency-camera changes.

F11 temporal-input focus now saves the actual prepared combined input under its
legacy opaque label, retaining its native motion/depth pairs. Metadata marks
TEMPORAL_COLOR includes_transparency=1. Default HDR captures still retain raw
opaque/layer inputs and show the combined resolved output. No automatic captures.

### Matching-resolution native TAA comparisons with F8 off

The user explicitly requests the same comparison workflow as the other games:
Mode must change actual scene rendering with DLSS disabled, not merely remember
a future DLSS choice. Track the observed native TAA frame and viewport before
the disabled early return. Maintain the selected checked render scale whenever
that pass is recent, including with F8 off; NGX failure still restores native scale
while NGX is enabled. F8 changes reconstruction and added jitter, not preset size.
Stop/device destruction still restore owned original renderer data, and stale
TAA observation returns the renderer to its original scale. Unknown executables
retain the previous guarded failure behaviour.

A temporary controlled live trial, without saving preference changes, confirms
F8 off/Ultra Performance = 853x480; off/Quality = 1706x960; off/Ultra Performance =
853x480; on/Ultra Performance = 853x480. Original enabled/quality state and INI
choices are restored. The overlay displays the actual native-TAA input/output
extents while disabled. All private probe hooks and automatic trial transitions
are removed from the final installed core.

### Captures 22/23: fire animation retention and right-side bushes (investigating)

The user confirms the combined-colour change fixes door flicker, but reports
fire animation appearing stopped in Ultra Performance; explicitly selecting K
restores it. They suspect L, and also report flicker on right-side bushes.
Capture 22 is Performance (1280x720), capture 23 Ultra Performance (853x480),
both Default model with 100% jitter and 50% sharpening. These HDR-focus captures
save one colour frame, so neither proves the animation's temporal behaviour.
Do not infer a K-versus-L capture mapping: both recorded Model=0. NVIDIA's current
Streamline guide identifies L as the Ultra Performance recommendation and K for
DLAA/Quality/Balanced; keep Default unforced and preserve explicit user choices.

Private real-runtime tests compare K/L on uniform brightness steps and moving
small texture patterns. Neither adding 16.6667 ms frame timing nor providing
bias-current-colour, animated-texture or particle masks changes those fixture
outputs. Both R8_UNORM and R16_FLOAT bias masks are checked. Do not ship a mask
or claim it fixes the real fire solely because NGX accepts it. The uniform-step
fixture does not reproduce complete animation freezing. In the moving-pattern
fixture, per-pixel frame change is 0.08225 (K) versus 0.07546 (L), and supplying
the known pattern motion increases L's response to 0.09481. These synthetic
results do not prove the actual particle/foliage motion defect.

The user was asked to select L/Ultra Performance and make a focused manual
temporal-input capture with the doorway and right-side bushes visible. The
diagnostic capture now includes full scene input, native motion/depth and full
resolved colour for all three frames when the calculated staging requirement
fits the existing 96 MiB cap. At 853x480 -> 2560x1440 it estimates 64,811,520
bytes including quarter-output bloom. New resolved images are labelled
resolved_anim; ANIMATION_CAPTURE records whether full-scene export is enabled.
Higher-resolution inputs retain the original bounded/cropped capture path.
Temporal capture also works with extra jitter disabled, enabling animation
analysis without changing the saved sampling preference. There are no automatic
captures, model overrides or rendering changes in this diagnostic update.

References read during investigation: NVIDIA Streamline ProgrammingGuideDLSS.md
and NVIDIA DLSS Programming Guide (via indexed excerpts); optional mask fields
were verified in the installed SDK headers.

### Capture 24 and guarded animated-effects motion (visual check pending)

Capture 24 is Default/Ultra Performance, 853x480 to 2560x1440, with 100% jitter
and 50% sharpening. Three full prepared-colour/MRT-motion/resolved frames cover
both the doorway and right-side bushes. Native motion is zero throughout the
selected fire, door and bush regions. The captured foliage vertex path uses
changing wind time, but the inspected surface output provides no deformation
motion. Aligned combined colour changes much more than resolved fire colour.
Three frames do not establish complete animation freezing or separate all
sampling variation from animation; retain the user's explicit K comparison as
their observation, not an inferred capture mapping.

The new animation_motion.h builds an unjittered log-colour/depth guide, estimates
residual motion relative to native vectors, and merges only matches that improve
photometric error with depth agreement. A same-jitter-phase luminance cache
rejects static raster variation. Its threshold includes R16 rounding at high
HDR values. A first ungated prototype invented motion on static fine detail;
that version is not installed. The guarded version has identical static-test
output with the option on/off, both at native size and 3x Ultra Performance with
72 jitter phases. Checked previous-camera fields in the matched native TAA
constants invalidate phase history on movement; rendering still uses GPU camera
copies, never CPU-cached matrices. One stationary jitter cycle rebuilds history.

The guide is capped at 427x240, with at most 128 R16 phase slices: total owned
texture data is at most 30,334,080 bytes. Allocation failure retains native
vectors and logs once. Feature recreation resets textures/history; stopping
releases shaders, buffers, views and textures. Animated effects motion is an
enabled-by-default persistent checkbox for direct comparison. Default model and
existing quality/jitter/sharpening preferences are retained; there is no preset
override. Pass actual bounded frame timing to NGX as well, without claiming it
alone fixes animation.

WARP/NVIDIA fixtures pass known one-pixel translation (median about -0.999 px),
zero motion for static/jitter-only inputs, existing native motion preservation,
depth-change rejection and resource cleanup. Real model L/Ultra Performance
with 72-phase jitter on a known moving pattern reduces reconstruction RMSE from
0.0185538 to 0.00959365. Static temporal variance stays exactly 0.000089109276
with the correction on/off. Preparation, exposure/sharpening and all five NGX
mode smoke checks pass; all 11 HLSL strings compile and the core builds. These
checks do not confirm the real fire/bush appearance or in-game performance.
The core is built, installed and hash-verified while the game is closed; actual
loading and visual confirmation await the user's next launch.

Manual temporal captures additionally save the actual NGX RG16 motion as
flow_vectors (previous-minus-current input pixels) when full-scene staging fits.
The budget estimate includes all three motion images within the same 96 MiB
cap. prepare_replay.py accepts these vectors while retaining native MRT.w depth;
older captures still use native motion. No automatic capture or scene export.

### Capture 25: correction inactive in real gameplay; precision guard revised

The user reports both right-bush flicker and frozen doorway fire remain. Capture
25 includes the actual supplied NGX vectors for three frames. They differ from
converted native motion only by half-float rounding (maximum about 0.00053 px),
with no correction above 0.125 px anywhere. Wind time advances in this capture.
Live counters show the cache has all 72 phases and the flow dispatch runs, so
successful setup/history warm-up does not prove usable motion is being added.

The original absolute 0.003 log-luma phase threshold rejects the observed small
changes. Simply lowering it causes a regression in the static 72-phase fixture
(temporal variance about 0.000168 vs 0.000089 baseline); that trial was reverted.
Store explicit f32tof16 bits in an R16_UINT array and quantize current luma with
the same operation before comparing. This avoids comparing a full-precision
guide with an implicitly converted half-float UAV value. The revised 0.0001/
relative 0.001 threshold restores exact static-fixture output while allowing
small changes. Model L moving-pattern RMSE is 0.00960746 vs 0.0185538 without
correction. WARP/NVIDIA motion/depth/cleanup fixtures and all shaders pass. The
array size/memory cap and saved model/jitter choices are unchanged.

Numeric logs now distinguish ready phase count, flow execution, camera resets,
phase activity, residual error and accepted matches. Flow.w is diagnostic only;
merge still uses xy/z. Background checks while Chrome owns foreground report
zero activity and exactly identical quantized phase values, despite ongoing
presents/jitter; do not mistake background simulation for an animation test.
The user is asked to remain in active gameplay briefly for numeric verification.

### Captures 26–28: fire fixed, foliage remains open

The camera-confidence comparison originally treated projection jitter as motion.
Remove the component of each x/y projection row parallel to its homogeneous row,
for confidence only, and use small finite tolerances. Captured normalized camera
rows then agree within about 1.3e-7. Rendered matrices still use the checked GPU
copy path. A checked wind mask redraws only VS 4277487f/cb821cb5 with PS 84c65306
through the existing equal-depth coverage into an addon R8 target. It preserves
alpha cutout coverage without publishing or replacing original shaders, and its
depth/stencil writes are disabled. Original four MRTs and bindings are restored.
Clear the target on the immediate context before next-frame recording; a clear
inside whichever deferred list records first could erase another list's mask.

Marked effects can estimate residual motion during camera movement without
stationary phase history. Once a phase reference exists, they still require
genuine same-phase activity, preventing static raster noise from becoming motion.
Capture 26 confirms corrections over 0.125 input pixels on about 1.9%/2.4% of
pixels in its first two frames, with none in its third. The user still reports
both problems. Do not equate nonzero vectors or synthetic error reduction with
solving the actual animation/foliage defect.

effect_resolve.h instead supplies a separate short temporal history for the
premultiplied transparent layer. It removes actual viewport jitter, reprojects
with native motion, clips against the current neighbourhood, and composes once
after opaque DLSS reconstruction, before sharpening and bloom. Previous raw
depth is sampled with previous jitter. At depth edges, accept the current local
depth interval rather than rejecting history solely on one interpolated depth
sample. The user confirms this restores fire animation and then reports that
the fire is okay, including flicker. Preserve this confirmed result.

The first foliage branch displayed bilinearly upscaled native-TAA colour under
the mask. The user reports blocky edges. Moving native-TAA colour to the DLSS
input with jitter alignment still leaves foliage flicker/pixelation in capture
28. Neither result is evidence of a vignette bug. Recovered original world VP
rows in captures 25/26 show no hidden native geometry jitter (differences below
0.001 input pixels); do not add native TAA parameter offsets to NGX blindly.

The latest foliage branch uses an addon-owned previous prepared-opaque history
on its original raw pixel grid. Sample it using current-to-previous native motion
plus previous-minus-current jitter. Preserve that raw grid when storing it, to
avoid two resampling steps per frame. Store one-minus-device-depth in alpha to
retain half-float precision near far depth; use local depth/colour bounds on
reuse. Stabilization is 0–95%, defaults to 25% and preserves saved choices. Zero
provides an independent foliage bypass with the fire fix retained. There is no
direct native-TAA colour substitution in the newest code. All selected models
remain explicit choices; Default remains unforced.

The separate resolve textures are capped at 192 MiB: 38*input area + 8*output
area bytes, plus a separate 16 MiB cap for the checked R8 wind mask. At the
tested 853x480 -> 2560x1440 this is about 43.4 MiB including the mask. Optional
motion-estimation textures are released while this resolve is active. Failed
resource checks retain the old combined reconstruction and report unavailability.
GPU fixtures pass alpha/depth/stencil/input preservation, binding restoration,
premultiplied composition, flipbook response, local history clipping, actual
previous/current jitter, raw-grid storage, zero-strength identity and cleanup.
Transparent static-detail variance is about 96% lower than spatial filtering.
In a model L/Ultra Performance foliage fixture, 25% lowers static variance from
0.0000891093 to 0.0000626997, but raises static reference RMSE from 0.03933 to
0.05543 and moving-pattern RMSE from 0.01855 to 0.02870. At 75% the detail loss is
much larger. These tradeoffs are not a claim that the real bushes are fixed.

Manual full-scene F11 temporal focus now also saves raw scene_color, effect_layer
and foliage_mask alongside actual NGX opaque input, vectors and visible output.
Budget the full set as 3*(37*input area + 4*output area) + output area/4 bytes;
at Ultra Performance/1440p this is 90,606,240 bytes, within the same 96 MiB cap.
Higher input sizes retain the cropped path. Metadata records whether NGX input
includes transparency, the separate resolve state and foliage strength. R8 mask
exports are parsed as normalized one-channel data. No automatic scene export.
The user closed the game after capture 28; the new foliage path still requires
an in-game check and mask coverage inspection.

### Cleanup and flicker test (not yet run in the game)

The motion-estimation path (`animation_motion.h`, the Animated effects motion
option) was removed. It ran only with effect stabilization off, and the user
never saw it fix the fire or the bushes; the earlier sections describing it are
history. Bush flicker had not been compared with Extra jitter off or with model
K. F10 now runs those comparisons (`flicker_test.h`): one setting changes per
pass, 240 frames settle, then every second final frame is copied 16 times. The
ini is not written. `tools/flicker.py` reports the per-pixel brightness deviation
per pass. Wind, fire and camera sway move in every pass, so only differences
between passes mean anything, and blocky edges still need eyes.

### Blocky, flickering bush edges: volumetric light

Ultra Performance, camera still, F10 runs on one spot. Edges showed hard 3x3
output-pixel squares (one render pixel) and flickered with Extra jitter on: 9 to
14% of bush region pixels, 2 to 5% with it off. With Volumetric Light off in the
game settings it was 3% and the user saw the flicker, and likely the squares,
gone. Foliage stabilization 0%, stabilization off, model K, motion blur off and
a de-jittered depth expansion did not help.

The volumetric light map (PS `6003b880` t5) is render size and is added to the
reconstructed output. The bridge now upsamples it bilinearly with the frame's
jitter removed. In the game
the squares are gone, but silhouettes still flickered (6.6% against 8.7%, the
numbers inflated by embers): the light's coverage changes with each jitter. It
is now also averaged over time, limited to the nearby current samples. In the
game the user reports it much better, and the F10 difference map no longer shows
the bush silhouettes.

### Windows beside the front door, garage (Ultra Performance)

They flickered with Extra jitter on; Performance and Quality were fine. The
cause was the add-on's particle and foliage stabilization: the user turned it
off and the flicker stopped, and it is now removed. An earlier reading here,
that a one-render-pixel pane was simply undersampled, was wrong: the region
metric used on the first run missed what its picture showed, the pane bright
only with stabilization off.

### Dim sparks with DLAA

Sparks have no motion vectors and DLSS dims them. A pass after DLSS restores the
lost brightness where the transparent layer holds a small bright feature
(`kSparks`, overlay **Keep sparks bright**). The user confirms it works in the
game (2026-12-14); flame edges and smoke were not reported on.

### Performance (RTX 5060 Laptop, 1440p, model K)

Overlay Measure performance, 2026-12-14. DLAA: 14.4 ms. Quality: 11.0 ms
against 6.5 ms with DLSS off (TAA at the same render size). The DLSS resolve,
sparks and sharpening take 2.6-3.1 ms of GPU time; sparks about 0.3 ms of it.
Extra jitter made no measurable difference. The rest of the gap is presumably
the post chain running at output size. The mode was changed during the run, so
haze smoothing is not measured. Sparks now skip pixels without transparency.

### Performance changes (not yet measured)

Sparks, sharpening and the copy to the target are one pixel pass; DLSS writes
R11G11B10; the haze history is half the output size and filtered linearly; idle
capture hooks and the jitter guard take no lock; cached shader layouts are not
copied per draw. Check bush edges and sharpness in the game.

### Brighter screen edges with DLSS and Extra jitter (open)

The user traced it to SSAO: with SSAO off it matches. While jitter runs, the
add-on samples HBAO neighbours past the screen as far depth (PS c563eb0a, border
sampler) instead of the native clamp, which removed hand flicker but also removes
the native darkening there.

Tried and reverted (2026-12-14): native clamp sampling with the outermost AO
depth texels averaged over frames did not change the brightness. F10 comparison
of screen corners, jitter on against off: top left +8%, bottom right +12%, the
same with no AO camera correction and with no pixel-shader camera correction at
all. So neither is the cause; it is still unknown. The border sampler is back.

AO buffer measured with F10 (raw AO, 1 = unoccluded), bottom right corner:
current 0.956, native clamp sampler 0.943, no AO camera correction 0.956, jitter
off 0.924. The border sampler explains about 40% of the gap; the camera
correction none of it; the rest appears with viewport jitter alone (cause not
found). Whole screen: native clamp 0.974 against jitter off 0.973.

2026-12-14: at the user's choice the border sampler was replaced by the edge
averaging (`kStableEdge`). Expected to recover about 40% of the bottom-right
gap; the user confirms no hand flicker with it.
