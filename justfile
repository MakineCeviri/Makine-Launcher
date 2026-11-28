# MakineLauncher Build System
# Usage: just <recipe>
# Install just: cargo install just (or winget install just)
#
# Presets (CMakePresets.json):
#   dev            = MinGW + vcpkg, Release, Core + UI + tests (daily development)
#   dev-ui         = MinGW, UI only, no vcpkg
#   debug          = MinGW + vcpkg, Debug, Core + UI
#   release-mingw  = MinGW + vcpkg, distribution build (release-zip*, msix)
#   core           = MinGW + vcpkg, core library + its tests only

# Load .env for build-time variables (MAKINE_SENTRY_DSN, etc.)
set dotenv-load

# Default recipe - show help
default:
    @just --list

# ============================================================================
# SETUP
# ============================================================================

# Install vcpkg dependencies (MinGW)
setup:
    @echo "Installing vcpkg dependencies (MinGW)..."
    vcpkg install openssl:x64-mingw-dynamic nlohmann-json:x64-mingw-dynamic zstd:x64-mingw-dynamic spdlog:x64-mingw-dynamic

# Install vcpkg dependencies with tests
setup-tests: setup
    @echo "Installing test dependencies..."
    vcpkg install gtest:x64-mingw-dynamic

# ============================================================================
# CORE LIBRARY (vcpkg, Release)
# ============================================================================

# Build core library
core:
    cmake --preset core
    cmake --build --preset core

# ============================================================================
# QML APPLICATION
# ============================================================================

# Build full app (Core + UI, MinGW, Release)
dev:
    cmake --preset dev
    cmake --build --preset dev

# Build UI-only (fast, no vcpkg deps)
dev-ui:
    cmake --preset dev-ui
    cmake --build --preset dev-ui

# Build full app debug (Core + UI, MinGW, Debug)
debug:
    cmake --preset debug
    cmake --build --preset debug

# Build full release - super-build (Core + QML in single pipeline)
release:
    cmake --preset release
    cmake --build --preset release

# ============================================================================
# TESTING
# ============================================================================

# Run every suite: core units, UI services, integration (the dev preset builds them all)
test: dev
    ctest --preset dev-tests --output-on-failure

# Run the core library tests only
test-core: core
    ctest --preset core-tests

# Run tests with verbose output
test-verbose: dev
    ctest --preset dev-tests --verbose

# ============================================================================
# ALL BUILDS
# ============================================================================

# Build everything (core + UI)
all: dev

# Build full release (super-build handles both core + qml)
all-release: release

# ============================================================================
# CLEANING
# ============================================================================

# Clean all build directories
clean:
    @echo "Cleaning build directories..."
    powershell -Command "Remove-Item -Recurse -Force -ErrorAction SilentlyContinue build, qml/build"

# Clean and rebuild
rebuild: clean all

# ============================================================================
# STATIC BUILD (Single EXE — no DLLs)
# ============================================================================

# Build static Qt from source (one-time setup, ~1-2 hours)
# Prerequisite: Install "Qt 6.10.1 > Sources" via Qt Online Installer
setup-static-qt:
    powershell -ExecutionPolicy Bypass -File scripts/build_static_qt.ps1

# Build single-file static EXE (no Qt/MinGW DLLs needed)
release-static:
    cmake --preset release-static
    cmake --build --preset release-static

# Distribution build against the installed Qt kit (dynamic). Use this when no
# Qt static kit is present — release-static needs one compiled from source.
# makine_live_plugin stages the Live package the ZIP and MSIX take: without it the
# copy left from an earlier build ships (0.3.1's first MSIX carried Live 0.4.0).
release-mingw:
    cmake --preset release-mingw
    cmake --build --preset release-mingw --target MakineLauncher makine-elevate makine-plugin-host makine_live_plugin

# Run static release build
run-static: release-static
    ./build/release-static/Makine-Launcher.exe

# ============================================================================
# TRANSLATION PACKAGE PUBLISHING
# ============================================================================

# Publish a single translation package (compress + encrypt + upload + manifest)
publish app-id:
    python scripts/deploy.py --app-id {{app-id}}

