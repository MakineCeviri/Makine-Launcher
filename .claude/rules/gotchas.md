---
paths:
  - "**/*.cpp"
  - "**/*.h"
  - "**/*.hpp"
  - "**/*.qml"
  - "**/CMakeLists.txt"
  - ".github/workflows/**"
  - "scripts/package_pipeline.py"
---

# Known gotchas

Moved out of `CLAUDE.md` so they load only when code is touched. Qt/MinGW setup: `~/.claude/rules/qt-mingw.md`.

| Area | Issue | Rule |
|------|-------|------|
| MinGW 13.1 | `<regex>` is broken | Use `find()`, `starts_with()`, `ends_with()` |
| MinGW 13.1 | `<set>` / `<map>` not implicit | Always `#include` explicitly |
| MinGW 13.1 | spdlog ADL collision | Fully qualified `spdlog::info()` |
| MinGW 13.1 | Forward decls in `#ifdef` | Place at file top level (AUTOMOC) |
| QML | `Theme.background` | Does not exist — use `Theme.bgPrimary` |
| QML | `ApplicationWindow.visible` | Defaults to `false` — keep `visible: true` |
| QML | `Behavior on` a readonly property | Runtime crash — use a non-readonly property |
| QML | `component X:` | Don't shadow shared component names |
| QML | `clip: true` in scrollables | Required for Flickable, ListView, ScrollView |
| QML | `Connections.target` changed from its own handler | Use-after-free in delegates (Qt 6.11, NATIVE-74) — keep `target` fixed, gate with `enabled` |
| QML | A `Shape` on `Shape.CurveRenderer` (Qt 6.11) | Draws nothing after the window is minimized or hidden and shown again, until its path changes — `main.cpp` `reviveCurveShapes` flips every such Shape's renderer on restore; keep new curve Shapes under the window's content item |
| QML | A parent's `visible` bound to its children's `visible` | Reading `visible` gives the effective value: once the parent hides, the children read hidden and it never shows again — derive it from the data (`HomePage.qml` `heroRow`) |
| QML | `QV4_MM_AGGRESSIVE_GC` is a V4 debug switch (a full GC on every JS allocation) | Never set it: up to 0.1.5 `main.cpp` did, and every JS-heavy binding ran 100–300× slower (2 s freezes) |
| vcpkg | Manifest mode | Classic mode only (`VCPKG_MANIFEST_MODE=OFF`), triplet `x64-mingw-dynamic` |
| Qt | Every `*.lnk` is read as a shell shortcut | A game data file named `.lnk` (Nioh) "does not exist", has size 0, `QDir::Files` skips it — use `rawfile.h` for game/package files |
| MinGW libstdc++ | Paths past MAX_PATH | File I/O needs the `\\?\` form (long paths are off by default; `mkpkformat.h` `io_path`); `fs::remove_all` never returns on such a tree, and directory iterators list entries that are not there below a `\\?\` root — delete with Qt, or walk with `FindFirstFileW` (`crash_recovery.cpp`) |
| Qt | `emit` is a macro | A C struct field or function named `emit` in a header Qt code includes breaks the build (`abi.h` uses `emit_event`) |
| msvcrt | `stderr` on a pipe is fully buffered | A helper process that can be `TerminateProcess`ed loses its last lines — `setvbuf(stderr, nullptr, _IONBF, 0)` (plugin host) |
| Plugin host | DLL search is plugin folder → host folder → System32 | Plugins link the C++ runtime statically or ship it; `PATH` is never searched. The host manifest makes the code page UTF-8 and the process per-monitor DPI aware (coordinates are physical pixels) |
| Packaging | Python `tarfile` defaults to PAX | ustar name holds an ASCII stand-in that 0.1.5 reads — `package_pipeline.py` writes USTAR (GNU fallback) |
| Sentry | Reads DWARF, not the COFF symbol table | A release `.sym` without `-g` symbolicates every frame of ours to `qml_register_types_MakineLauncher` (0.1.5); `qml/CMakeLists.txt` adds `-g1` in Release — check with `addr2line -f -e Makine-Launcher.exe.sym <addr>` |
| C++ | `std::filesystem::relative` / `weakly_canonical` in a loop | Each call canonicalises its paths on disk: 5.7 s for a 5,460-file package (Elden Ring), 13 s+ on players' PCs, on the UI thread — use `lexically_relative` on paths an iterator gave you, canonicalise a root once |
| Win32 | `HeapCompact` over `GetProcessHeaps()` | Never: other modules own those heaps and can destroy one mid-call (0.1.5 startup fatals 3C/1V) |
| CI | Git Bash puts Git's `ucrt64\bin` before MinGW 13.1 on `PATH` | A test run from a bash step loads Git's `libstdc++-6.dll`; the spdlog-linked suites fail to bind an import and hang silently on a loader dialog — run `ctest` from `pwsh` (`ci.yml`), or put `mingw1310_64/bin` first |
| Win32 | A job object assigned after `QProcess::start` | Misses what a `.bat` `start`s in its first milliseconds — create the child inside the job (`PROC_THREAD_ATTRIBUTE_JOB_LIST` via `setCreateProcessArgumentsModifier`, `runProcess`). Read `JOBOBJECT_BASIC_PROCESS_ID_LIST` from a flat buffer: indexing its `ProcessIdList[1]` past 0 is UB and GCC -O2 drops the loop |
