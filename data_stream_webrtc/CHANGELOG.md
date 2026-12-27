# Changelog — data_stream_webrtc

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `data_stream_webrtc/`.

## [1.0.6] - 2026-12-08

### Changed
- Requires PlotJuggler 4.2.0 or newer (earlier hosts keep 1.0.5).
- Built with libdatachannel 0.24.8, picking up upstream bug fixes.

### Fixed
- Built with IXWebSocket 13.0.0. PlotJuggler could crash when two HTTPS requests of this plugin closed at the same
  time, and TLS 1.3 reads and closing a connection are more robust.

## [1.0.5] - 2026-11-24

### Fixed
- The connection status message reads in the dark theme: it was magenta (2.5:1 on the dark dialog). It is now bold
  text in the theme's text colour, the same for an error and for the number of paths found.

## [1.0.4] - 2026-11-19

### Changed
- The dialog's footer and buttons are drawn by PlotJuggler's dialog host, and the plugin's own button margins are removed. Settings and behaviour are unchanged.

## [1.0.3] - 2026-11-09

### Changed
- Updated the bundled IXWebSocket from 11.4.6 to 12.0.0, picking up upstream bug and security fixes.

## [1.0.2] - 2026-11-05

### Changed
- Maintenance release with no intended user-facing behavior changes.

## [1.0.1] - 2026-08-04
