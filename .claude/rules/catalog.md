---
paths:
  - "qml/src/services/**"
  - "core/**"
  - "scripts/**"
  - "qml/resources/whatsnew.json"
  - "assets/**"
---

### Package catalog — hybrid model

| Phase | Source | Purpose |
|-------|--------|---------|
| Startup | R2 `assets/index.json` | Catalog metadata, package size + SHA-256 (download verification) |
| On-demand | `makineceviri.org/api/v2/games/{appId}` (Makine-WEB Worker → D1 `makine-catalog`) | Install steps, notes, contributors, variants |

- **A recipe fix is a D1 change**, not an R2 one: neither the launcher nor `catalog_validate.py` reads R2 `assets/packages/*.json` — an old mirror that has drifted from D1.
- **A recipe reaches every launcher at once.** A new step action makes the recipe unrunnable for older builds, so: bump `steprules::kRecipeLevel` (`installsteprules.h`) with the action — the detail request sends it as `X-Makine-Recipe` — and put the recipe older launchers can run in D1 `install_methods_compat` (`level` = the new level; Makine-WEB `migrations/0009`). 0.1.5 sends nothing (level 1).
- **A patch is checked against the copy it was made on** — OyunBul's fingerprint (`gameprint.h`: the package's `game.bin`, or the catalogue's `fingerprint.exe`/`altExes`/object `keyFiles`), byte-compatible with OyunBul.exe (`test_gameprint`). Another version or another folder holds the install for the player's "Yine de kur"; `${exeDir}`/`${gameRoot}` in run args are recipe level 4 (`docs/patch-programs.md`; what our patch tools still need, and the plan: `docs/yama-araclari.md`).
- **The launcher's own news has one source** — `qml/resources/whatsnew.json` (release notes + plan) is built in and shown on "Yenilikler" (`WhatsNewScreen.qml`, `releasenotes.h`). The same file plus `latest`/`store` goes to the CDN as `assets/launcher.json` (`just launcher-json`, Assets push), which is how 0.2.3+ hears of a new version: ZIP compares `latest` and opens the release page, the MSIX compares `store` and opens the Store. Bumping the version without a `whatsnew.json` entry fails `test_releasenotes`; raise `store` only after Partner Center has published. `assets/update.json` is 0.2.2-and-older only — leave it.
- **A patch's own program (`run` step) runs under a contract** — [`docs/patch-programs.md`](docs/patch-programs.md): the step's `requires` files are checked in the game folder first, the program starts from a `%TEMP%` copy of the package whose scripts set the game folder the launcher found (`runstage.h`: `set OYUN=D:\…` → `%MAKINE_OYUN%`), `<game>/.makine` notes the folder, what it changed is recorded as `_program:` (`changescan.h`; nothing changed = not installed), and its `uninstall` program is waited on. Recipe level 3.
- **Launchers fetch `index.json` again only when the catalog version moves** (`MAX(catalog_versions.version)` from `/api/v2/catalog/meta`; `/catalog/delta` always answers 410 so they take the full index). A rewritten `index.json` alone (`scripts/deploy.py`, an Assets push) reaches nobody who has synced before — the admin panel (makineceviri.org/admin/paketler) raises the version on every publish and has "Launcher'lara duyur" for changes made outside it. The launcher asks at start, on Ctrl+R / library refresh, every 30 min and when the window regains focus (≥10 min apart; quiet when unchanged). A new index (`version`/`generatedAt`) drops every cached detail. `Makine-Launcher-Assets` `main` must equal R2 — a push there syncs `assets/` to R2.
- `packages/<dirName>/` is reused for an install/update only when `data/package_stamps.json` says it was extracted from the package the catalogue lists now (`packagestamp.h`). Cached covers are re-asked every 3 days with `If-None-Match: "<md5>"` (R2's ETag) — `cache/image_checks.json`.

- **"Yakında" (coming soon)** — a catalog entry whose `dataUrl` is not on `https://cdn.makineceviri.org/` (empty, or another site) gets `comingSoon` (`CatalogStore::catalog()`): a disabled pill on the game page, status `soon` in the library/filters, never a download or a failure report. `externalUrl` and partner flags in `index.json` are ignored; a local package still installs.
- **A game may have several patches** — `index.json` entry keys stay the default patch (what older launchers install); optional `label`, `gameVersion` {label, steamBuild, date} and `alternatives` [{id, label, …, dataUrl, checksum, dirName}] add the others (contract with Makine-WEB; `scripts/patch_alternatives.py` checks them). A catalogue entry describes one patch at a time (`PackageCatalogEntry::pkg`: the one being installed, else the installed one, else the default), so recipe, dirName, checksum and update check follow it; its detail is `?pkg=<id>`, cached as `cache/packages/<appId>--<id>.json`; `installed_packages.json` keeps `pkg` + `dirName`. The game page warns when the game's build (appmanifest `buildid`, else `assets/game-builds.json`) is past the patch's `gameVersion.steamBuild` (`patchcompat.h`).
- Entry points: `PackageCatalog::loadFromIndex()` + `enrichPackage()`
- CDN config centralized in `qml/src/services/cdnconfig.h`
- Prefixes: `assets/` (index, packages, images, banners) · `data/` (encrypted `.makine` packages)