# Publish all translation packages
publish-all:
    python scripts/deploy.py

# Preview publish (no changes made)
publish-dry app-id:
    python scripts/deploy.py --app-id {{app-id}} --dry-run

# ============================================================================
# SENTRY / TELEMETRY
# ============================================================================

# Configure Sentry GitHub integration + alert rules, then read the result back
sentry-setup:
    python scripts/sentry_setup.py

# Preview Sentry setup (no changes)
sentry-setup-dry:
    python scripts/sentry_setup.py --dry-run

# Ranked triage: what fails most, which handler is most demanded, regressions
triage:
    python scripts/sentry_triage.py

# Which failure signals never reach Sentry (non-zero exit on a gap)
telemetry-coverage:
    python scripts/telemetry_coverage.py --strict

# Send events through the real paths (failure, QML script error, UI hang) and
# prove each arrived, paths redacted
telemetry-selftest:
    python scripts/telemetry_selftest.py --qml --hang

# Everything that can go silently wrong with telemetry, in one command:
# uncovered signals, alert rules that notify nobody, resolved-but-active issues.
# Run after any change that touches reporting — "it builds" proves nothing here.
telemetry-check:
    python scripts/telemetry_coverage.py --strict
    python scripts/telemetry_selftest.py --qml --hang
    python scripts/sentry_triage.py --fail-on-dead-alert

# Is either channel blind right now? Sentry dropping events to quota, or the
# counting endpoint gone quiet. Runs daily in CI (telemetry-watchdog.yml);
# kept out of telemetry-check because it reports the field, not the code.
telemetry-watch:
    python scripts/telemetry_watchdog.py

# installNotes vs. what the package actually writes. Far Cry 6 told users to
# pick a Turkish entry the game does not have; the note was prose nobody could
# check. --deep decrypts every package (~3 GB) and reads the real file list.
notes-audit:
    python scripts/catalog_notes_audit.py

notes-audit-deep:
    python scripts/catalog_notes_audit.py --deep

# Planning sheet vs. what users can actually install. Catches the three states
# no one sees by eye: a cancelled patch still installable, a finished patch that
# was never published, a package nobody tracks. Pass the team sheet:
#   just catalog-check ~/Downloads/MakineAI_data.xlsx
catalog-check sheet:
    python scripts/catalog_reconcile.py --sheet "{{sheet}}"

# Validate the published catalog against what the launcher can actually run:
# extractor-mangled folder names, unimplemented step actions, steps whose
# required field is empty, installMethod given as a string, missing payloads.
# Every rule mirrors real launcher code and exists because a user hit it.
catalog-validate:
    python scripts/catalog_validate.py

# Does the published catalogue describe the objects that are really in R2, and
# does api/v2/games/<id> still carry what the launcher parses?
#
# Exists because neither was true for six months and nothing could see it: the
# 2026-03-13 repack (ZSTD_LEVEL 9 -> 19) left 197 of 201 manifest sizes wrong,
# and the D1 migration silently dropped variantType/variants for all 15 variant
# packages. Both were found by hand, months later, from user reports.
catalog-r2:
    python scripts/catalog_gate.py

# Same, plus the digests themselves — streams every package (~6.6 GB).
catalog-r2-deep:
    python scripts/catalog_gate.py --verify-hashes

# The release gate: recipe rules AND catalogue-vs-R2 consistency. Non-zero exit
# when a finding would break an install.
catalog-gate:
    python scripts/catalog_validate.py --strict
    python scripts/catalog_gate.py

# ============================================================================
# DEPLOYMENT
# ============================================================================

# Deploy QML app with Qt dependencies
deploy: release
    @echo "Deploying QML app..."
    powershell -Command "New-Item -ItemType Directory -Force -Path dist | Out-Null"
    powershell -Command "Copy-Item build/release/Makine-Launcher.exe dist/"
    windeployqt --qmldir qml/qml --release dist/Makine-Launcher.exe

# Create release archive (shared Qt build — includes DLLs)
package: deploy
    @echo "Creating release package..."
    powershell -Command "Compress-Archive -Path dist/* -DestinationPath Makine-Launcher-release.zip -Force"

