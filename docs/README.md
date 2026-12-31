# Notes on the three add-ons

What we know about getting DLSS into games that never had it, from four games
done as ReShade add-ons. Written down so the next game starts from this, not from
nothing.

| Page | What is in it |
|---|---|
| [how-it-works.md](how-it-works.md) | The method that all three share, and the problems that came back in each |
| [nfs-2015.md](nfs-2015.md) | Need for Speed (2015): TAA with real jitter, render scale in memory, garage |
| [watch-dogs.md](watch-dogs.md) | Watch Dogs: no jitter at all, hidden render scale, HDR and OptiScaler |
| [ac-syndicate.md](ac-syndicate.md) | Assassin's Creed Syndicate: projection jitter, geometry-derived motion, exposure bug |
| [ac-syndicate-audit.md](ac-syndicate-audit.md) | Syndicate SR audit: performance evidence, Watch Dogs comparison, object-motion investigation |
| [pitfalls.md](pitfalls.md) | Everything that went wrong, by symptom, with the cause |
| [thehunter.md](thehunter.md) | theHunter: native TAA jitter/velocity, FSR scale reuse, DLAA and late SR prototype |
| [re3.md](re3.md) | Resident Evil 3 (DX11 non-RT, DX12 RT): TAA inputs, lens distortion, low-scale game limit |
| [re2.md](re2.md) | Resident Evil 2 (DX11 non-RT): port of the RE3 add-on, RenoDX fullscreen gray screen |
| [evilwithin.md](evilwithin.md) | The Evil Within: camera motion, DLAA/SR, virtual-texture mip bias and ReShade callback memory growth |
| [evilwithin2.md](evilwithin2.md) | The Evil Within 2: TAA replacement, render scale, volumetric light, SSAO edges, performance |
| [wolfenstein-tno.md](wolfenstein-tno.md) | Wolfenstein: The New Order: OpenGL add-on, GL/D3D11 interop, camera motion precision, SR grade replay, shadows |
| [wolfenstein-tob.md](wolfenstein-tob.md) | Wolfenstein: The Old Blood: camera from world geometry, jittered shadow pass, lens flare queries, RTX VSR for videos |
| [doom-2016.md](doom-2016.md) | DOOM (2016): one add-on for OpenGL and Vulkan, device extensions for DLSS below ReShade, SR passes, ambient occlusion, performance |

How sure to be: a line is **confirmed** when a person saw it in the running game
or a measurement shows it. **Suspected** means reasoned or seen once. Where the
text does not say, it is confirmed. Everything was done on one PC (RTX 5060
Laptop, 2560x1440), so other cards, resolutions and game builds are untested.

What is not here: game shader bytecode or disassembly (not ours to publish).
Shaders are named by the hash the add-ons use to find them; a game update that
changes a shader changes its hash.

The code is the other half: each game's folder has its README (user view) and the
sources. `tools/hot-reload` is the development helper described in
[how-it-works.md](how-it-works.md#developing-without-restarting-the-game).
