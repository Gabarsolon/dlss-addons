# The Evil Within DLSS 1.0.2 — Post effects off support

The user confirmed DLAA with post effects off in the development build. The exact
single-file package has not been played.

## New in 1.0.2

- **Works with post effects off.** With `r_skipGlare "1"` in the game's config
  (used by "no post processing" edits) the final post pass is replaced, and 1.0.1
  did nothing. DLSS now runs at the final screen blit in that case.
- **Disable game post effects** checkbox in the overlay, off by default. It sets
  `r_skipGlare` live: the game's final grading, grain, glare and lens pass. Left
  unticked and untouched, the game's own config value stays.
- Motion blur is separate: use the game's graphics menu.

Install the single `tewdlss.addon64` with the game closed; keep `tewdlss.ini`.
ReShade with full add-on support and `nvngx_dlss.dll` are separate downloads.

## Known limits

- The exact release binary is unplayed. Which render scales were tried with post
  effects off was not reported.
- One crash inside `EvilWithin.exe` happened with `r_skipGlare 1` set and 1.0.1's
  rendering code installed, with no add-on frame on the faulting stack. Its cause
  is unknown; this update does not claim to fix it.
- A user reported visual glitches in some cutscenes. They were not reproduced and
  are not addressed.
- Camera-only motion vectors: moving characters and effects can ghost.
- Long sessions, other resolutions/GPUs and HDR interoperability remain unverified.

See [INSTALL.txt](INSTALL.txt).