# Create release archive (static build — single EXE)
package-static: release-static
    @echo "Creating static release package..."
    powershell -Command "New-Item -ItemType Directory -Force -Path dist-static | Out-Null"
    powershell -Command "Copy-Item build/release-static/Makine-Launcher.exe dist-static/"
    powershell -Command "Compress-Archive -Path dist-static/* -DestinationPath Makine-Launcher-static.zip -Force"
    @echo "Done: Makine-Launcher-static.zip (single EXE)"

# ============================================================================
# CODE SIGNING (Antivirus false-positive prevention)
# ============================================================================

# One-time: Create development code signing certificate (run as admin)
setup-cert:
    @echo "Creating MakineLauncher development code signing certificate..."
    powershell -ExecutionPolicy Bypass -File scripts/create_dev_cert.ps1

# Sign all built EXEs (auto-finds cert from scripts/certs/)
sign:
    @echo "Signing MakineLauncher executables..."
    powershell -ExecutionPolicy Bypass -File scripts/sign_exe.ps1

# Sign a specific file
sign-file path:
    powershell -ExecutionPolicy Bypass -File scripts/sign_exe.ps1 -Path "{{path}}"

# Build static + sign (release pipeline)
release-signed: release-static
    @echo "Signing release..."
    powershell -ExecutionPolicy Bypass -File scripts/sign_exe.ps1 -Path "build/release-static/Makine-Launcher.exe"
    @echo "Done: signed single EXE ready for distribution"

# ============================================================================
# RELEASE PUBLISHING (local — no CI; GitHub Actions removed 2026-05-19)
# ============================================================================

# Build + verify + checksum + versioned ZIP, fully local. Reproduces what
# the removed release.yml did, on this machine. Unsigned.
# Usage: just release-zip 0.1.0-beta
release-zip version: release-static
    @echo "Packaging release v{{version}} (unsigned)..."
    powershell -Command "$e='build/release-static/Makine-Launcher.exe'; if(!(Test-Path $e) -or (Get-Item $e).Length -eq 0){throw 'release-static EXE missing or 0 bytes'}; Write-Host ('EXE: '+[math]::Round((Get-Item $e).Length/1MB,1)+' MB')"
    powershell -Command "(Get-FileHash 'build/release-static/Makine-Launcher.exe' -Algorithm SHA256).Hash | Out-File 'build/release-static/SHA256SUMS.txt' -Encoding ascii"
    powershell -Command "Compress-Archive -Path 'build/release-static/Makine-Launcher.exe' -DestinationPath 'Makine-Launcher-v{{version}}-win64.zip' -Force"
    @echo "Done: Makine-Launcher-v{{version}}-win64.zip + SHA256SUMS.txt"
    @echo "Sign with `just release-zip-signed {{version}}` (owner, needs cert), then: gh release create v{{version}} Makine-Launcher-v{{version}}-win64.zip --title ... --notes ..."

# Build + SIGN + checksum + versioned ZIP (owner only — needs scripts/certs/).
# Usage: just release-zip-signed 0.1.0-beta
release-zip-signed version: release-signed
    @echo "Packaging SIGNED release v{{version}}..."
    powershell -Command "(Get-FileHash 'build/release-static/Makine-Launcher.exe' -Algorithm SHA256).Hash | Out-File 'build/release-static/SHA256SUMS.txt' -Encoding ascii"
    powershell -Command "Compress-Archive -Path 'build/release-static/Makine-Launcher.exe' -DestinationPath 'Makine-Launcher-v{{version}}-win64.zip' -Force"
    @echo "Signed release ready: Makine-Launcher-v{{version}}-win64.zip + SHA256SUMS.txt"

# Build + package the ZIP published on GitHub Releases. Dynamic Qt: the runtime
# DLLs travel inside the archive, so no static Qt kit is needed. Conventions and
# the publishing checklist live in docs/RELEASING.md. The test suites run
# first: the release preset builds none of them.
# Usage: just release-zip-dynamic 0.1.5-beta
release-zip-dynamic version: test release-mingw
    powershell -ExecutionPolicy Bypass -File scripts/make_release_zip.ps1 -Version "{{version}}"
    python scripts/upload_symbols.py --deploy-dir "dist/Makine-Launcher-v{{version}}-win64"

