# Optional Windy City II RenoDX compatibility build

This is a modified [RenoDX](https://github.com/clshortfuse/renodx) build for
Watch Dogs with The Fall of Windy City II 1.3.0. It is not an upstream RenoDX
release. Original RenoDX is by Carlos Lopez Jr. and contributors (MIT license).

With the game closed, back up the existing `renodx-watchdogs.addon64` outside
`bin`, then copy the compatibility file into `bin`. Run only one Watch Dogs RenoDX
add-on. Install Watch Dogs DLSS 1.2.0 separately. Keep your ReShade configuration.

The user confirmed HDR brightness controls in DLAA/SR. The compatibility build preserves the
mod's PQ-addressed LUT, ports its tonemap and both final-output variants, and
covers sixteen UI variants. Fourteen rarer UI variants are not yet covered.
Callbacks ignore D3D12 devices; the new build's Neural Rendering combination
has not been separately verified. Revert by restoring the backed-up RenoDX file.

## Source and reproducibility

`windy-city-ii.patch` contains only our game-folder changes, not game shader
bytecode, captures, SDKs or dependencies. Apply it to RenoDX commit
`828e9517d170777c0ce84d19fb75a06fc936f22a`:

```text
git clone https://github.com/clshortfuse/renodx.git
cd renodx
git checkout 828e9517d170777c0ce84d19fb75a06fc936f22a
git submodule update --init --recursive
git apply <path-to>/windy-city-ii.patch
```

Follow that snapshot's build requirements (VS x64 tools, clang-cl, Ninja, Windows
shader tools and Slang). Configure `clang-x64`, supplying `SLANGC_BIN` if needed,
then build `cmake --build --preset clang-x64-debug --target watchdogs`.
Keep the tested Debug configuration/API 17 source path, but use the static
retail C++ runtime when preparing a distributable binary. The original 1.2.0
optional package accidentally imported developer-only Debug CRT DLLs, causing
load error 126 on PCs without those libraries. Installing the ordinary Visual
C++ Redistributable does not provide Debug CRT DLLs.

Configure a separate output directory, retaining the original shader configuration:

```text
cmake --preset clang-x64 -B build-portable -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded "-DCMAKE_CXX_FLAGS_DEBUG=/Ob0 /Od"
cmake --build build-portable --config Debug --target watchdogs
```

Supply `SLANGC_BIN` as needed. Run `../tools/check-release-imports.py` on the
binary and final ZIP (requires the developer-only `pefile` Python package).
The December 1 runtime-fix candidate has only Windows system DLL imports and
58 shader payloads identical to the tested build. Its dependency-resolution
smoke check passes. On December 2 the user tested the matching installed binary
and confirmed that both Game Brightness and UI Brightness work. The December 3
retest below reproduces the remaining report with motion blur off.
No Debug CRT DLLs or PDBs are distributed. SHA256 is recorded with each artifact.

## 1.2.1: motion blur disabled HDR fix

On December 3 the maintainer reproduced inactive Game Brightness with motion
blur disabled. A manually requested frame shows a different Windy City tonemap,
CRC32 `B051F36B`, with four textures and an 18-register bloom buffer. The original
compatibility replacement `9CA5A76C` expects five textures including a mask.
The new source entry uses the actual scene/LUT/exposure bindings, preserves the
scene alpha, and shares the existing PQ-LUT/HDR helpers and resource upgrade.
The prior shader payloads are preserved; one new replacement is added.

A synthetic D3D11 test using the captured original shader and the actual built
replacement matches the neutral baseline within 7.16e-7 RGB and exactly in alpha.
It also verifies finite HDR values, responsive Game Brightness and world output
independent of UI Brightness. The candidate builds with the portable retail CRT
and passes the dependency check. The user confirmed the installed correction
restores the brightness controls with motion blur off. This Watch Dogs fix does
not establish a fix for the separate RE3 report. Broader graphics settings and
the new build's Neural Rendering combination remain unverified.
