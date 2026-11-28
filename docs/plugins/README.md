# Makine plugins (ABI 2)

A Makine plugin is a 64-bit Windows DLL plus a `manifest.json`, shipped as a
`.mkplugin` package. Makine never loads plugin code into the launcher: every
enabled plugin runs in its own `makine-plugin-host.exe`, so a crash or a hang
takes down only that plugin. Design and rationale: [ADR-0009](../adr/0009-plugin-system-v2.md).

```
manifest.json        what the launcher shows: name, capabilities, settings, actions
bin/my-plugin.dll    exports one function, makine_plugin_entry
...                  anything else the plugin needs (models, DLLs, data)
```

## Quick start

1. Start from [Makine-LauncherPlugin-Template](https://github.com/MakineCeviri/Makine-LauncherPlugin-Template).
   It carries copies of the SDK headers and of the two tools below (`tools/`).
2. Build: `cmake -B build -G Ninja && cmake --build build` → `build/package/`.
3. Run it without the launcher:
   `python tools/plugin_dev.py build/package --host <Makine folder>/makine-plugin-host.exe --invoke hello`
   (or set `MAKINE_PLUGIN_HOST`). `--invoke` and `--event` run in the order given.
4. Pack: `cmake --build build --target pack`, or `python tools/plugin_registry.py pack build/package`
   → `<id>-<version>.mkplugin`. `pack` applies the launcher's own manifest rules, so a
   package that packs also installs.
5. Try it in Makine: Ayarlar → Eklentiler → *Geliştirici modu* → *Dosyadan yükle*.

## Writing a plugin

Include `makine/plugin/sdk.hpp` (header-only, C++20; it includes the C ABI in
`makine/plugin/abi.h`). Copy both headers into your repository. The ABI only ever
grows at the end of its structs, and a launcher loads every plugin from
`MAKINE_PLUGIN_ABI_MIN_VERSION` (2) up to its own ABI, so a plugin built against
ABI 2 keeps working.

```cpp
#include <makine/plugin/sdk.hpp>

using makine::plugin::Result;

class HelloPlugin : public makine::plugin::Plugin {
public:
    MakineStatus initialize(std::string_view initJson) override
    {
        host().info("ready");
        return MAKINE_OK;
    }

    Result invoke(std::string_view method, std::string_view paramsJson) override
    {
        if (method == "hello") {
            host().call("ui.notify", R"({"title":"Merhaba","message":"Eklenti çalışıyor"})");
            return Result::ok(R"({"message":"Selam verildi"})");
        }
        return Result::notFound(method);
    }
};

MAKINE_PLUGIN(HelloPlugin)
```

Payloads are UTF-8 JSON text. The SDK only writes JSON (`jsonString`); to read
`init` and params use a JSON library — [nlohmann/json](https://github.com/nlohmann/json)
(MIT, header-only) is what the template and the official plugins use.
`Result::ok(json)` answers with a result, `Result::error(status, message)` with a
failure the user sees.

### Rules the host enforces or relies on

| Rule | Why |
|------|-----|
| `initialize`, `invoke`, `on_event`, `shutdown` run on one host thread, one at a time | No locking needed between them. Long work belongs on your own thread. |
| `host()` functions are thread-safe; `call` blocks until the launcher answers | Calls that wait for the user (`overlay.pickRegion`, `games.requestAttach`) can take seconds; make them from your worker thread. |
| Do no work in `DllMain` or `makine_plugin_entry` | Start in `initialize`; stop threads in `shutdown` (3 s budget, then the host is killed). |
| `stdout` goes nowhere; `stderr` lines appear in the plugin log | `stdout` carries the protocol; the host points it at `NUL` before loading you. |
| Paths in JSON are UTF-8: convert with `MultiByteToWideChar(CP_UTF8, …)` and use wide APIs | `dataDir` sits under the Windows user profile (`C:\Users\Şükrü\…`). The host's manifest sets the process code page to UTF-8, so narrow `fopen`/`ifstream`/`LoadLibraryA` take UTF-8 too — but only on Windows 10 1903 and later. That does not save a library that widens a `char*` path byte by byte (RapidOcrOnnx does): pass it a path relative to a working directory you set, and don't count on 8.3 short names, which are off on many volumes. |
| Screen coordinates are physical pixels of the virtual desktop | The host is per-monitor DPI aware, like the launcher: `overlay.*` rectangles match DXGI Desktop Duplication and `BitBlt` on the screen DC, unscaled. The first frame after `DuplicateOutput` is all zeros (`LastPresentTime` 0); wait for the next one. |
| A failed `initialize` reports the last `host().error(...)` line | Log why before returning a failure status; the user sees that line, otherwise only "plugin initialize failed". |
| DLL search: your folder, the launcher folder, System32 — never `PATH` or the current directory | Link the C++ runtime statically (MinGW: `-static -static-libgcc -static-libstdc++`), or ship the runtime DLLs in your folder. Otherwise you get the launcher's copy, whatever version it is. |
| Exceptions must not cross the ABI | `sdk.hpp` catches them and returns `MAKINE_E_FAILED`. |

Timeouts: `initialize` 15 s, `invoke` 30 s (actions 120 s). Three crashes within five
minutes stop the plugin until the user restarts it.

## manifest.json

```json
{
  "schema": 2,
  "id": "org.example.hello",
  "name": "Merhaba",
  "version": "1.0.0",
  "description": "Örnek eklenti",
  "publisher": "Örnek Geliştirici",
  "license": "MIT",
  "homepage": "https://github.com/example/hello",
  "abi": 2,
  "minLauncher": "0.2.0",
  "entry": "bin/hello.dll",
  "capabilities": [
    { "id": "network", "reason": "Çeviri servisine metin gönderir." }
  ],
  "contributes": {
    "settings": [
      { "key": "provider", "type": "select", "label": "Çeviri servisi",
        "options": [ { "value": "deepl", "label": "DeepL" }, "google" ], "default": "deepl" },
      { "key": "apiKey", "type": "secret", "label": "API anahtarı" }
    ],
    "actions": [
      { "id": "hello", "label": "Selam ver", "description": "Bir bildirim gösterir" }
    ],
    "events": [ "game.started", "settings.changed" ]
  }
}
```

| Field | Rule |
|-------|------|
| `schema` | `2` |
| `id` | reverse-DNS, lowercase (`org.example.hello`); also the install folder name |
| `version`, `minLauncher` | semver (`1.2.0`, `0.2.0-beta`); `minLauncher: "0.2.0"` accepts Makine `0.2.0-beta`, since every Makine release carries that tag |
| `abi` | `2` |
| `entry` | the DLL, relative to the package root; no `..` |
| `publisher` | required |
| `capabilities` | each `{id, reason}`; the Turkish `reason` is shown when the user installs |
| `contributes.settings` | rendered by Makine; values reach the plugin in `init.settings` and `settings.*` |
| `contributes.actions` | buttons on the plugin page; pressing one calls `invoke(method)` (`method` defaults to `id`) |
| `contributes.events` | the events the plugin receives |

**Capabilities.** A verified plugin (bundled with Makine, or installed from the
signed registry) runs with every capability its manifest declares, with no
question: installing it from the catalogue shows them only as information, and
a capability an update adds is granted the same way (`pluginupdate.h`). A plugin
installed from a file (developer mode, *Doğrulanmamış*) does not run until the
user has agreed to every capability it declares; an update that adds one asks
again. Native code cannot be sandboxed by a manifest: the guarantee is review
plus the signed registry. Where
the launcher is in the path, it enforces them — host methods below check them.

| id | Meaning | Enforced by Makine |
|----|---------|--------------------|
| `network` | talks to the internet | consent only |
| `screen-capture` | reads screen pixels | consent only |
| `overlay` | draws over the game through the launcher overlay | `overlay.*` |
| `game-files-read` | reads game folders | `games.list` |
| `game-files-write` | changes game files | consent only |
| `process-inject` | attaches to a running game | `games.requestAttach` |

**Setting types.** `toggle` (bool), `select` (`options`: strings or `{value,label}`),
`text`, `secret` (stored with Windows DPAPI, never shown again, no `default`),
`number` (`min`, `max`), `path` (`mode`: `folder` or `file`). Every type takes
`label`, optional `description` and `default`.

## Host API (`host().call(method, params)`)

| Method | Params → result | Needs |
|--------|-----------------|-------|
| `settings.get` | `{key}` → value | |
| `settings.all` | → `{key: value}` (secrets decrypted) | |
| `settings.set` | `{key, value}` → `true`; no `settings.changed` back to you | |
| `ui.notify` | `{title, message, kind: info\|success\|warning\|error}` | |
| `ui.setStatus` | `{text}`: one line under the plugin's name | |
| `games.running` | → `{gameId, name}` or `null` | |
| `games.list` | → `[{id, name, engine, installPath}]` | `game-files-read` |
| `games.requestAttach` | `{gameId}` → `{allowed, gameId, name, installPath}` | `process-inject` |
| `overlay.pickRegion` | → `{x, y, width, height}`; `MAKINE_E_DENIED` if cancelled | `overlay` |
| `overlay.show` | `{text, sourceText?, x?, y?, width?, height?}` | `overlay` |
| `overlay.hide` | | `overlay` |

`ui.*` and `overlay.show/hide` also work fire-and-forget through
`host().emitEvent(method, params)`, which suits frequent overlay updates.

`games.requestAttach` refuses games with a detected anti-cheat, whatever the user
says, and otherwise asks the user once per game (or remembers their "always").

## Events (`onEvent`)

| Event | Payload |
|-------|---------|
| `game.started` | `{gameId, name}` |
| `game.stopped` | `{gameId}` |
| `translation.installed` | `{gameId}` |
| `translation.uninstalled` | `{gameId}` |
| `settings.changed` | `{key, value}`, when the user changes a setting |

`init` JSON passed to `initialize`: `pluginId`, `version`, `launcherVersion`, `abi`,
`locale`, `dataDir` (persistent, survives updates), `pluginDir`, `settings`.

## Bundled plugins and the plugin screen contract (2026-11, Makine Live)

Additions for plugins that ship inside the launcher package. All of them are
optional JSON fields or new method names: **the ABI stays 2**, an older plugin
never sees them and an older launcher answers the new methods with
`E_UNSUPPORTED`.

**Bundled plugins.** `<launcher dir>/plugins/<id>/` (read-only under MSIX) holds
plugins that come with the launcher; Makine Live (`org.makineceviri.live`) is one.
- A bundled plugin counts as verified, its capabilities as granted, and it is
  enabled on first run. The user can still disable it; that choice is kept.
- Of the bundled copy and the copy in the user plugins folder
  (`%LOCALAPPDATA%\MakineCeviri\Makine-Launcher\plugins\<id>`), the higher
  version runs; the same version runs the bundled copy, and so does a user copy
  whose manifest is broken (`plugininstaller::resolve`). A registry update
  newer than the bundled copy is installed to the user folder and wins; a
  launcher update that ships a newer bundled copy wins over an older user copy
  (left on disk, unused). Uninstalling the user copy falls back to the bundled one.
  A bundled plugin itself cannot be uninstalled, only disabled.
- `init` gains `bundled: true`. `dataDir` is still the per-user folder: never
  write into `pluginDir`.
- The host is started after the main window is shown, never on the startup path.
  Heavy work (OCR runtime, models) loads on first use, not in `initialize`.
- Remote off-switch: `assets/launcher.json` → `"plugins": {"<id>": {"enabled": false,
  "message": "…"}}` stops the plugin and shows the message instead of its screen,
  without a release. Absent or unreadable = no change.

**Host API additions**

| Method | Params → result | Needs |
|--------|-----------------|-------|
| `ui.openUrl` | `{url}` → `true`; only `https://makineceviri.org/…` and `https://discord.com/…` open, anything else is `E_DENIED` | |
| `ui.state` | `{…any JSON object…}`: replaces the plugin's screen state (fire-and-forget via `emitEvent` is the normal use) | |
| `overlay.pickRegion` | optional `{within: {x, y, width, height}}`: the selection is clamped to that rectangle (a console window's video area) | `overlay` |
| `overlay.show` | optional `style` object (below), optional `lines: [{text, sourceText?}]` instead of `text` for a multi-line subtitle | `overlay` |
| `overlay.show` `frame` | optional `{x, y, width, height}` (physical): the area (a console's video) that `bottom`/`top`, `widthPct` and the text scale refer to instead of the screen. In console mode the overlay stays visible to capture (the source is read with PrintWindow), excluded only in PC mode unless `showOnStream` | `overlay` |
| `overlay.setMovable` | `{on}`: the player may drag the subtitle (not click-through while on); each new place comes back as the event `overlay.moved {x, y, width, height}` (physical pixels) and is kept; `on:false` answers `{x, y}`, the box centre as a fraction of its screen (keep it as `style.boxX/boxY`, which places the box there) | `overlay` |
| `overlay.prompt` | `{id, text, title?, actions: [{id, label, key?}] (≤ 3), near?: {x, y, width, height}}`: a small question in the top-left corner of `near`'s screen (physical px; else the primary screen), over the game. It takes clicks but never the focus; `key` is only a label for a global key the plugin itself listens to. A click answers with the event `overlay.promptAnswered {id, action}` and closes it. One prompt at a time per launcher (`MAKINE_E_BUSY` if another plugin's is up); a new call from the same plugin replaces it | `overlay` |
| `overlay.promptHide` | `{id?}`: closes the plugin's prompt (only that one, if `id` is given). It also goes when the plugin stops | `overlay` |
| `telemetry.capture` | `{reason, level?: info\|warning\|error, message?, tags?}` → `true` when it went to Sentry. `reason` (`[a-z0-9_.-]`, ≤ 48) is the issue's fingerprint and gate key; `message` ≤ 300 chars, paths redacted; `tags` only `mode` `game` `source_app` `output` `phase` `component`. The launcher adds `plugin`, `plugin_version`, `plugin.reason`. | plugins Makine ships |
| `telemetry.breadcrumb` | `{message, level?}`: context for the next event (≤ 200 chars) | plugins Makine ships |
| `telemetry.logs` | `{lines: [{level, body, ts?} or "text"], attributes?: {log_request, mode, game, source_app}}` → `true` once Sentry Logs took them (answered after the upload; `false`: reports off, cap reached, Sentry refused — fall back to your own channel). Newest 8,000 lines / 2 MB, each ≤ 2,000 chars, paths redacted, 3 sends a session | plugins Makine ships |
| `telemetry.transaction` | `{name, op, start_us, end_us, spans?: [{op, description?, start_us, end_us}], tags?}` (µs since the epoch; names and ops are `[a-z0-9_.-]` tokens, ≤ 8 spans, ≤ 10 min) → `true` when sent; 20 a session | plugins Makine ships |

**Telemetry** goes through the launcher's own Sentry: the user's "Çökme ve Hata
Raporlarını Gönder" setting, the gate (one event per plugin and reason per install
per day, 10 per session for all plugins) and path redaction all apply. A plugin that
has its own usage-report switch checks it before calling. Never put OCR'd or game
text in `message`; the reason code carries the meaning. A host that exits
unexpectedly is reported by the launcher (`plugin.reason:host_exit`, once per crash
window, and `host_gave_up` when it stops restarting). Third-party plugins get
`E_DENIED`. Why: `docs/telemetry.md` "Eklentiler".

The subtitle is drawn by `components/SubtitleBlock.qml` (the overlay and the Live
page share it). One direction, readability first (Fable, 2026-11-24): an ink band
(`#0f1012`) hugging the text, Inter Display SemiBold, black outline, soft shadow.
Presets: `band` (default: band 0.9, white, 1 px outline) · `contrast` (band 0.9,
subtitle yellow `#f2c230`, 2 px) · `classic` (no band, 2 px outline + shadow) ·
`minimal` (no band, 2 px outline). Below band 0.5 the outline is never under
2 px (thicker outlines are eight offset copies; Qt's own is 1 px). Defaults:
`sizePx` 28 at 1080p, scaled with the screen's height; `maxLines` 2 (a longer
line widens its band up to 90 % of the screen, text never shrinks); `widthPct`
62; `position` `region` once a region is known (centred on it, over the original
line). A line whose `kind` (per line, or the call's own `kind`) is set and is not
`verified` carries a thin yellow strip: a machine translation awaiting approval.
Motion: 160 ms fade and 6 px rise in, 200 ms out, 120 ms crossfade and band
resize between lines; none with animations off. The overlay window is
click-through, never takes focus, and is excluded from screen capture
(`WDA_EXCLUDEFROMCAPTURE`, `PluginManager::keepOutOfCapture`, also the region
picker): a plugin reading the screen does not read its own subtitles, and
neither do OBS, Discord streams or screenshots, unless `showOnStream` is true
(Windows before 10 2004: no exclusion). `game.started` and `games.running` carry
optional `pid` and `exe` of the running game. A running game outside the catalogue (an installed game the library knows without a translation, or the fullscreen D3D/Vulkan process in front, never a browser, chat app or Makine itself) is reported too, with `gameId` `exe:<exe>` and `catalog: false`; the catalogue game wins when both run.

`overlay.show.style` (every key optional; the launcher falls back to its defaults):
`preset` (`classic` · `contrast` · `band` · `minimal`), `font` (a family name: Windows' own
fonts, the launcher's, or one the player added under Görünüm › Yazı tipi, which
`overlayfonts.h` keeps in `<AppLocalData>/fonts`; never a path), `fontWeight` (100–900,
default 600), `sizePx`, `maxLines`,
`textColor`, `bandColor`, `bandOpacity` (0–1), `outlinePx`, `shadow` (bool),
`widthPct` (of the region or screen), `marginPx`, `position` (`bottom` · `top` ·
`region`), `showSource` (bool), `showOnStream` (bool), `boxX`/`boxY` (0–1, the box centre on the screen; wins over `position`),
`animIn` (`fade` default · `slide` · `pop` · `none`: how the band appears; it fades out
unless `none`), `animChange` (`fade` default: a new line fades in while the old one is
gone at once · `none`). A line never crossfades over the previous one, and the band
forgets its last line once hidden.

**Launcher → plugin.** QML calls `PluginManager.invoke(id, method, params)` →
`invoke(method, paramsJson)` in the plugin; the answer arrives as the
`invokeFinished(id, method, ok, result)` signal. A plugin with a screen of its
own (`contributes.screen: {"title": "Makine Live", "icon": "<Icons token>"}` in
its manifest) gets a sidebar entry; the screen renders the latest `ui.state`
through `PluginManager.pluginState(id)` and `pluginStateChanged(id)`.

Launcher side, as built (2026-11): no host starts at launch. A host starts on
first use (the screen's first `invoke`, an action) or on an event the plugin
declared; a bundled plugin only on `game.started`, and only when its stored
`autoStart` setting (a `toggle` in `contributes.settings`, written with
`settings.set`) is true. Once up it stays up until exit or disable. `invoke` from a screen has the actions' 120 s
timeout (a call may wait for the user); the screen opens a link the plugin put in
its state (`login.url`) through `PluginManager.openUrl`, under the same allow-list
as `ui.openUrl` (exact host, https, no port or user info); the state is cleared
when the plugin stops. `overlay.pickRegion.within` is in physical pixels like
every rectangle; a selection outside it answers the whole rectangle. The off-switch
is persisted: a launcher.json that was read and has no entry (or not
`"enabled": false`) for an id turns it back on, a file that could not be read keeps
the last known switch. The sidebar entry stays while a plugin is switched off
remotely (its page shows the message) and goes when the user disables it.

## Status codes

`MAKINE_OK` 0 · `E_FAILED` 1 · `E_INVALID_ARGUMENT` 2 · `E_NOT_FOUND` 3 ·
`E_DENIED` 4 · `E_UNSUPPORTED` 5 · `E_BUSY` 6 · `E_TIMEOUT` 7.

## Publishing

Official plugins are listed in the signed registry
`https://cdn.makineceviri.org/assets/plugins/index.json` (+ `index.json.sig`).
Makine refuses an index whose Ed25519 signature does not verify, and a package
whose SHA-256 differs from the index.

1. Open a PR to [Makine-LauncherPlugins](https://github.com/MakineCeviri/Makine-LauncherPlugins)
   with your repository and release tag.
2. A maintainer reviews the code, builds it, then:
   ```
   python scripts/plugin_registry.py pack <package dir>
   wrangler r2 object put makineai-translations/data/plugins/<id>/<version>.mkplugin --file <id>-<version>.mkplugin --remote
   python scripts/plugin_registry.py add <id>-<version>.mkplugin --index <Assets>/assets/plugins/index.json
   python scripts/plugin_registry.py sign --index <Assets>/assets/plugins/index.json
   ```
   and pushes Makine-Launcher-Assets, whose workflow syncs `assets/` to R2.
   The signing key lives outside every repository (`MAKINE_PLUGIN_SIGNING_KEY`).

Installing from the catalogue needs no developer mode and asks nothing.

**Automatic updates.** The registry is fetched 2 s after the first frame and
every 6 hours. A verified plugin whose registry entry is newer, has a supported
ABI and a `minLauncher` this launcher meets is downloaded in the background and
checked exactly like a manual update (index signature, package size and SHA-256,
manifest id and version). It is put in place at once when its host is not
running; a running host is restarted only once it has been idle on two checks
30 s apart: no game running, it does not own the visible overlay or overlay
prompt, no attach/region request or call waits on it, and its last `ui.state`
has neither `running` nor `busy` true (set one of those while the plugin works
for the player). The player sees a "güncellendi" notice. A version that fails to
start is rolled back and never auto-installed again (`plugins/<id>/failedVersion`);
a download or install that fails is not retried in that session. Plugins installed
from a file are not auto-updated (their catalogue "Güncelle" still works).

Anything else installs only from a file, in developer mode, marked *Doğrulanmamış*.

## Wire protocol (for reference)

Launcher ↔ host over the host's stdin/stdout: `uint32` little-endian length +
UTF-8 JSON-RPC 2.0. Launcher → host: `initialize {init}`, `invoke {method, params}`,
`shutdown`, notification `event {event, payload}`. Host → launcher: `call {method,
params}`, notifications `log {level, message}` and `emit {event, payload}`.
Implementations: `tools/plugin-host/plugin_host.cpp`, `qml/src/services/pluginprocess.cpp`.
