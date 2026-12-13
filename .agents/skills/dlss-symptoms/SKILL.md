---
name: dlss-symptoms
description: Diagnose a picture, performance or stability symptom in a DLSS add-on. Use when something looks blurry, dim, flickering, ghosting, missing or slow with DLAA or SR on, or the game freezes or crashes.
---

# DLSS symptoms

1. Look the symptom up in `docs/pitfalls.md`, then in `docs/<game>.md` ("Met on
   the way"). A match names a cause to test, not a confirmed cause.
2. Pin the reference. Compare against the game's own TAA **at the same render
   resolution and settled** (a native TAA draw made while DLAA runs inherits
   DLAA's history and is not a reference). Record mode, preset, sharpness,
   jitter and mip settings with every capture.
3. Capture both sides: **F11** for the matched frame, or the game's trigger files
   (`docs/how-it-works.md`, "Testing without a person"). Camera still.
4. Look at the user's named object in the final back buffer as well as the DLSS
   output. A region mean can pass while single pixels shimmer or a thin halo dims.
5. Change one input at a time until one change flips the symptom. Prove a
   replaced pass reaches the screen with a temporary tint.
6. Verify in the running game. Offline and WARP tests prove the mechanism only;
   report appearance as unverified until the user or a game capture confirms it.

Done: the user's object looks right, and the cause is written down
(`docs/pitfalls.md` if another game could hit it, else `docs/<game>.md`).

## Where each kind of fault usually sits

| Looks like | First suspects |
|---|---|
| Blur, soft edges | lens distortion or upscale after DLSS, history blend outside DLSS, mip bias |
| Dim glow, neon | DLSS exposure input versus the game's, per-pixel highlight ceiling |
| Flicker, shimmer | jitter sign or size, depth reads not corrected for jitter, unfiltered SR highlights |
| Surfaces or reflections change with mip bias | sampler shared between colour, normal and reflection reads |
| Missing at low resolution, add-on off too | the engine decides by render pixel count; not ours |
| Slow | work per draw under a lock, blocking `Map`, passes the preset does not need |
