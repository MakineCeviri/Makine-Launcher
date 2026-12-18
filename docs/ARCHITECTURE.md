# Makine-Launcher — architecture notes

Moved out of `CLAUDE.md` (2026-12-18). The longer guide is `docs/developer-guide/architecture.md`; decisions are in `docs/adr/`.

## Architecture

Three layers, top to bottom:

- **QML UI** — `qml/qml/` `screens/` · `components/` · `dialogs/` · `controllers/` · `theme/`. PascalCase `.qml`, pure declarative UI, no JS logic. Apple structure in 0.1.5's tone (sidebar shell, lit near-black page `AppBackground`, every section on a `Card` container with a lit top edge, `EdgeFade`/`TopDissolve` instead of hard cuts, `Theme`/`Dimensions`/`Icons` tokens, `AppButton`/`ListSection`/`ListRow`/`SegmentedControl`…): [`docs/design.md`](docs/design.md) — build new UI from it.
- **C++ service layer** — `qml/src/services/` bridges Core ↔ UI (`GameService`, `CoreBridge`, `InstallFlow`, `BackupMgr`, `BatchOps`, `PackageCatalog`, `TranslationState`, `TranslationDownloader`, `ManifestSync`, `UpdateService`, `SteamDetails`, `RenderGov`, `CompanionService`).
- **Makine, the companion** — closed source, in the private repo `MakineCeviri/Makine-Companion` (proprietary, not AGPL). Clone it next to this repo: CMake finds `../Makine-Companion`, links its `makine_companion` library and defines `MAKINE_HAS_COMPANION`; without it the launcher builds without him (`Companion.available` false, his settings hidden) and a `MAKINE_RELEASE_VERIFIED` build stops. This repo holds only his side of the launcher: `CompanionService` (talks to his one header, `makine/companion.h`), `screens/home/MakineCorner.qml`, `Sidebar.qml` `companionDock`. Never add his engine, paint or window code here; his design and pitfalls are in that repo's `docs/companion.md`.
- **C++ core library** — `core/include/makine/` + `core/src/`: package catalog, crash-recovery journal, file integrity, path checks, error types, logging macros, plugin ABI (`plugin/abi.h` + header-only `sdk.hpp`). Game detection, VDF parsing and patching live in the service layer.
- **Plugins** (ADR-0009, guide `docs/plugins/README.md`) — each enabled plugin runs out of process in `makine-plugin-host.exe` (`tools/plugin-host/`, Qt-free, static); launcher side `PluginManager` + `plugin{process,manifest,registry,installer}`; signed CDN registry; `scripts/plugin_registry.py` (pack/sign) and `plugin_dev.py` (run a plugin without the launcher). In every build since 2026-11; "Dosyadan yükle" stays behind developer mode. **Makine Live** (`org.makineceviri.live`) ships bundled: CMake stages `MAKINE_LIVE_PLUGIN_DIR` (default `../Launcher-Plugins/Makine-LauncherPlugin-Live/build/package`) into `<exe>/plugins/<id>/`, a `MAKINE_RELEASE_VERIFIED` build stops without it; its page is `screens/live/MakineLiveScreen.qml` (sidebar under Kütüphanem), its remote off-switch `plugins` in `assets/launcher.json`. No host starts at launch: a plugin's host starts on first use (its page, an action) or a declared event; a bundled one only on `game.started` with its stored `autoStart` true (`pluginwake.h`). The registry is fetched 2 s after the first frame and every 6 h; registry and bundled plugins are verified (no consent, capabilities an update adds included) and auto-update when their host is idle (`pluginupdate.h`); of a bundled and a user copy the higher version runs, the same version runs the bundled one.

External: `cdn.makineceviri.org` (Cloudflare R2) and local game files (Steam, GOG, …).


Other top-level dirs: `tests/` · `docs/` (ADRs in `docs/adr/`) · `infra/` (Docker, Caddy) · `scripts/` · `third_party/` (vendored xdelta3 decoder, Apache-2.0 — provenance in its README) · `build/` (gitignored: `dev/`, `debug/`, `release/`).

## Logging

| Layer | System | Usage |
|-------|--------|-------|
| Core | spdlog via `MAKINE_LOG_*` macros | `core/include/makine/logging.hpp` |
| UI | `QLoggingCategory` | `qCDebug(lcXxx)` / `qCWarning(lcXxx)` |

UI categories: `makine.app` · `.game` · `.bridge` · `.package` · `.download` · `.batch` · `.backup` · `.process` · `.integrity` · `.manifest` · `.journal` · `.steam` · `.update` · `.updater` · `.security` · `.render` · `.plugin` · `.companion` (debug: frame stats every 10 s). Toggle with `QT_LOGGING_RULES="makine.*=true"` / `QT_LOGGING_RULES="makine.game=false"`.

