# Changelog — data_stream_pj_bridge

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `data_stream_pj_bridge/`.

## [1.2.2] - 2026-12-08

### Changed
- Requires PlotJuggler 4.2.0 or newer (earlier hosts keep 1.2.1).

### Fixed
- Built with IXWebSocket 13.0.0. PlotJuggler could crash when two `wss://` connections of this plugin closed at the same time
  (two instances, or a dialog attempt while another instance streams), and TLS 1.3 reads and closing a connection
  are more robust.

## [1.2.1] - 2026-11-25

### Fixed
- The 1.2.0 downloads were stale builds that PlotJuggler refuses to load (no `pj_plugin_abi_version` export). 1.2.1 ships the 1.2.0 changes below, built from their source.

## [1.2.0] - 2026-11-24

### Changed
- The dialog takes the server as one URL line (`ws://127.0.0.1:9090` by default) instead of address, port and transport fields. A bare host or `host:port` gets `ws://` and port 9090; a query token is dialed as typed; an invalid URL disables Connect and the status line says why. A URL with credentials (`user:password@`) or a fragment (`#`) is refused: neither PlotJuggler nor browsers send credentials, and WebSocket URLs cannot have a fragment. The configuration saves `url`; configurations with `address`/`port` still load, and a saved `url` with credentials or a fragment loads without them.
- The last connected URL is remembered, without its query, in PlotJuggler's settings store; it fills the line when no saved configuration names one (on first open, after a browser reload). The status line and connection messages, transport errors that quote the URL included, show it without credentials or query.
- Select All (Ctrl+A) and Deselect All (Ctrl+Shift+A) buttons; Select All follows the filter.
- `tf2_msgs/msg/TFMessage` topics are locked rows, shown selected with a tooltip and never hidden by the filter, and the saved selection never filters them out of the topics offered to PlotJuggler, which subscribes them. The saved selection holds only the topics the user picked.
- The topic table's columns are titled "Topic" and "Type" (were "Topic Name" and "DataType"), like the other streamers.
- The dialog opens at 800x600 and can be resized down to 600x450.
- The address line has a "URL:" label to its left (was "Server URL" above it), and Connect is a plug icon button on the same row, as in the Mosaico toolbox, instead of a text button: it is inert while an attempt is in flight, pressing it during a retry wait cancels, and while connected it disconnects. The status line below says which state it is in.

## [1.1.2] - 2026-11-19

### Changed
- The dialog's footer and buttons are drawn by PlotJuggler's dialog host, and the plugin's own button margins are removed. Settings and behaviour are unchanged.

## [1.1.1] - 2026-11-15

### Changed
- Updated the bundled IXWebSocket from 11.4.6 to 12.0.0, picking up upstream bug and security fixes.
- Pause and resume are sent to the bridge on the stream's next poll instead of from the calling thread.
- A server that speaks a newer protocol closes the connection at once (the stream still stops with an upgrade message).

### Fixed
- Pausing or resuming while the stream is running no longer races the stream's own thread.
- One malformed topic entry from the bridge no longer empties the dialog's whole topic list.
- A protocol version too large for a 32-bit integer is recognised as newer and reported in full, instead of being wrapped to a supported one.
- The transport indicator follows a URL edited from `ws://` to `wss://` (or back).
- A saved port outside 0–65535 is rejected instead of being silently wrapped (70000 became 4464).
- A connection that opens only after the 5 s deadline counts as timed out, even when it opened before PlotJuggler next checked; the dialog retries it.
- Browser build: a send the browser cannot queue now stops the stream with an error instead of losing the frame silently.

## [1.1.0] - 2026-10-18

### Added
- A `url` setting (`ws://` or `wss://`, path included, e.g. `wss://robot.local:8443/bridge`)
  that replaces address and port. Type the full URL into the dialog's address field.
- Runs in the browser build of PlotJuggler: the plugin's WebSocket transport has a
  browser backend next to the desktop one.
- The connection dialog shows its state under the address: connecting, retrying in N s
  with the last error, or connected.

### Changed
- The default port is 9090, the port the PlotJuggler bridge server listens on (was 9871).
  Saved configurations keep the port they name.
- Starting the stream no longer waits for the connection: it connects, discovers topics
  and streams in the background, so a slow or unreachable bridge never freezes PlotJuggler.
  A failed connection (5 s timeout) or a dropped connection stops the stream with an
  error naming the bridge URL.
- The dialog keeps retrying a refused, unanswered or dropped connection, waiting 1 s, then
  2 s, 4 s and so on up to 10 s, until it connects or you press Cancel. Each attempt gives
  up after 5 s instead of after a minute.
- When PlotJuggler falls behind the stream (more than 512 MiB of unprocessed data on the
  desktop, 64 MiB in the browser), the oldest data frames are dropped and a warning reports
  how many so far; the stream keeps running.

### Fixed
- Starting from a saved configuration no longer crashes when the bridge is unreachable.

## [1.0.1] - 2026-08-04
