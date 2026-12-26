# Makine-Launcher

Turkish game translation launcher: Qt 6 / QML + C++23, MinGW 13.1 / MSVC 2022, vcpkg, CMake. Shared Makine rules load from `C:\Workspace\Makine\CLAUDE.md`.

## Branches and release
- PRs target `dev` (active work, release tags live here). `main` is the default branch with a separate history (no common ancestor with `dev`); it only carries scheduled workflows, so those must also exist there (PR to `main`).
- `git push` goes to origin/dev. Release: tag on `dev`, steps in `docs/RELEASING.md` (`/release-prep`, `/deploy`, `/run`, `/perf-check` are user-run).
- Where things stand: the release table in `docs/RELEASING.md`, per-release history in `docs/status-history.md`. `docs/handoff-2026-11-24.md` is the state before 0.3.0-beta.

## Build and test
`encryption_key.h` is gitignored; generate it once after a fresh clone (needed for every build except `dev-ui`): `python scripts/generate_key_header.py`.

```bash
just dev          # MinGW dev build (Core+UI+tests, vcpkg required)
just dev-ui       # UI-only (no vcpkg, no encryption_key.h)
just test         # build dev, run every suite
just run          # run after build
just core         # core library only
just release-zip-dynamic <ver>   # distribution ZIP
just telemetry-check / telemetry-watch   # telemetry blindness check
```

```bash
export PATH="/c/Qt/Tools/CMake_64/bin:/c/Qt/Tools/mingw1310_64/bin:/c/Qt/Tools/Ninja:/c/Program Files/Git/usr/bin:$PATH"
export PATH="/c/Qt/6.11.1/mingw_64/bin:$PATH"  # Qt DLLs for runtime
```

Presets: `dev` (daily, MinGW+vcpkg) · `dev-ui` (`MAKINE_UI_ONLY=ON`) · `debug` · `release-mingw` (ZIP, MSIX) · `release` (MSVC, needs `Qt6_DIR` to an MSVC kit) · `release-static` (needs a static Qt kit) · `core` (core library + tests, `build/core`). The MinGW vcpkg presets run in classic mode (`VCPKG_MANIFEST_MODE=OFF`, triplet `x64-mingw-dynamic`; `release-static`: `x64-mingw-static`); `release` uses `x64-windows`.

Skills (switched on only here by `.claude/settings.local.json`): `/build` `/test` `/verify` `/format` `/lint` `/inspect` `/ui-check` `/security-scan` `/deps` `/makine-doctor` `/changelog` `/manifest-check` `/scan-refs`; Qt API via the `qt-*` skills. Agents: `makine-core-dev`, `makine-ui-dev`, `makine-qa` (read-only). The `post-edit-check.sh` hook checks QML/C++/CMake edits, then git `pre-commit` and `pre-push` run the build and integrity checks.

## Conventions
- Core C++ `.hpp`/`.cpp` `snake_case`; UI C++ `.h`/`.cpp` lowercase; QML `PascalCase`. Classes `PascalCase`, functions and variables `camelCase`, constants `UPPER_SNAKE_CASE`, namespace `makine`. C++23, `#pragma once`, comments in English, native C++ over Qt for business logic.
- Commits: Conventional Commits `type(scope): description`, types `feat` `fix` `refactor` `build` `ci` `docs` `test` `chore`, scopes `core` `ui` `build` `ci` `docs`; the `commit-msg` hook enforces the type, not the scope, and hooks find the repo with `git rev-parse --show-toplevel` (worktree-safe).
- Build UI from the tokens and components in `docs/design.md` (no invented colours, font sizes, button styles or Segoe MDL2 glyphs), because the look is one Apple-style system; motion stays short and calm.
- Never commit secrets (`.env*`, `encryption_key.h`, `scripts/certs/**`, `*.pem` `*.pfx` `*.key` `*.p12`, `credentials.json`) or build artifacts (`.exe` `.dll` `.obj` `.lib`, `build/`), and nothing over 5 MB (use the CDN); the secret files are also blocked from read/write.
- No absolute paths in source; build output never goes to the Desktop.
- Makine the companion is closed source (private `MakineCeviri/Makine-Companion`): never add his engine, paint or window code here (`.gitignore` guards it); this repo only holds `CompanionService`, `MakineCorner.qml` and the sidebar dock.
- Telemetry is two channels (count → D1, Sentry `makineceviri/makine-launcher`), details in `docs/telemetry.md`.

## Where things moved to
- Layers, services, plugins, logging categories → `docs/ARCHITECTURE.md` (longer: `docs/developer-guide/architecture.md`, `docs/adr/`).
- Package catalog, recipes, patch contract, launcher news → `.claude/rules/catalog.md` (loads when services, core, scripts or assets are touched).
- MinGW / QML / Qt / Win32 / CI gotchas → `.claude/rules/gotchas.md` (loads when C++, QML, CMake or workflows are touched).
- Deferred features → `docs/known-issues.md`. Release status notes → `docs/status-history.md`.
- Brain, roles, data rules → the Makine parent file; operational notes (credentials layout, D1, push hangs, Sentry quota) are in auto-memory.