# Same, Authenticode-signed (owner only - needs scripts/certs/).
# Usage: just release-zip-dynamic-signed 0.1.5-beta
release-zip-dynamic-signed version: test release-mingw
    powershell -ExecutionPolicy Bypass -File scripts/make_release_zip.ps1 -Version "{{version}}" -Sign
    python scripts/upload_symbols.py --deploy-dir "dist/Makine-Launcher-v{{version}}-win64"

# Regenerate the MSIX tile/logo PNGs from qml/resources/images/logo.png
msix-assets:
    python scripts/gen_msix_assets.py

# Build the Microsoft Store MSIX (unsigned). identity/publisher come from
# Microsoft Partner Center > App identity (publisher == signing cert CN).
# Version is 4-part (Store requires the .0 revision).
# Usage: just msix 0.1.0.0 MakineCeviri.MakineLauncher "CN=ABCD1234-..."
msix version identity publisher: release-static
    powershell -ExecutionPolicy Bypass -File scripts/make_msix.ps1 -Version "{{version}}" -IdentityName "{{identity}}" -Publisher "{{publisher}}"
    @echo "Next (owner): signtool sign /fd SHA256 /f <cert.pfx> /p <pwd> dist/Makine-Launcher-v{{version}}.msix"

# Same MSIX from the dynamic build — windeployqt stages the Qt runtime into the
# package. Use when there is no Qt static kit (Store submissions are signed by
# Microsoft, so the package goes to Partner Center unsigned either way).
# Usage: just msix-dynamic 0.1.4.0 Makineeviri.MakineAI "CN=C980BC94-..."
msix-dynamic version identity publisher: release-mingw
    powershell -ExecutionPolicy Bypass -File scripts/make_msix.ps1 -Version "{{version}}" -IdentityName "{{identity}}" -Publisher "{{publisher}}" -ExePath "build/release-mingw/Makine-Launcher.exe" -QtBinDir "C:/Qt/6.11.1/mingw_64/bin"
    python scripts/upload_symbols.py --deploy-dir "packaging/msix/_stage"

# The launcher's update manifest (versions, notes, plan) into the Assets repo;
# pushing that repo's main publishes it to cdn.makineceviri.org/assets/launcher.json.
# store = what the Microsoft Store serves NOW (bump it only after Partner Center publishes).
# Usage: just launcher-json 0.2.3-beta 0.1.5-beta
launcher-json latest store:
    python scripts/launcher_json.py --latest "{{latest}}" --store "{{store}}" --out ../Makine-Launcher-Assets/assets/launcher.json

# ============================================================================
# PROFILING (Tracy)
# ============================================================================

# Build with Tracy profiler + PerfReporter instrumentation
profile:
    cmake --preset dev-profile
    cmake --build --preset dev-profile

# Run profiler build (connect with Tracy GUI)
run-profile:
    ./build/dev-profile/Makine-Launcher.exe

# Automated profile: build, run for N seconds, generate + show report
profile-auto duration="15":
    cmake --preset dev-profile
    cmake --build --preset dev-profile
    @echo "Running MakineLauncher for {{duration}} seconds..."
    ./build/dev-profile/Makine-Launcher.exe --profile-duration={{duration}}
    @echo ""
    python scripts/perf_report.py

# Tracy trace capture: build, capture trace, export CSV for analysis
profile-tracy duration="12":
    cmake --preset dev-profile
    cmake --build --preset dev-profile
    @echo "Starting Tracy capture + MakineLauncher ({{duration}}s)..."
    tracy-capture.exe -o build/trace.tracy -s {{duration}} &
    sleep 2 && ./build/dev-profile/Makine-Launcher.exe --profile-duration={{duration}}
    @echo ""
    @echo "=== Zone Statistics ==="
    tracy-csvexport.exe build/trace.tracy
    @echo ""
    @echo "Trace saved: build/trace.tracy"
    @echo "Open in Tracy GUI: tracy-profiler.exe"

