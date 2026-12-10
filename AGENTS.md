# DLSS add-ons

ReShade add-ons (D3D11, x64, C++20) that give DLSS/DLAA to games without it.

| Game | Folder | Source |
|---|---|---|
| Need for Speed (2015) | `nfs2015/` | one file, `src/dlss.cpp` |
| Watch Dogs | `watchdogs/` | `src/wddlss.cpp`, optional asset switch in `src/headlight_shadows.h` |
| Assassin's Creed Syndicate | `acsyndicate/` | `src/loader.cpp` + `src/core.cpp` + `src/host.h`, built into one DLL for release |
| theHunter: Call of the Wild | `thehunter/` | `src/loader.cpp`, `src/core.cpp`, `src/dlss.h`, checked renderer data in `src/render_scale.h` and `src/game_sharpening.h` |
| Resident Evil 3 (2020, DX11 non-RT) | `re3/` | `src/loader.cpp` + hot-swappable `src/core.cpp`, built into one DLL for release; read its `AGENTS.md` |
| Resident Evil 2 (2019, DX11 non-RT) | `re2/` | `src/loader.cpp` + hot-swappable `src/core.cpp`, built into one DLL for release; port of `re3/`, read its `AGENTS.md` |
| The Evil Within (2014) | `evilwithin/` | `src/loader.cpp` + `src/core.cpp`, single-file release; read its `AGENTS.md` and `docs/evilwithin.md` |

Watch Dogs also has a development-only loader (`build_dev.bat`): rendering stays
in `src/wddlss.cpp`, compiled as `wddlss_core.dll` with `WDDLSS_DEV`.
`src/dev_loader.cpp` owns ReShade callbacks and caches shader bytecode for replay
on swaps. Core changes can reload live; loader/`src/dev_api.h` changes need a
restart. See the game's README for install/update commands and F10 diagnostics.

Start with `docs/`: it holds what is known about each game, the method all three
share and every bug met, by symptom (`docs/pitfalls.md`). Then read the game's
`README.md` (DLSS input mapping, passes, controls, known limits) and, for
`acsyndicate/`, its `AGENTS.md`. Keep the README in step with user-visible
changes, and the docs with anything learnt.

For theHunter development, read `thehunter/AGENTS.md` and `docs/thehunter.md`.
Its core reloads live; loader/host changes require the user to exit first.

## Build

- Run the `build.bat` in the folder you are changing (`acsyndicate/` also has
  `build_release.bat`: the release is that one). Output goes to its `build/`.
- `SDK` must point at the ReShade, ImGui 1.92.5 and NGX files (layout in each
  game's `README.md`). Unset, it falls back to an `external/` folder.
- There are no automated unit tests. A clean build proves only that it compiles;
  behaviour is verified in the running game, by the add-on's log in the game
  folder and by what the user sees. Report in-game behaviour as unverified until
  one of those confirms it.
- Shaders are compiled when the add-on runs, not by `build.bat`.
  `acsyndicate/tools/check_shaders.py` compiles every HLSL string in its source;
  run it after any shader edit, and do the same for the other games.

## Reverse engineering

- Passes are identified by a hash of shader bytecode (`k...ShaderHash`).
- `<game>/tools/probe` is the capture add-on; `<game>/tools/*.py` read its
  captures and disassemble shaders. `acsyndicate/` has no probe copy; build one
  from another game's if a new pass must be found.
- The games' `tools/` are separate copies, and so are the add-ons: they share no
  code.
- `tools/hot-reload` swaps add-on code while a game runs. It is for development
  only; releases are a single `.addon64`. See its `README.md`. `acsyndicate/`
  builds the same idea in (`ACS_DEV`), with test code that a release leaves out.

## Rules that hold for every game

- Do not patch game code or defeat protection. The add-ons change draw calls
  through ReShade and write checked data values in their own process.
- Do not force a DLSS preset or model: tune the inputs for the default one.
- Every add-on with keyboard shortcuts must offer a persistent **Enable hotkeys**
  checkbox near the bottom of its overlay. Turning it off disables all add-on
  shortcuts, including development capture/test keys, while overlay controls
  remain usable. Keep tracking key releases while disabled so re-enabling does
  not trigger a held key.
- Say what was tested in the game and what was not; a release the user has not
  played is a pre-release.
- Play offline: add-ons in an online game are at the player's own risk (the
  READMEs say so).

## What stays out of git

