# Watch Dogs DLSS

## 1.2.5 — 2026-12-19

- Fix flickering along the bottom and right edges with motion blur on, when
  upscaling or with Windy City II. The jitter can leave the last row or column of
  the scene undrawn; it is now filled before the game's motion blur smears it.
- Turn Stabilize distant lights (Windy City II) off by default. A saved choice is
  kept.

Validation: the user confirmed the flicker is gone in game through the
development loader. The exact standalone binary has not had a separate gameplay
session. The optional RenoDX HDR package remains at 1.2.1.

## 1.2.4 — 2026-12-07

- Fix profiler wires and other depth-tested world markers showing through walls
  and characters with upscaling or Windy City II. The redirected HUD target had
  an empty depth buffer; it now keeps the game's depth at native size and gets
  the scene depth scaled up when upscaling.
- Find the render scale setting in the `Disrupt_b64.dll` linked 2014-10-08, which
  reported "Render scale setting not found" and had no quality presets.

Validation: the user confirmed both fixes in game through the development loader
(wires in DLAA and super resolution; the presets with the older DLL in the 2019
game files). The exact standalone binary has not had a separate gameplay
session. The optional RenoDX HDR package remains at 1.2.1.

## 1.2.3 — 2026-12-03

- Resolve Windy City II native DLAA after late lighting/bloom effects, before
  the HUD, at native resolution. Those effects previously bypassed DLAA's
  temporal filtering. Base-game DLAA retains its previous early placement.
- Normalize HDR late DLAA/SR exposure to RenoDX's configured diffuse white,
  improving neon glow in Quality/Balanced without lowering jitter strength.
  Invalid or unavailable settings use neutral exposure. Model selection and
  runtime overrides are preserved; some models always use auto-exposure.
- Extend the existing slow-highlight blur/glow filter to visible street/shop
  lamps that its previous distance/brightness limits excluded.
- Allow development-only manual captures with DLSS disabled and include
  pre-resolve colour and exposure values. Diagnostics remain out of releases.

Validation: the user confirmed improved SR glow, steadier DLAA with a correct
HUD/image, and stable shadows/AO with the camera still in the tested scene.
All eleven compute shaders compile/create. GPU checks pass exposure scaling,
invalid-settings fallback and lamp filtering/rejection; the single-file build
and package/dependency checks pass. The exact standalone binary has not had a
separate gameplay session. Broader scenes/settings/models remain unverified;
small distant flicker and the moving white-edge report are not claimed fixed.
The optional RenoDX HDR package remains at 1.2.1; replace only wddlss.addon64.

## 1.2.2 — 2026-12-03

- Recognize the history-free resolve used during the motel exit transition.
  Previously this could temporarily stop DLSS and show the misleading
  "Resolve pass not running" warning despite Temporal SMAA being selected.
- Reset DLSS history when entering or leaving a history-free resolve.
- Improve development-only manual captures to include unrecognized upstream
  passes and stop incomplete image sequences after eight frames. These
  diagnostics are excluded from the standalone release.

Validation: the captured shader's depth, colour, velocity and constant-buffer
layout matches the supported resolve inputs. The updated development core
evaluated DLAA on the additional pass, and the user confirmed that leaving
the motel no longer interrupts DLSS. The exact standalone binary has not had
a separate gameplay session; the affected reporter's installation remains
untested. This update does not fix the separately reported moving white band
at the screen edges. The optional RenoDX HDR package remains at 1.2.1.

## 1.2.1 — 2026-12-03

- Add a persistent DLSS model dropdown: Default, J, K, L, M and legacy E.
  Changing the request recreates DLSS with a fresh history without restarting.
  Default remains the initial choice; runtime/driver overrides still apply.
- Fix the separate Windy City II RenoDX profile when motion blur is disabled.
  The previously uncovered four-input tonemap now receives HDR processing and
  Game Brightness scaling, with its scene alpha preserved. Existing shader
  payloads remain unchanged. The portable build avoids Debug CRT dependencies.
- Store NGX writable data under Local AppData while keeping the game folder as
  the DLSS runtime search path. Add stage-specific startup diagnostics and a
  per-user log fallback for protected installations. This is not a claim that
  every community DLSS startup failure is fixed.

Validation: the user reproduced inactive Game Brightness with motion blur off,
then confirmed the installed HDR correction works. The development core with
model selection hot-loaded and evaluated DLAA/SR successfully. The actual built
HDR shader passed a synthetic original-shader baseline (maximum RGB error
7.16e-7), alpha preservation, finite HDR and independent brightness checks.
The single-file DLSS build and both packages pass build/dependency checks;
its exact standalone binary has not had a separate gameplay session. Existing
known limits and broader model/runtime compatibility limits remain.

## 1.2.0 — 2026-11-30

- Add Windy City II 1.3.0 shader support in DLAA and all SR presets.
- Fix missing HUD/menus in Windy City SR by recognizing its filtered final pass.
- Fix pause-background flicker in DLAA and SR. Normal gameplay jitter resumes
  when the pause grid effect disappears; DLSS remains enabled throughout.
- Default the full-frame stable-DOF history off for Windy City to avoid ghosting.
  Add a separate far-highlight filter for DOF and bloom. Some flicker remains.
- Add the optional, reversible car headlight shadow switch for Windy City II,
  with a preparation tool. Changes apply at the next game launch.
- Add a remembered Enable hotkeys checkbox below Sharpness for F8/F9 and the
  development-only F10 capture. Overlay controls remain available when disabled.
- Recognize the output shaders in the optional Windy City RenoDX compatibility
  build, preserving the high-resolution HUD in HDR SR.
- Add a development loader and four-frame GPU diagnostics in source builds.
  The player download remains one add-on file, without development capture code.

Validation: repeated live development-core swaps; user-confirmed DLAA/SR HUD,
pause-menu stability, hotkey controls, HDR brightness sliders and restored car
headlight shadows; compiled single-file and development builds; all ten compute
shaders compiled; checked headlight data round-trip and on/off restoration.
The exact standalone release binary has not yet had a separate gameplay session.

Known limits: residual distant-light/bloom flicker, fence shimmer, tyre-text blur,
one tested PC/game build, and unverified combinations of the new RenoDX build
with OptiScaler Neural Rendering. Fourteen rarer Windy City UI shader variants
are not covered by the RenoDX build. No reflection/sharpening change was made
for the car-speckle report; the user asked to leave that investigation.

## 1.1.0 — 2026-11-29

HDR integration, remembered quality presets, DOF controls, D3D12 device guards,
and upscaling flicker fixes. See the tagged GitHub release for the original notes.
