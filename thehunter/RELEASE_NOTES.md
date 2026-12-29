Fixes a large frame rate loss on AMD graphics cards, reported by an RX 9070 user running the add-on through OptiScaler. The loss was there even with DLSS switched off.

The add-on read back every constant buffer the game uploaded to the GPU. AMD's driver keeps those buffers in memory that is very slow to read. The add-on now reads only the 48 bytes it needs, from the one buffer the TAA pass uses. Nothing else changed from 1.0.1.

**Pre-release, not yet played in the game.** What was measured is a synthetic test under ReShade 6.8.0, with 1000 uploads of 1 KB per frame:

| GPU | No add-on | 1.0.1 | 1.0.2 |
|---|---|---|---|
| Radeon 610M | 0.23 ms | 18.36 ms | 0.43 ms |
| RTX 5060 Laptop | 0.07 ms | 0.12 ms | 0.15 ms |

A build with the same code also ran native DLAA in a small test program on the RTX 5060, with the correct jitter for each frame. Super Resolution was not tested.

Desktop Radeon cards and OptiScaler are untested, and how much FPS returns in the game is unknown. If anything looks wrong, go back to [1.0.1](https://github.com/Gabarsolon/dlss-addons/releases/tag/thehunter-v1.0.1) and please report it with `hunterdlss.log`.

- To update, replace `hunterdlss.addon64` beside `theHunterCotW_F.exe`. Settings are kept.
- Keep FXAA+TAA enabled. Obtain `nvngx_dlss.dll` separately from NVIDIA.
- An NVIDIA RTX card is still the only supported hardware for DLSS.

Known issues are the same as in 1.0.1: some lamp shadows can flicker at reduced render scales ([issue #9](https://github.com/Gabarsolon/dlss-addons/issues/9)), and the moon can show pixelated edges in Super Resolution.
