# Changelog — toolbox_mosaico

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `toolbox_mosaico/`.

## [1.4.0] - 2026-12-09

### Fixed
- Connecting to Mosaico servers 0.7.0 and later failed with "no available action for string `version`", leaving the sequence list empty. The plugin now works with Mosaico 0.6, 0.7 and 0.8 or later (mosaico-cpp-sdk v0.2.0); 0.8 moved every request and reply from JSON to protobuf.

## [1.3.2] - 2026-11-26

### Fixed
- A TLS certificate path with non-ASCII characters (Cyrillic, Chinese, accents) is no longer refused with "TLS certificate path contains invalid characters". On Windows the connection itself still needs a certificate path with ASCII characters only.

## [1.3.1] - 2026-11-09

### Changed
- Updated the bundled Apache Arrow from 23.0.1 to 26.0.1, picking up upstream bug and security fixes.

## [1.3.0] - 2026-09-06

### Added
- Source-record capture wiring: descriptor attach + truthful ingest completion, enabling host-side caching and offline layout restore (SDK 0.30 `completeIngest`).
- Trust, credential, and presentation handling for server origins (origin allowlisting, credential-shaped key rejection, host:port presentation).
### Fixed
- Compatibility with Mosaico servers >= 0.6.0: query filters now send the renamed `name` identity key (a stale `locator` key silently matched nothing), and session metadata accepts the new `locator` identity (old `uuid` still recognized).
- Time-slider overflow on sequences longer than ~107 days (`span * position` int64 overflow), via the SDK's overflow-safe `sliderToWindow`.
### Changed
- `min_sdk_required` raised to 0.31.0 (uses `pj_source`, `time_format`, and `slider_window` SDK surfaces).
