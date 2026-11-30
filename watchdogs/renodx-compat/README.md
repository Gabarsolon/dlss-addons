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
The compatibility build uses the tested Debug target/API 17 build; no PDB is distributed.
The downloaded binary's SHA256 is recorded in the release checksums.