# Show latest performance report (markdown formatted)
perf-report:
    python scripts/perf_report.py

# ============================================================================
# DEV RELEASES (auto-update distribution)
# ============================================================================

# Publish dev build to GitHub for auto-update (build + tag + release + upload EXE)
dev-release: dev
    python scripts/dev_release.py

# Publish dev build with release notes
dev-release-notes notes: dev
    python scripts/dev_release.py --notes "{{notes}}"

# Preview dev release (no changes)
dev-release-dry:
    python scripts/dev_release.py --dry-run

# ============================================================================
# DEVELOPMENT
# ============================================================================

# Run the app (dev)
run: dev
    ./build/dev/Makine-Launcher.exe

# Run the app (debug)
run-debug: debug
    ./qml/build/debug/Makine-Launcher.exe

# Run the app (release)
run-release: release
    ./build/release/Makine-Launcher.exe

# ============================================================================
# CODE QUALITY
# ============================================================================

# Format C++ code (requires clang-format)
format:
    @echo "Formatting C++ code..."
    powershell -Command "Get-ChildItem -Recurse -Include *.cpp,*.hpp,*.h -Path core,qml/src | ForEach-Object { clang-format -i $_.FullName; Write-Host ('  ' + $_.Name) }"
    @echo "Done."

# Check code format without modifying
check-format:
    @echo "Checking code format..."
    powershell -Command "Get-ChildItem -Recurse -Include *.cpp,*.hpp,*.h -Path core,qml/src | ForEach-Object { clang-format --dry-run --Werror $_.FullName }"

# Run clang-tidy static analysis
lint:
    @echo "Running clang-tidy analysis..."
    powershell -Command "Get-ChildItem -Recurse -Include *.cpp -Path core/src | ForEach-Object { Write-Host ('Analyzing: ' + $_.Name); clang-tidy -p build/dev $_.FullName 2>&1 | Select-String -Pattern 'warning:|error:' }"

# Run all quality checks
check: check-format lint
    @echo "All quality checks completed."

# ============================================================================
# UTILITIES
# ============================================================================

# Show project statistics
stats:
    @echo "=== MakineLauncher Project Statistics ==="
    @echo ""
    @echo "C++ Source Files:"
    powershell -Command "$cpp = Get-ChildItem -Recurse -Include *.cpp,*.hpp,*.h -Path core/src,core/include,qml/src; Write-Host ('  Files: ' + $cpp.Count); $lines = ($cpp | Get-Content | Measure-Object -Line).Lines; Write-Host ('  Lines: ' + $lines)"
    @echo ""
    @echo "QML Files:"
    powershell -Command "$qml = Get-ChildItem -Recurse -Include *.qml -Path qml; Write-Host ('  Files: ' + $qml.Count); $lines = ($qml | Get-Content | Measure-Object -Line).Lines; Write-Host ('  Lines: ' + $lines)"
    @echo ""
    @echo "Test Files:"
    powershell -Command "$tests = Get-ChildItem -Recurse -Include test_*.cpp,*_test.cpp -Path core/tests; Write-Host ('  Files: ' + $tests.Count); $lines = ($tests | Get-Content | Measure-Object -Line).Lines; Write-Host ('  Lines: ' + $lines)"
    @echo ""
    @echo "Documentation:"
    powershell -Command "$docs = Get-ChildItem -Recurse -Include *.md -Path docs; Write-Host ('  Files: ' + $docs.Count)"

# Show tool versions and system info
info:
    @echo "=== MakineLauncher Development Environment ==="
    @echo ""
    -cmake --version 2>NUL | powershell -Command "$input | Select-Object -First 1"
    -ninja --version 2>NUL
    -vcpkg version 2>NUL | powershell -Command "$input | Select-Object -First 1"
    -git --version
    -clang-format --version 2>NUL
    @echo ""

# Generate documentation (requires Doxygen)
docs:
    @echo "Generating documentation..."
    cd core && doxygen Doxyfile
    @echo "Documentation generated in core/docs/html/"

# Pre-push quality check
ci-check: check-format test
    @echo "All CI checks passed!"
