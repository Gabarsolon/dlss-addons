# theHunter: Call of the Wild

- Development rendering lives in `src/core.cpp`; `src/loader.cpp` and `src/host.h`
  form the stable hot-swap boundary. Changing either requires a game restart.
- Never close a game the user is playing. Install loader changes on their exit.
- Keep shader hashes, bindings and copied constant-buffer data in the loader.
  Metadata callbacks must not wait for the render/reload gate or call D3D while
  holding the metadata mutex. Never retain mapped pointers after Unmap.
- Let the user time F11 captures manually. No automatic screenshots or captures.
  Captures, game shaders/disassembly, vendor SDKs and local paths stay out of git.
- Keep a persistent Enable hotkeys checkbox at the bottom of the overlay.
- Use actual engine TAA jitter and velocity after verifying the live bindings.
  Static shader names do not prove motion coverage or visual correctness.
- Build success is not live DLAA/SR verification. Do not claim either works until
  runtime logs and the user's image confirm it. Do not ship diagnostic builds.
