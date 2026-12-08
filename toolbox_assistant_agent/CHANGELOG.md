# Changelog — toolbox_assistant_agent

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `toolbox_assistant_agent/`.

## [0.5.4] - 2026-12-08

### Fixed
- On Windows, the assistant works for a user whose profile folder name has characters outside the system code page
  (for example Cyrillic or CJK on a Western-language system). Its working folder used to resolve to a path that does
  not exist.

## [0.5.3] - 2026-11-24

### Changed
- A notice at the top of the panel, and the start of the plugin's description, suggest using PlotJuggler from
  Claude Code or Codex through its MCP server instead
  ([plotjuggler-agent](https://github.com/PlotJuggler/plotjuggler-agent#install)). The notice takes the theme's
  warning colour where PlotJuggler styles `pjStatus` labels, and is bold default text elsewhere.

## [0.5.2] - 2026-11-19

### Changed
- Version bump with no user-visible change.

## [0.5.1] - 2026-11-13

### Fixed
- Stop now also stops what the assistant left running in PlotJuggler (a file
  import, an evaluation, a stream it started): the panel gives its MCP endpoint
  back, so PlotJuggler stops that work, and takes a new one on the next
  message. Before, Stop only ended the agent CLI.

## [0.5.0] - 2026-11-08

### Changed
- The assistant's tools now run in PlotJuggler itself: the panel connects
  its agent CLI to PlotJuggler's own MCP server, on an endpoint private to
  the panel, instead of serving the tools from the plugin. What the tools can
  do now follows your PlotJuggler version.
- Requires PlotJuggler 4.2 or newer (host SDK 0.40.0): an older PlotJuggler
  cannot load this release. On a PlotJuggler that meets that but does not
  provide the assistant's MCP endpoint, or whose MCP server cannot start, the
  panel still opens and each message ends with a note saying why.

## [0.4.0] - 2026-10-26

### Added
- The assistant now answers questions about PlotJuggler itself ("how do I
  show an image?", "how do I use MQTT?") from what this PlotJuggler offers:
  its built-in features, the plugins loaded, installed but disabled, or
  available in the Extensions Marketplace, and its known limitations. It
  names the feature and where to start it, says when a plugin has to be
  installed or enabled first, and no longer sends you to another tool for
  something PlotJuggler can do. The list comes from PlotJuggler itself when it
  provides one (SDK 0.39.0 and later); otherwise the assistant uses a short
  reference for PlotJuggler 4.1 that it carries itself.

### Fixed
- When a message failed before any answer (the CLI not logged in, for
  example), the next message went out without the list of loaded data, so
  the model never saw it. The retry now carries it again.

## [0.3.0] - 2026-10-05

### Added
- New tool `scene_view`: opens 3D/2D scene views of the assistant's own,
  marked with the assistant ownership badge, like `plot_tab`'s tabs — the same
  create/attach/detach/focus/close/list shape, over the scene tabs of
  `pj.plot_tabs.v1` (`plot_tab list` shows plot tabs only, `scene_view list`
  scene tabs only). The
  user's own scene docks are unreachable from it. Every action answers with
  the view as the host holds it, so a topic that did not land shows as
  missing rather than being reported as attached.
- New tool `create_derived_object`: installs a live on-demand computation over
  object topics (point clouds, scene entities…), or pins one instant of it as
  a kept finding with `pin_at_s`. Either way the call evaluates the installed
  node once itself and returns the first bundle, so the model sees what it
  made instead of taking "created" on faith. Live is the default; the result
  says which it made (`live: true`, or `pinned_at_s`). Requires SDK 0.38.0
  (`create_data_processor_v2`/`submit_evaluation`/`poll_evaluation`/
  `release_evaluation`).
- `evaluate` gains an OBJECT path, selected when an input is an object topic
  or `at_s`/`window` is given: a Luau chunk (`body`) reads
  `inputs["<topic>"]` and returns a table of the declared, typed `outputs`,
  evaluated at one display-seconds instant or over a span via the same
  `pj.data_processors.v1` on-demand evaluation surface. The scalar path
  (series in, statistics out) is unchanged. Objects come back only as
  summaries — counts, bounds, frames — never as bytes.
- `list_topics`, `describe_topic` and `report_status` now see object topics
  (point clouds, scene entities, images…) on a host with catalog snapshot v2
  (SDK 0.38.0): type, entry count, time range and dataset, tagged
  `"kind":"object"` alongside scalar topics tagged `"kind":"scalar"`.
  `describe_topic` on an object topic returns its field table (walked from
  the SDK's builtin field-table registry) and the operations a script may
  call on it (`count()` on image annotations among them). Marker topics are excluded — they are drawn, not read. On a
  host that predates catalog snapshot v2, the tools fall back to the scalar
  listing and say so explicitly rather than under-reporting silently.
- The catalog digest handed to the model at the top of every turn gains one
  line per object topic under its dataset. `report_status` gains
  `object_topics` and `derived_object_topics` counts.
- Objects never reach the model as bytes: only their metadata, field
  shape and callable operations are exposed.

- The panel declares the manifest badge "AI": a host shows it next to the objects the assistant
  creates.
- The assistant reports its own pinned findings, their bytes and the readiness of the processors,
  and advertises the media and annotation scripting operations a script may call.

### Changed
- The `budget_ms` and `budget_evaluations` of `evaluate` are no longer capped by the plugin: it asks
  for the requested value and the host applies its own limits.
- Tool count: 12 -> 14 (`create_derived_object`, `scene_view`).
- Pending object evaluations yield between GUI ticks instead of blocking the panel, and their
  handles are released on completion, failure, cancellation, timeout and close.

### Fixed
- The crop and pin examples handed to the model use the positional coordinate arrays the Luau
  binder accepts.
- `create_derived_object` evaluated the node it had just installed with a language on the request,
  which the host rejects for an installed node (its stored recipe is used), so the first bundle was
  always reported as unavailable. The evaluation now carries only the id, kind and time. If that
  evaluation fails and the host reports the node in the `error` state, the node is removed and the
  tool fails with the host's detail, so the model corrects the script instead of being told it was
  created.

### Requires
- `create_derived_object`, the object path of `evaluate`, and `scene_view`
  need a host with SDK >= 0.38.0. On an older host they degrade to a clean
  "not exposed" the model relays instead of guessing; every other tool keeps
  working at the plugin's own floor, SDK 0.34.0.

## [0.2.1] - 2026-10-05

### Fixed
- With Codex 0.158 or later, every past conversation was titled
  "# AGENTS.md instructions" and its transcript opened with that block: Codex
  sends the user's global `AGENTS.md` as the first message. The drawer and the
  transcript now skip it, like the other messages Codex injects.

## [0.2.0] - 2026-09-21

### Added
- Windows support: both backends spawn the native `claude.exe`/`codex.exe`
  CLI directly (kernel32 only, no shell). An npm-installed `.cmd`/`.ps1`
  launcher is never run — the CLI-not-found message names it and points at
  the native installer instead.

### Fixed
- The past-conversations drawer came back empty whenever the CLI's working
  directory contained `_`, a space, or other punctuation the old slug rule
  did not account for (it only turned `/` and `.` into `-`); the drawer now
  matches Claude Code's own mapping (every non-alphanumeric character, and
  every multi-byte character, becomes exactly one `-`).
- The drawer and the Codex session store now resolve the home directory via
  `USERPROFILE` as well as `HOME`, needed on Windows where `HOME` is not
  always set.
- Codex config values (`model_instructions_file`, the MCP URL and bearer
  token env var name) are now TOML-escaped — a Windows path such as
  `C:\Users\x` was previously read by Codex's own TOML parser as escape
  sequences instead of a literal backslash.

## [0.1.0] - 2026-09-17

### Added
- First release: a chat panel (Toolbox → Assistant Agent) that drives the
  `claude` or `codex` CLI the user already has installed and signed in, over
  a loopback MCP server the plugin starts itself. No API key is stored.
- Twelve tools: `list_topics`, `describe_topic`, `read_series`, `evaluate`,
  `create_derived_series`, `create_markers`, `remove_markers`, `list_created`,
  `remove_derived_series`, `report_status`, `playback`, `plot_tab`.
- A past-conversations drawer backed by the CLI's own session store (resume,
  new chat, delete).
- Requires a host with SDK 0.34.0 or newer — the first PlotJuggler 4 builds
  carrying plugin-owned plot tabs, playback control and history-exempt
  derived series/markers.
- Linux and macOS only at runtime; the Windows build compiles, but the CLI
  backends are POSIX-only.
