# AGENTS.md

This file provides guidance to coding agents working with code in this repository.

## What This Is

PlotJuggler official plugin collection — 12 plugins (CSV, Parquet, ULog, MCAP, JSON, Protobuf, ROS, DataTamer, ZMQ, MQTT, Foxglove Bridge, PJ Bridge) ported to a new SDK. These are **mechanical translations** of the original PlotJuggler plugins, not rewrites.

**Before doing any work, read `porting_guide.md` in its entirety.** It defines the porting philosophy, mandatory workflow, and known pitfalls. The porting gap analysis is tracked in `PORTING_PLAN.md`.

**Exception — `toolbox_anomaly_detector` + `tools/anomaly_runner` (Task F) are NEW, not ports.** They have no PJ3 equivalent, so the porting guide/plan don't apply to them. Engineers author Luau anomaly-detection rules that emit plot markers; the same rule can run two ways:

- **GUI plugin** (`toolbox_anomaly_detector/`): a **host-driven, Luau-FREE** toolbox. It submits the rule to the PlotJuggler host via the unified SDK service **`pj.data_processors.v1`** (`kind="markers"`), and the HOST runs it (and re-runs it as data changes) and publishes the markers; the live preview is host-driven too (an ephemeral generator read back through the object store). So the plugin carries **no script engine** — it links only `core/anomaly_helpers` (the Luau-free builtins + JSON report/rule helpers).
- **Headless CLI** (`tools/anomaly_runner/`): a **standalone** analyzer that runs the rule **in-process** via its own engine (`core/anomaly_core`, which adds `runAnomalyScript` on the **shared Luau engine `pj_scripting_core`** — the same engine PlotJuggler uses for filters; `bandPower` FFT via kissfft lives there). CSV/MCAP in → JSON report + exit code out, for CI.

Both share the **same Lua rule syntax** and emit the **same `PlotMarkers`**, and the GUI host and the CLI run the rule through the **same `runMarkerScript`** core, so a rule authored in the GUI produces identical markers in CI ("GUI == headless") — only *who invokes the engine* differs (the host vs. the standalone runner; the GUI plugin itself runs nothing). The two-layer split (`anomaly_helpers` Luau-free + `anomaly_core` engine) is what lets the GUI plugin stay engine-free. The runner can deliver the report to webhook/email/command sinks (`--notify`, via libcurl; `tools/anomaly_runner/notify.{hpp,cpp}`), and `tools/anomaly_runner/deploy/watch.sh` screens every uploaded MCAP automatically. See `toolbox_anomaly_detector/README.md` (covers BOTH GUI and headless usage). Build: `./build.sh toolbox_anomaly_detector` and `./build.sh tools/anomaly_runner`, then copy the artifacts into `build/all/Release/bin/`.

## Build Commands

### Standalone (requires Conan 2.x)

```bash
conan install . --output-folder=build --build=missing
cmake -B build -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake
cmake --build build
```

### As subdirectory of plotjuggler_sdk

```bash
cd "${PLOTJUGGLER_SDK_DIR:?set it to your plotjuggler_sdk checkout}"
./build.sh          # RelWithDebInfo
./build.sh --debug  # Debug + ASAN
```

### Run Tests

```bash
ctest --test-dir build                  # all tests
ctest --test-dir build -R csv_parser    # single test by name
```

Tests exist for: csv, json, protobuf, data_tamer, ros, ulog.

### Sanitizer lanes

```bash
PJ_SANITIZE=tsan scripts/ensure_core.sh   # instrumented SDK, always built from source
./build.sh --tsan                         # instrumented plugins; builds and RUNS the tests
PJ_SANITIZE=asan scripts/ensure_core.sh
./build.sh --asan                         # instrumented plugin .so files; tests are not built
```

- **Compiler.** Both lanes compile with Clang `PJ_SANITIZER_CLANG_VERSION` (default `22`).
  - Install `clang-22`, `libclang-rt-22-dev` and `llvm-22` from apt.llvm.org.
  - This is the compiler PlotJuggler 4's instrumented lanes use; its container builds this repo exactly this way.
  - A `CC`/`CXX` you set yourself is kept.
  - The SDK and the plugins must agree, because code instrumented for one compiler's sanitizer runtime cannot load into a process running another's. `scripts/sanitizer_compiler.sh` makes both scripts pick the same one.
