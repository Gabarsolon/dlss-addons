---
name: release
description: Release a game's add-on to GitHub and Nexus Mods. Use when cutting a release, tagging, packaging, or reading or editing a Nexus Mods page or file.
---

# Release

## Order

1. Version: `<game>/src/version.rc`, `<game>/tools/package_release.py`,
   `INSTALL.txt`, `RELEASE_NOTES.md`, `<game>/nexus/`. Done when a search for the
   previous version finds only history.
2. Build with `build_release.bat`, run the game's offline tests and shader check,
   then its package script (`tools/package_release.py`, or the game's `.ps1`).
3. Commit, push, tag, `gh release create` with the zip, the `.addon64` and
   `SHA256SUMS.txt`. A build the user has not played is a pre-release.
4. Root `README.md`: point the game's download link at the new tag; compare the
   table with `gh release list`.
5. Nexus upload, then read back.

## Rules

- Keep the root `README.md` in step: a new game folder adds a row to its table,
  and every release (a pre-release marked as one) updates that game's download
  link to the latest tag. Before finishing a release, compare the table with
  `gh release list`.

Tags are `<game>-vX.Y.Z` (the first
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

## Met while releasing

- Run batch files as `cmd //c '.\build_release.bat'`. Without `.\` it is not
  found, the old binary stays and packaging still succeeds: check the binary's
  time and `VersionInfo.ProductVersion`.
- A dirty or out-of-date checkout: commit from a new worktree on `origin/main`,
  copying only the release's files.
- The Nexus `PUT` needs `Content-Type: application/octet-stream`; without it the
  storage answers `SignatureDoesNotMatch`. `GET /uploads/<id>` reports `state`.
