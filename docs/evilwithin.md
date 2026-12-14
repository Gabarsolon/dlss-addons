# The Evil Within (2014)

id Tech 5, Direct3D 11, x64. Findings from captures at 2560x1440 with the game's
FXAA and motion blur on (2026-12-08). Shaders keep their reflection data, so
resources and constants have names (`evilwithin/tools/reflect.py`).

## Frame

| Pass | Pixel shader | Notes |
|---|---|---|
| Scene geometry | many | Mostly recorded on deferred contexts; vertex shaders place it with `mvpmatrix*` |
| Camera motion | `8a6aaa58` | Depth, inverse view projection, camera origin and previous matrix; writes velocity for motion blur |
| Motion blur | `5a6923c8`, `ad7921b5` | |
| Final post (grading, grain, glare, lens) | `11e93968` | `t0` is a copy of the 8-bit scene |
| FXAA | `8757b6da` | Input is a copy of its own target, so skipping the draw is a no-op image |
| Final blit and UI | `b95da120` | UI uses its own depth buffer |

Depth is `R24G8`, not reversed, with an infinite far plane. The scene is already
8-bit before motion blur, so DLAA runs in LDR mode.

## Limits found

- User-requested defaults (2026-12-10): Extra jitter on at 100% strength and
  Particle clarity off. Missing INI keys use these values; saved choices remain
  unchanged. This is the explicitly requested game-specific jitter default.

- Only camera motion exists. No per-object velocity pass was found, so moving
  characters have wrong vectors until their draws are replayed.
- The user reports DLSS does not work with motion blur off (2026-12-10).
  The implementation waits for the camera-motion shader before evaluation.
  Disabling blur appears to remove that input pass; a blur-off capture has not
  established whether it is omitted or replaced. Keep motion blur on.
- DLSS runs at the final post pass, which sees the motion-blurred image.

## Super Resolution

- The engine renders at a fraction of the screen when `rs_enable` is 1 and
  `rs_forceFractionX/Y` are set. The add-on writes those variables (records in
  `.data`, found by name, validated by default text and type) and upscales at the
  final pass; Mode 0 restores the values read at start. 33% was reached once with
  this and then crashed once (heap corruption in the game thread, cause unknown).
