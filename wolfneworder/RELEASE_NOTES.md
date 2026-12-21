# Wolfenstein: The New Order DLSS 0.1.1 — pre-release

Fixes for 0.1.0, and OptiScaler support. To update, replace `wnodlss.addon64`;
your settings are kept.

## Fixed

- **Heavy blur in Super Resolution while depth of field was active**, for example
  when aiming down sights: only part of the screen stayed sharp.
- **Flickering menus.** Jitter now runs only while DLSS is processing frames.
- **Slightly wrong motion vectors far from a level's origin**, which softened the
  picture. The camera matrix is now inverted in double precision.
- **If DLSS cannot start**, jitter and the lower render resolution switch off, so
  the game's normal picture comes back.

## New

- **MSAA is turned off while DLSS is on**, because DLSS cannot run with it. The
  game has no menu entry for MSAA, but id5 Tweaker's default `id5Tweaker.ini` sets
  `r_multisamples 2`. The panel shows a warning if MSAA is on.
- **OptiScaler menu window.** OptiScaler can replace the add-on's DLSS with FSR,
  but its menu cannot show in an OpenGL game. When `OptiScaler.ini` is in the game
  folder, the add-on opens a small window for it, minimized, once DLSS runs.
  Restore it from the taskbar, click it and press Insert.

## Tested

This exact file was played at 2560x1440 on an NVIDIA RTX card, including part of
Chapter 12. OptiScaler 0.9.5 (as `winmm.dll`) with FSR 3.1 and id5 Tweaker (with
MSAA off) ran in development builds of this version, on the same card.

## Known limits

- Not tested: AMD and Intel cards, the automatic MSAA switch against id5 Tweaker's
  default settings, other resolutions, long sessions.
- Camera motion only: characters, moving objects and the inside of moving vehicles
  can look softer or leave slight trails.
- Reported and not reproduced: black speckles in bright areas of Chapter 12, and a
  crash with id5 Tweaker installed.
- Video cutscenes are not processed. The game's 60 fps cap is untouched.

## Requirements

ReShade with full add-on support (OpenGL), `nvngx_dlss.dll` from NVIDIA, an RTX
GPU, and **Screen Space Reflections on** in the game. See [INSTALL.txt](INSTALL.txt).