- **Conan cache.** Use a separate `CONAN_HOME` per lane: sanitizer flags do not enter Conan's `package_id`.

### Smoke Test with pj_proto_app

```bash
./build/pj_proto_app/pj_proto_app \
  --plugin-dir ./build/pj_ported_plugins/bin/ \
  --load /path/to/file.csv \
  --plot 3 --screenshot /tmp/test.png
```

All plugin `.so` files build into `build/pj_ported_plugins/bin/`.

## Code Style

- C++20, Google-based clang-format (2-space indent, 120 col limit, `InsertBraces: true`)
- Pre-commit hooks enforce clang-format and standard checks
- Compiler warnings: `-Wall -Wextra -Werror -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-qual -Wconversion -Woverloaded-virtual -Wpedantic`
- **Comments, docs and READMEs stay essential.** Write only what reading the code does not tell you: the
  reason for a non-obvious choice, invariants, threading/lifetime/ABI constraints, units, workarounds for
  external bugs, and consequences that are hard to foresee. Do not restate the code. Never record history
  ("previously", "changed to", "fixed in #123", dates, migration notes): that belongs in git and in the
  `CHANGELOG.md`. If a past problem still constrains the code, state the constraint in the present tense.

## Architecture

### Plugin Types

Each plugin is a shared library (`.so`) loaded at runtime:

- **DataSource plugins** — file importers (`FileSourceBase`) or streaming sources (`StreamSourceBase`)
- **MessageParser plugins** — decode raw bytes into named fields (`MessageParserPluginBase`)
- **Widget plugins** — dockable Qt widgets (`WidgetPluginBase`, `PJ_WIDGET_PLUGIN`), the one family that links Qt (`widget_basic/`); a non-widget plugin may link it only by explicit opt-in (below). Every other plugin is gated Qt-free: `pj_harden_plugin_exports` runs `cmake/CheckElfPluginExports.cmake` with `FORBID_QT=ON` on Linux, which fails on any `libQt6*` DT_NEEDED unless `REQUIRED_EXPORTS` contains `PJ_get_widget_vtable` or `ALLOW_QT` is passed. Widgets build against the official Qt matching the host's major.minor (`QT_ROOT_DIR`, see `widget_basic/CMakeLists.txt`), not Conan; the repo-root `QT_VERSION` file pins that Qt for CMake and CI; the aggregate build skips them unless `-DPJ_BUILD_WIDGETS=ON`; CI is `ci-widgets.yml` (Ubuntu 22.04 and windows-2022 only).
  - **The one `ALLOW_QT` opt-in: `data_stream_can`** (a DataSource on QtSerialBus) finds Qt with `pj_find_host_qt` (`cmake/PjHostQt.cmake`, shared with `widget_basic`). The host has no SerialBus, so its single-plugin Release build stages `<build>/dist/` (plugin + Qt6SerialBus/SerialPort + `canbus/` backends + notices and LGPL/GPL texts, RUNPATH `$ORIGIN`), which `release_tools.py` packages as-is; the aggregate build never stages. Same build rules and CI lane as the widgets (`ci-widgets.yml`; the Qt-free lanes skip any `ALLOW_QT` plugin); release legs install Qt via `QT_LINKED_PLUGINS` in `scripts/release_tools.py`.

Export macros: `PJ_DATA_SOURCE_PLUGIN(Class, manifest_json)`, `PJ_MESSAGE_PARSER_PLUGIN(Class, manifest_json)`, `PJ_DIALOG_PLUGIN(DialogClass, manifest_json)` (two-arg form requires plotjuggler_sdk >= 0.18.0 on MSVC).

### Dual-mode CMake

The top-level CMakeLists.txt supports two modes:
1. **Subdirectory mode** — when `TARGET plotjuggler_sdk::plugin_sdk` already exists (built inside the plotjuggler_sdk repo, which provides the namespaced alias)
2. **Standalone mode** — `find_package(plotjuggler_sdk CONFIG REQUIRED)` against the Conan package from the shared PlotJuggler JFrog remote; all other deps via Conan

Plugin CMakeLists.txt files link `plotjuggler_sdk::plugin_sdk` (plugin .so) and `plotjuggler_sdk::plugin_host` (test executables) — same target names work in both modes.