- Game shader bytecode and disassembly (`*.cso`, `*.asm`): not ours to publish,
  including as excerpts in docs or commit messages. Hashes are fine. Probe
  captures contain bytecode too.
- `nvngx_dlss.dll` and the SDK files: users and builders fetch them from the
  vendors.
- Memory scanners, trigger files for tests with paths from one PC, game folders.

## Comparison screenshot labels

- Use the user's latest explicit image-to-mode mapping, including corrections;
  do not infer modes from image quality or filename order.
- Put **DLAA** tags in the top-right corner and baseline tags (**TAA**, Temporal
  SMAA, etc.) in the top-left, unless the user specifies another placement.
- Reuse the existing programmatic labeling style: bold Arial, white text with a
  black outline (64 px text, 4 px outline and 32 px horizontal margin at 1440p;
  scale proportionally for other sizes).
- Add text using the existing labeling function, preserving the original files,
  resolution and every scene pixel outside the text. Save lossless PNG copies.
  Move superseded, incorrectly labeled copies out of the delivery folder so the
  current comparison has one correctly labeled file per source.

## Commits and releases

- Keep the root `README.md` in step: a new game folder adds a row to its table,
  and every release (a pre-release marked as one) updates that game's download
  link to the latest tag. Before finishing a release, compare the table with
  `gh release list`.

Conventional Commits (`feat:`, `fix:`, `docs:`), with the game named in the
subject when the change is specific to one. Tags are `<game>-vX.Y.Z` (the first
game, NFS, is plain `vX.Y.Z`). Release assets: the single `.addon64` and a zip with
it, the install notes and the licence.

- When the user requests publication to GitHub and Nexus Mods, prepare matching
  versioned packages, publish both, and verify both services before calling the
  release complete. Report direct links. Keep main DLSS and optional RenoDX
  packages separate, and check Nexus categories/primary status after uploading.
  Keep a clean BBCode authoring source for Nexus descriptions. GET responses may
  contain rendered HTML/entity-escaped breaks: never repost them verbatim as
  authoring text. Verify that updates do not display literal `<br>` tags.
- For HDR brightness fixes, reproduce shader-changing graphics options such as
  motion blur and anti-aliasing. Check Game Brightness separately from UI
  Brightness in the relevant DLAA/SR paths; add-on loading and a working HUD
  slider do not prove scene HDR works. State the actual tested modes and limits.

## Nexus Mods uploads

- The Nexus API key is `NEXUS_MODS_API_KEY` in the git-ignored `.env`. Use it for
  every Nexus read or upload. Never print, log, commit or paste it (show key names
  and lengths only), and send it only to `api.nexusmods.com`, in the `apikey`
  header. If it is missing or rejected, stop and tell the user; do not look for
  other credentials.
- The mod page must already exist (the API cannot create one) and the API has no
  publish call: a draft stays a draft. The v1 API is read-only. Uploads and edits
  use the v3 Upload API, base `https://api.nexusmods.com/v3`.
- Ids: the number in the site URL is `game_scoped_id`.
  `GET /games/<domain>/mods/<number>` returns the mod's `id` that the other calls
  need; `GET /mods/<id>/files` lists its file groups.
- Description and summary: `PATCH /mods/<id>` with `summary` and `description`.
  Send the clean BBCode authoring text from the game's `nexus/` folder with real
  newlines, never text read back from GET (it shows rendered `<br />`). Save the
  old description first. The mod name is not editable through the API.
- File: `POST /uploads` (`size_bytes`, `filename`, hex `md5`; required since
  2026-12-01), `PUT` the zip to `presigned_url` with `Content-Disposition:
  attachment; filename="..."` and a base64 `Content-MD5`, `POST
  /uploads/<id>/finalise`, poll `GET /uploads/<id>` until `available`, then
  `POST /mod-files/<file group id>/versions` (`upload_id`, `name`, `version`,
  `file_category: main`, `description` of at most 255 characters,
  `primary_mod_manager_download`, `update_mod_version`), or `POST /mod-files` for
  a first file. Files over 100 MiB need `/uploads/multipart`.
- Upload only the zip that is on GitHub (compare SHA-256), and only when the user
  asks. Never publish or hide a page. Edits to a published page are public:
  confirm those first.
- Afterwards read the mod and its files back and report what the API cannot
  confirm (the summary, the primary flag, the scan status); the user checks those
  on the site.
