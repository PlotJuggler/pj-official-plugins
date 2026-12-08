# Changelog — data_stream_foxglove_bridge

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `data_stream_foxglove_bridge/`.

## [1.4.1] - 2026-12-08

### Changed
- Requires PlotJuggler 4.2.0 or newer (earlier hosts keep 1.4.0).

### Fixed
- Built with IXWebSocket 13.0.0. PlotJuggler could crash when two `wss://` connections of this plugin closed at the same time
  (two instances, or a dialog attempt while another instance streams), and TLS 1.3 reads and closing a connection
  are more robust.

## [1.4.0] - 2026-11-24

### Changed
- The dialog takes the server as one URL line (`ws://127.0.0.1:8765` by default) instead of address and port fields. A bare host or `host:port` gets `ws://` and port 8765; a query token is dialed as typed; an invalid URL disables Connect and the status line says why. A URL with credentials (`user:password@`) or a fragment (`#`) is refused: neither PlotJuggler nor browsers send credentials, and WebSocket URLs cannot have a fragment. The configuration saves `url`; configurations with `address`/`port` still load, and a saved `url` with credentials or a fragment loads without them.
- The last connected URL is remembered, without its query, in PlotJuggler's settings store; it fills the line when no saved configuration names one (on first open, after a browser reload). The status line and connection messages, transport errors that quote the URL included, show it without credentials or query.
- Select All (Ctrl+A) and Deselect All (Ctrl+Shift+A) buttons; Select All follows the filter. The channel list is titled "Topics", like the other streamers.
- Transform channels (`tf2_msgs/msg/TFMessage` over CDR, `foxglove.FrameTransform` over protobuf) are locked rows, shown selected with a tooltip and never hidden by the filter, and the saved selection never filters them out of the topics offered to PlotJuggler, which subscribes them. The saved selection holds only the channels the user picked.
- The topic table's columns are titled "Topic", "Type" and "Encoding" (were "Topic Name", "DataType" and "Encoding"), like the other streamers.
- The timestamp toggle comes before the array limit in the parser options, as in the ROS 2 dialog.
- The default server host is `127.0.0.1` (was `localhost`), as for the PlotJuggler Bridge.
- The empty topic table shows the hint "Click to select, Click+Drag to multi-select", as the PlotJuggler Bridge does.
- The dialog opens at 800x600 and can be resized down to 600x450.
- The address line has a "URL:" label to its left (was "Server URL" above it), and Connect is a plug icon button on the same row, as in the Mosaico toolbox, instead of a text button: it is inert while an attempt is in flight, pressing it during a retry wait cancels, and while connected it disconnects. The status line below says which state it is in.

## [1.3.1] - 2026-11-19

### Changed
- The dialog's footer and buttons are drawn by PlotJuggler's dialog host, and the plugin's own button margins are removed. Settings and behaviour are unchanged.

## [1.3.0] - 2026-11-15

### Added
- Ready for the browser build of PlotJuggler: the plugin's WebSocket transport (shared with the PlotJuggler Bridge) has a backend on the browser's own WebSocket.
- A full `ws://` or `wss://` URL (path included, e.g. `wss://robot.local:8765`) can be typed into the address field, or saved as the `url` setting; it replaces address and port. A page served over `https://` can only open `wss://`, so the browser build needs TLS in front of `foxglove_bridge`.
- The connection dialog retries a refused, timed-out or dropped connection with a capped backoff until cancelled, and shows connecting / retrying in N s with the last error / connected, as the PlotJuggler Bridge dialog does.

### Changed
- Starting the stream no longer blocks while connecting. A first connection that does not open within 5 s, or is refused, stops the stream with an error; a connection lost later is still retried every 5 s.
- Unprocessed data is bounded (a 512 MiB queue on the desktop, 64 MiB in the browser; with the batch being applied, up to about twice that): when PlotJuggler falls behind, the oldest messages are dropped and a warning reports how many, so the plots have gaps instead of memory growing without limit.

### Fixed
- Connects to `foxglove_bridge` releases that predate the Foxglove SDK: the handshake now offers the older `foxglove.websocket.v1` subprotocol next to `foxglove.sdk.v1`, and the server picks the one it speaks. ROS 1 channels are still not decoded.
- Messages, advertisements and removals are applied in the order the server sent them; before, a message that arrived just before its channel's `unadvertise` could be dropped.
- A malformed control message from the server is dropped with a warning instead of escaping the poll; an advertised channel without a valid id is ignored, and the valid ids of a malformed removal are still applied.
- Taking over the dialog's connection on OK no longer races with the socket's own thread.
- On a PlotJuggler without on-demand topics, starting from a saved selection subscribes the selected topics by name from the server's advertisement, once each, instead of also subscribing the channel ids saved from an earlier session (wrong data if the server renumbered its channels, a duplicate subscription otherwise).
- A channel the server removes while the dialog is open is no longer handed to the stream.
- After reconnecting to a server that advertises no channels, PlotJuggler no longer lists the previous session's topics.
- The transport indicator follows a URL edited from `ws://` to `wss://` (or back).
- A saved port outside 0–65535 is rejected instead of being silently wrapped (70000 became 4464).
- A connection that opens only after the 5 s deadline counts as timed out, even when it opened before PlotJuggler next checked; the dialog retries it.
- Browser build: stopping the stream unsubscribes on the server before closing the socket, and a send the browser cannot queue drops the connection (and reconnects) instead of losing the frame silently.

## [1.1.2] - 2026-11-09

### Changed
- Updated the bundled IXWebSocket from 11.4.6 to 12.0.0, picking up upstream bug and security fixes.

## [1.1.1] - 2026-11-05

### Changed
- Maintenance release with no intended user-facing behavior changes.

## [1.1.0] - 2026-08-04