The core version is **not** pinned in CMake — `find_package` resolves whatever Conan installed. The requirement is pinned in **one** place: the top-level `SDK_VERSION` file (an exact version, e.g. `0.6.0`), which the root `conanfile.py` and every plugin's `conanfile.py` read live. When no prebuilt Conan package is available, `scripts/ensure_core.sh` clones the matching `v<version>` tag and builds it with `conan create`. Retarget with `python3 scripts/bump_core_version.py 0.6.1`; `python3 scripts/bump_core_version.py --check` guards against stray literal pins in recipes. To develop against an UNRELEASED SDK, `./build.sh --sdk-local[=path]` (default path: the sibling `~/ws_plotjuggler/plotjuggler_sdk` checkout) registers the local working tree in the Conan cache, rebuilding it on every run so a changed tree is never stale — every plugin recipe resolves unchanged. The tree's own `VERSION` must equal the pinned `SDK_VERSION` (the SDK recipe versions itself from its VERSION file); a mismatch is refused rather than silently building a package the pin would not resolve. Loud banner, not reproducible, refused in CI; never use it for release artifacts.

**Repository & package rename (core `v0.6.0`):** the SDK was renamed `plotjuggler_core` → [`plotjuggler_sdk`](https://github.com/PlotJuggler/plotjuggler_sdk) — GitHub repo, Conan package, and CMake identity all move together. Recipes require `plotjuggler_sdk/<version>`; CMake uses `find_package(plotjuggler_sdk)` and links `plotjuggler_sdk::base|plugin_sdk|plugin_host`. The upstream SDK recipe (`name`, `cmake_file_name`, `cmake_target_name`) and the JFrog package are renamed on the SDK side; this repo only consumes the new name.

### Plugin SDK Compatibility — Required PR Review

`SDK_VERSION` selects the SDK used to **build** every plugin. Each plugin's
`manifest.json` must separately declare `min_sdk_required`: the oldest **host SDK
contract** that the plugin requires. These values are independent. Official SDK
pins and minimums name released SDKs: `X.Y.Z`, or a development pre-release
`X.Y.Z-dev.N` when it is the only release with a surface the build needs (the pin
must then be that exact version, since Conan ranges skip pre-releases). Precedence
is semver's: `X.Y.Z-dev.N` < `X.Y.Z`, so a host built from `0.38.0-dev.1` rejects a
plugin requiring `0.38.0`. `min_plotjuggler_version` is a separate
application-version requirement.

**Documentation-only changes** (`CLAUDE.md`, `*.md` docs, READMEs, CHANGELOG wording) are committed and pushed
straight to `main` right away, with no PR, once `pre-commit` passes on them.

**Before opening or updating a PR:**

- Every plugin carries a `CHANGELOG.md`. Entries describe user-visible behavior (Added/Changed/Fixed), not refactors.
  Which of three cases applies depends only on what the maintainer asked for:
  - **Case A: a change, no release requested.** Append the bullets under `## Upcoming` at the top of that plugin's
    `CHANGELOG.md` (create the section if missing). Do **not** change `manifest.json` `version`.
  - **Case B: a release requested, no new change.** Set `manifest.json` `version` to the next version, rename
    `## Upcoming` to `## [X.Y.Z] - YYYY-MM-DD` with that same version, and commit both together (see Release Process).
  - **Case C: a change and a release requested.** Add the bullets as in Case A, then do what Case B says: bump
    `manifest.json` `version`, and make the changelog heading `## [X.Y.Z] - YYYY-MM-DD` with that same version.
    If the section is already `## Upcoming`, rename it; do not leave a separate `## Upcoming` above it.
  The changelog heading and `manifest.json` `version` must always match. The `version` changes only in Case B or C.
- Preserve each existing `min_sdk_required` unless the change introduces a real
  requirement for newer host functionality. A global SDK bump, rebuild, refactor,
  or newer SDK helper that adds no host requirement does **not** justify raising
  it. Optional services with a working fallback do not raise it either.
- If newer host functionality becomes mandatory, raise only the affected plugins'
  minimums to the version that introduced that requirement. Check consumers when
  changing shared `common/` code. In the PR description, identify the requirement,
  affected plugins, and old/new minimums; otherwise state that minimums are unchanged.
- New plugins must declare an explicit minimum based on the host functionality
  they require. Do not automatically copy the current build SDK version.
- Run `python3 scripts/bump_core_version.py --check` and
  `python3 -m unittest discover -s scripts/tests`. These validate declarations;
  they do not infer feature use or prove compatibility with older hosts.
- `python3 scripts/check_sdk_feature_floors.py` ENFORCES the floors (CI runs it
  per PR; `release_extension.py` refuses to tag on failure): it scans each
  plugin's source closure (plugin dir + reachable `common/` libraries) for
  host-contract surfaces (tail slots, services — static-library SDK helpers
  never constrain a floor) against the SDK's surface table and fails when a
  matched surface is newer than `min_sdk_required`. The contract:

  - The floor must cover every matched NON-negotiated surface — a hard
    protocol surface above the floor always fails; raise the floor.
  - When any matched (necessarily negotiated) surface exceeds the floor, the
    manifest must declare the degraded range:

    ```json
    "suggested_sdk_version": "0.32.0",
    "floor_test": "McapDatasetMetadata.ImportSucceedsAgainstFloorLevelHost"
    ```

    `suggested_sdk_version` is the full-feature floor — validated to be
    EXACTLY the max introducing release over every matched surface — so hosts
    can point users at the release where the whole feature set is live.
    `floor_test` names the ONE gtest (existing in the plugin's `tests/`,
    comment-stripped search) proving the plugin functions against a
    floor-level host with its degradations active. Both fields are forbidden
    when nothing exceeds the floor (they would repeat `min_sdk_required`).
    When a degraded surface becomes essential, raise the floor and drop the
    fields in the same change. A `floor_test` proves the DEGRADED PATH at the
    finest testable granularity — helper-level is acceptable when the full
    entry point needs a live host, with a test comment stating the routing
    fact.

  Scope boundary: the checker sees only runtime host-contract surfaces.
  Compile-time SDK library APIs (`parseIso8601Utc`, `sliderToWindow`, ...) are
  invisible to it, so "no surfaces matched" or an over-declared-floor WARNING
  is never sufficient justification to lower `min_sdk_required` —
  toolbox_mosaico and data_load_mp4 (both 0.31.0 for compile-time reasons) are
  the canonical examples, correct as declared. The table ships with the SDK
  (`share/plotjuggler_sdk/feature_floors.json`, >= 0.33.0). The check takes it
  from `--sdk-floors`, from `PJ_SDK_ROOT` (an installed `share/plotjuggler_sdk/`
  dir or an SDK checkout), or from the pinned `SDK_VERSION`'s `export_source`
  in the Conan cache when present. `scripts/vendor/feature_floor_check.py` is
  the copy used on runners without an SDK (`release_tools.py`'s release build
  legs and the `submit-to-registry` job) and is byte-compared against the
  SDK's copy on every check that resolves a table — refresh it on every SDK
  bump.

**One-time baseline:** all plugins existing at this policy's introduction were
assigned `min_sdk_required: "0.28.0"`, with build SDK `0.28.0`, by explicit user
decision. This is a conservative support baseline, not a claim that every plugin
uses 0.28 features. Do not repeat this blanket increase on future SDK bumps.
The same initialization sets `min_plotjuggler_version: "4.0.0"` for these plugins
in preparation for PlotJuggler 4; this application baseline remains independent
of SDK version changes.

### Dialog System

Plugins with UI subclass `PJ::DialogPluginTyped` and use real `.ui` files (Qt Creator-editable). CMake's `pj_embed_ui()` compiles `.ui` XML into a `constexpr char[]` header — **no Qt dependency at build time**. The `QDialogButtonBox` must be named `"buttonBox"` for the DialogEngine to wire accept/reject signals.

### Data Write API

- `ValueRef` is a variant — push native types (int64, float, bool, string_view), never cast to double
- `NamedFieldValue.name` is `std::string` (owned) — safe to build via concatenation
- Timestamps are absolute nanoseconds (`int64_t`)
- `writeHost().appendRecord(topic, ts, fields)` for direct ingest
- Columns auto-create on first non-null value; pre-registration optional but recommended when schema is known

### Key Dependencies

| Source | Packages |
|--------|----------|
| Conan (JFrog), source fallback via `scripts/ensure_core.sh` | plotjuggler_sdk (`plotjuggler_sdk::plugin_sdk`, `::plugin_host`) |
| Conan (ConanCenter, then JFrog for the binaries ConanCenter lacks) | nlohmann_json, mcap, arrow/parquet, paho-mqtt-cpp, cppzmq, protobuf, zstd, date, asio, pocketfft, lua, sol2, libsodium, gtest, libcurl (`anomaly_runner` webhook/email notifications) |
| Vendored recipe (`recipes/`, exported by `scripts/export_recipes.sh`) | ixwebsocket 13.0.0 (ConanCenter stops at 12.0.0) |
| Conan (JFrog) | pj_scripting_core (the shared Luau marker engine; carries Luau + kissfft) — linked by the Marker Editor toolbox + `anomaly_runner` |
| CPM | ulog_cpp, rosx_introspection, data_tamer (plugin-private deps only) |
| Optional | Qt 6 (WebSockets, Network) — only for foxglove_bridge and pj_bridge |

## Release Process

Each plugin's `manifest.json` `version` field is the single source of truth for its release
version. Releases are **not** created manually on GitHub — pushing a tag creates them automatically.

- **Cut a release:** `python3 scripts/release_extension.py <source_dir|extension_id> [--bump patch|minor|major | --version X.Y.Z] [--submit-to-registry]`.
  It reads/updates `manifest.json`, commits the bump (`chore(<dir>): bump version to X.Y.Z`),
  creates an **annotated** tag `<source_dir>/vX.Y.Z` whose message is JSON metadata
  (`{"extension_id", "version", "auto_submit_to_registry"}`), and pushes the tag. **It does not push
  the branch commit.** Prepare the manifest version and turn the `## Upcoming` changelog section into
  `## [X.Y.Z] - YYYY-MM-DD`, commit and push them to the target branch first (a PR), then invoke
  the script without `--bump` / `--version` to tag that published commit. Release only a plugin
  the maintainer asked to release. Otherwise the in-tree manifest can silently drift behind the already
  released version. Always confirm the bump commit is on the target branch, not just the tag.
- **What pushing the tag does:** any tag matching `*/v*` triggers `.github/workflows/build-release.yml`,
  which resolves the specific plugin from the tag name (`scripts/release_tools.py resolve-build-scope`),
  builds+tests just that plugin across linux/macos/windows (x86_64 + arm), verifies the built
  artifact's version against the tag (`verify-version-consistency`), packages a zip + sha256, and
  uploads them via `softprops/action-gh-release@v2` — **this step is what creates the GitHub Release**;
  there is no separate manual release-creation step.
- **Recover a missing platform:** dispatch `build-release.yml` on the current `main` with
  `release_tag=<source_dir>/vX.Y.Z` and one canonical `platform` (for example `windows-arm64`).
  It checks out the original tag, builds only that platform, and refuses to replace an existing
  ZIP or checksum. Use this when runner/toolchain infrastructure needs repairing without changing
  released source. An empty `release_tag` retains the build-only cache-warming behavior.
- **Registry submission:** if the tag's annotation has `"auto_submit_to_registry": true`, a follow-up
  `submit-to-registry` job runs `scripts/submit_to_registry.py` to open a PR against the extension
  registry with the built artifact's checksums. The registry keeps several versions per extension:
  the script appends the release and prunes the versions no host would pick any more (rule in
  [`scripts/README.md`](scripts/README.md#stage-3-registry-submission-submit_to_registrypy)).
  Submitting a version the registry already holds may only add platforms to it.
- **Version format:** must be SemVer 2.0.0 (`SEMVER_REGEX` in `scripts/release_tools.py`, the grammar
  the host and the registry validator enforce) — a two-part string like `"1.0"` or a leading zero
  like `"1.02.0"` fails manifest validation and `release_extension.py` will refuse to tag it.
- **Force-recreating a tag** (`--force`) invalidates existing registry checksums and breaks
  installations pinned to the old artifact — treat as a last resort, not a routine fix.

## Porting Rules (Summary)

- Every code path in the original must have a corresponding code path in the port
- Do not optimize, simplify, or "improve" the original's behavior
- If the SDK lacks a capability, extend it or ask — never silently drop features
- Before claiming done, produce a feature audit table (see porting_guide.md §0)