- Writing a window style from the present thread froze the game
  (`SetWindowLongPtr` waits on the window's thread); a helper thread does it now.

## Textures are blurry at a low render scale

Surface textures are virtual textures (8192x8192 BC3 caches with 1 mip). The pixel
shader computes the feedback mip from screen derivatives and samples a page table
with `sample_d`, so the mip follows the render resolution. Sampler bias on
anisotropic and repeating trilinear samplers did nothing, and neither did writing
`vt_feedbackLodBias` (-2.09 at 33%). A negative `MipLODBias` on **every** sampler with
mips fixed it (user-confirmed, Ultra performance). The page-table sampler is not
anisotropic, which is why the first filter missed it.

## CPU cost of the add-on's hooks

The game binds about 20,000 samplers and records about 4,300 indexed draws per frame from
several threads. Measured at 33% render scale, 2560x1440 output:

| Version | Sampler hook | Draw hook (jitter) |
|---|---|---|
| One mutex, a description read and two hash lookups per bind | 152 ms per frame summed over threads | 11 to 14 ms |
| Per-thread cache of decisions, shared table only on a miss | 0.8 ms | 13.7 ms |
| Per-thread caches of view to depth resource and vertex shader to `mvpmatrix` | 0.8 ms | 3.2 ms |

Frame rate in the same spot went from about 45 to about 100 after the sampler change. The
user confirmed the performance improvement on 2026-12-10. The remaining limit is
not established as engine-only. `kProfile` in `core.cpp` turns the timers on
(they cost CPU themselves).

### Background performance investigation (2026-12-10)

Automated timing worked with the game unfocused, without window changes or input
injection. DLSS ran at 852x479 to 2560x1440, with `r_swapInterval` reading 0. GPU
utilization was commonly around 45 to 51 percent; this is a device-wide counter.
Baseline FPS varied substantially, so isolated faster samples do not prove a win.

A Windows ETW CPU trace, recorded without debugger attachment or suspension,
showed repeated shared-lock contention in the permanent development loader's
callbacks. The sampler/draw timers above do not include that gate. This is
evidence of remaining development-loader cost, not proof that removing it will
reach full GPU utilization. `evilwithin/build.bat` now builds a single DLL without
the hot-reload gate. The standalone build was subsequently installed and its
startup was confirmed in the loader log. The user reported the same performance
as the development build. Removing the gate therefore has not demonstrated an
FPS improvement in that test; observed contention alone did not establish it as
the limiting factor. The RAM attribution was unresolved then; the callback
accumulation identified later is described below. Image behaviour remains unverified.
The user clarified that the earlier 480p "without DLSS" comparison used F8 with
the add-on still installed, so a baseline with the add-on fully disabled is still
needed before attributing the remaining limit to the engine.

Live experiments with engine job controls, LOD, shadow-map count and CPU affinity
did not establish a reliable improvement. The user reported rapid RAM growth
after the repeated shadow-map-count experiments and killed the game. The cause
is unconfirmed; variable type/default validation does not establish that a live
write preserves the renderer's allocation and cache invariants. The original core
was restored, no game config was changed, and all engine/affinity experiments were
removed from the harness. Do not repeat them without establishing live-update
safety and the memory-growth cause first.

In a subsequent standalone-build session, without further automated engine writes,
private memory rose from 6.54 to 7.34 GiB over a 25-second read-only observation.
This does not identify a leak or its source, but memory growth cannot be attributed
solely to the earlier engine experiments. A comparison with the add-on fully
disabled is needed for memory as well as performance.

The remaining harness only records timing and memory. It refuses to start below
8 GiB of RAM/commit headroom, and stops measuring on 256 MiB private-memory growth
or below 6 GiB headroom. It cannot stop a leak in the game and does not terminate
the game. Its new safeguards are build-verified only, not verified in game.

### RAM investigation with the add-on disabled

With `tewdlss.addon64` disabled and ReShade 6.8 still loaded, monitored private
memory was about 4.52 GiB, then settled near 4.58 GiB. During an active 62-second
window it rose only 8.1 MiB; CPU time increased by 247 seconds over that window.
The user also reported that it no longer seemed to be growing. This implicates
an add-on-dependent path, but the sustained-growth cause is not yet isolated.

A WARP test reproduced a separate sampler ownership bug: with an original bias
already at -8 and a negative requested bias, clamping produced an identical
descriptor. D3D11 returned the original object, the cache inserted it as its own
non-owning sentinel, and cleanup skipped two owned references. Skipping the
unchanged descriptor fixes that case: references after cleanup changed from 3 to
the original 1. This small, confirmed defect does not establish the cause of the
multi-gigabyte in-game growth. The fix is built, not yet tested in game.

An isolated helper used synthetic 640x360 inputs and 1280x720 output with the
installed DLSS runtime/default model. A Windows Job Object limited the helper's
private memory to 1.5 GiB; its measurement loop also had a 1 GiB soft budget and
15-second limit. After warmup, steady evaluation added 0.88 MiB over 240 frames.
Ten distinct output widths increased private memory to about 864 MiB; requesting
`FreeMemOnReleaseFeature` reduced the corresponding run to about 651 MiB but did
not remove all retention. Repeated switching between two previously used widths
stayed nearly flat with or without that hint. These tests reproduce size-dependent
retention, not the unexplained sustained in-game growth, and do not justify
claiming a fix for it.

`build.bat memory` prepares a diagnostic standalone build with creation/cache
counters and a memory stop. It samples memory every 250 ms, writes counters every
two seconds, and stops add-on work below 8 GiB RAM/commit headroom, above 8 GiB
private memory, or on over 512 MiB growth after a 20-second DLSS warmup. It restores
the actual startup scale/swap values, disables add-on shortcuts while stopped
(still tracking releases), and preserves the INI. It cannot guarantee that an
already-running game/driver leak stops. The diagnostic build was subsequently
installed with the game closed and tested in a subsequent run.

That diagnostic run confirmed continued private-memory growth with exactly one
feature creation, one camera-buffer creation, zero sampler-cache entries and a
constant shader cache (1,973 shaders, 7,227,972 bytecode bytes during gameplay).
The 512 MiB growth stop triggered at 4,812 evaluations. Evaluations and measured
cache counters stayed unchanged afterward, but private memory still grew by
512 MiB over the following 60 seconds. This rules out repeated feature recreation
and growth of those measured caches in that session; it does not isolate a
driver, runtime, unmeasured cache or engine-side cause.

The stop path still entered the per-draw viewport check before returning. It now
returns before viewport/capture work in draw and indirect callbacks. This did not
prevent growth in the native comparison; the global ReShade subscription remained.

The next isolation build, `build.bat memory-native`, leaves game scale/vsync and
window state untouched and omits added jitter, sampler replacement and particle
snapshots. It retains DLAA/output sharpening, metadata and memory diagnostics, and
the persistent F8/hotkey controls. The INI is preserved. It was installed after
the game exited. This narrower comparison also reproduced growth. It created one
feature and one camera buffer, with an empty sampler cache and constant shader
cache; memory continued growing after evaluations stopped. No further live
feature-switch experiments were needed to identify the allocation path below.

### ReShade pipeline destruction callback accumulation

**Confirmed in a standalone reproduction and supported by the initial fixed gameplay run.**
A short Windows VirtualAllocation trace from the stopped native diagnostic run
located repeated allocations inside ReShade's destruction-notifier registration
from blend, depth-stencil and rasterizer state creation. This explains why
disabling DLSS work did not stop the allocations: our `destroy_pipeline` event
subscription was still present.

On the installed ReShade 6.8.0.2155, `register_destruction_callback_d3dx` prefers
`ID3DDestructionNotifier` and registers a new callback without checking whether
that object already has one. D3D11 returns the same cached state objects for
identical descriptors. The game's repeated creation requests therefore appended
callbacks to still-live objects, including one heap-allocated capture per request.
Our own bytecode table filtered these non-shader states, so its counts stayed
constant while the notifier lists grew outside it.

A bounded helper used the exact installed ReShade DLL and an NVIDIA D3D11 device,
without the game or DLSS. It held one non-default blend, depth and rasterizer state
and made 200,000 additional identical creation requests for each. All returned the
same three cached objects:

| Listener | Private memory growth |
|---|---|
| Global `destroy_pipeline` listener | 34.04 MiB |
| Control add-on without that listener | 0.00 MiB |
| Shader-only private lifetime tags, with a real shader tracked | 0.87 MiB initial warmup; flat from 50,000 to 200,000 iterations |

The helper had a 512 MiB Windows Job Object memory limit and a ten-second loop
limit. Its initial WARP trial was invalid for this comparison because ReShade
skips software devices; the results above are from the wrapped NVIDIA device.

The loader no longer subscribes to global `destroy_pipeline`. It attaches a
private COM lifetime tag only to vertex/pixel/compute shaders whose bytecode is
cached. Repeated tracking reuses the same tag. The tag owns CPU metadata but no
shader reference, and erases the entry when the shader dies. Shared metadata and
pinning the permanent loader keep the callback safe if shaders outlive add-on
unregistration; the hot-swappable core ABI is unchanged. No D3D calls occur under
the metadata mutex.

Focused tests proved tag reuse, cache cleanup on shader destruction, metadata
survival after its original owner resets, and final metadata release after the
shader dies. A wrapped-hardware test also tracked a shader from creation to
destruction while the state-churn test stayed flat. All four build flavours pass.
The full-feature memory-diagnostic build containing this fix was installed with
the game closed, preserving the INI. In the initial follow-up, private memory
dropped from 5,270.6 to 4,928.4 MiB over 58 seconds while evaluations advanced from
8,128 to 13,529 and the stop remained inactive. The user also reported the old
runaway no longer appeared. Later scale changes caused a one-time allocation
increase that tripped the conservative diagnostic stop, followed by stable memory.
This supports the callback-accumulation fix in the observed session; long-session
coverage and any FPS improvement remain unverified.

At the user's request the automatic memory stop has now been removed entirely,
including its rendering, shader-caching, hotkey and overlay interlocks. The memory
build retains passive two-second logging only. Its legacy `stopped` CSV field is
always zero; this removal alone changed no saved setting defaults. The separately
requested new-install defaults are recorded above. The read-only benchmark's
separate limits stop measurement only, not the add-on.

Another add-on subscribing to the same global event on this ReShade build could
re-enable the accumulation path. This workaround removes our subscription only.

### Release preparation (2026-12-10)

`build_release.bat` links loader and core with `TEW_STANDALONE` and `TEW_RELEASE`.
The release excludes manual shader/frame captures, jitter inversion and draw
diagnostic controls, benchmark request polling and passive memory CSV diagnostics.
Only rendering-related callbacks are registered; F8 and Enable hotkeys remain.
It carries version 1.0.0 in the Windows version resource and overlay. Rendering
and saved-setting defaults match the full standalone build. No vendor binaries
or user settings are included. `tools/package_release.py` checks x64, retained
controls, excluded diagnostic strings, exact ZIP membership and payload hashes.
The exact release binary was installed and the user confirmed "works fine" on
2026-12-10. Its SHA-256 is
`012fd9f48200be1050735e1daf73ff1ba178cde728387d10e32bf6c4e16c8fd7`.
Duration and modes were unspecified; this does not establish long-session or
all-mode stability. The GitHub release promotes these tested bytes unchanged.
The ZIP's bundled documentation predates this check; current release notes
record the later confirmation. Nexus publication is handled by the user.

### Motion blur off investigation (2026-12-10)

The user requested blur-off support and installed the hot-swappable development
loader/core. No blur-off rendering fix has been installed yet. F11 captures are
manual and work even when the DLAA checkbox is off.

Existing blur-on capture 8 has other camera sources: point lighting `7378d1c2`,
fullscreen lighting `72a43206`, and fog `654b240e`. Their pixel constant buffer
contains the inverse view-projection rows at bytes 16-79 and camera origin at
80-95. In that capture the latter two passes' inverse matrices match the native
camera-motion pass exactly. Inverting these rows reconstructs the native
projection basis within 4.3e-7. This suggests a fallback using the previous
frame's camera, but does not establish that these passes survive blur off or
validate temporal reprojection during motion. A blur-off capture is still needed.

After installing the development build, the game crashed; the user thinks it
happened after disabling motion blur. Logs confirm one core load and a successful
DLAA evaluation before the crash, with no new capture directory. Offline analysis
of the saved Windows crash dump shows an access violation in
`ntdll!RtlpLowFragHeapAllocFromContext` while a game worker allocates memory.
That is evidence of corrupted heap state, not attribution of the corrupting
write. There is no add-on frame on that faulting stack; this does not exclude
earlier add-on corruption. An older December 9 dump instead faults directly in
an older core, so it is not the same demonstrated failure.

After the crash, the saved game setting is `r_lpp_CameraBlur "0"` and the add-on
INI has `Enabled=0`. Leave those choices intact and obtain the next manual capture
from a fresh blur-off launch rather than repeatedly toggling the setting live.
No engine data, game configuration or rendering code was changed as a speculative
crash fix. Crash evidence stays in ignored local build output.

#### Blur-off capture and experimental fallback (2026-12-11)

Manual capture 9 was taken with DLAA and Motion Blur off. In all three frames,
`8a6aaa58` is absent, while `72a43206`, `654b240e`, the composite, FXAA and final
blit remain. Lighting and fog have identical inverse matrices and origins. Both
use the full-resolution scene depth copy at pixel t0, even though lighting's
output viewport is half resolution. This confirms the missing input pass as the
reason the old integration never evaluates with blur off.

The experimental core copies one lighting/fog camera constant buffer per enabled
frame, retains two camera buffers and one current depth SRV, and reconstructs
motion at the composite only if the native camera-motion pass was absent. All
camera work stays on the immediate context/GPU. A one-thread compute shader
inverts the previous camera-relative inverse matrix into the existing motion
shader's layout. It uses the origin difference rather than absolute world
coordinates, avoiding large-world subtraction error. The native motion shader
is unchanged. Buffer sizes are checked; camera/depth ownership is bounded and
cleared on resize, device destruction and core stop.

First use, camera gaps, resolution changes and changes between native/fallback
sources reset history. No history survives a missed camera frame or a device
reset. The overlay/log identifies the fallback. No engine settings are forced,
and the earlier setting-change heap crash remains unexplained.

The core and all four HLSL strings compile. An isolated helper exercised 16
synthetic camera sequences on WARP and NVIDIA hardware, including translation,
rotation, nonzero jitter, frame gaps, resolution changes and alternating source
constant-buffer sizes. It checked the packed camera against NumPy inversion,
the actual structured-buffer-to-constant-buffer GPU copy and the unchanged
motion shader's full output against an independent CPU projection reference.
Maximum packed error was 4.77e-7; maximum motion error was 6.68e-6 pixels. The
D3D11 debug layer was unavailable, so those runs do not claim debug-layer checks.
The user enabled the hot-swapped core with blur off and confirmed "DLAA runs
with blur off" after being asked to move the camera briefly. The log identified
lighting/fog history and evaluation at 2560x1440. A later log also showed
852x479 to 2560x1440 evaluation; that SR image quality is not separately confirmed.
The user explicitly requested official (non-pre-release) publication of 1.0.1 on
both platforms. The exact single-file package remains unplayed, and the notes
retain that distinction; no long-session or setting-change crash fix is claimed.

## Post effects off (`r_skipGlare`, 2026-12-14)

With `r_skipGlare "1"` in `the evil withinConfig.cfg` the final post pass
(`11e93968`) is replaced by a plain copy shader (`03405b20`, also used earlier in
the frame, so it cannot be the trigger). The add-on then never evaluated. It now
runs at the final blit (`b95da120`) when no composite ran, and takes the scene
depth for jitter from the source of the depth copy the camera passes read.
The user confirmed "it works now" with the cvar set (2026-12-14); modes not specified.

One access violation inside `EvilWithin.exe` happened the same day with the cvar
set and the previous build installed, with no add-on frame on the faulting stack.
Cause unknown.

Development builds also offer unsaved test boxes for `r_skipLensFlareSurfaces`,
`r_skipEmissiveGlare`, `r_skipPostProcessNoise` and `r_screenGrainAmount`. The
user reports the game works with all of them (2026-12-14); which of them change
the picture was not reported.
