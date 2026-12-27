# Changelog — data_stream_can

One entry per released version (newest first).

## Upcoming

### Added

- Protocol per stream: Raw CAN, J1939 or NMEA 2000 (config key `protocol`). J1939 and NMEA 2000 match an extended frame by its PGN and publish one topic per source address, `CAN/{interface}/{message}/0x{SA}` (plus `/0x{DA}` for a PDU1 message), as the candump loader does.
- J1939 / NMEA 2000: values that carry the "not available" marker are left out of their row (a message with nothing else gets no row), unless the DBC names them in a `VAL_` table. The stop summary counts them.
- NMEA 2000 fast-packet messages (DBC messages longer than 8 bytes) are reassembled from their frames and decoded once, at the first frame's time. The stop summary counts them and the dropped fast-packet frames.

### Fixed

- CAN FD payloads longer than 8 bytes decode with their DBC message (shared decoder, #428); the README listed them as undecodable.

## [0.1.0] - 2026-11-09

### Added

- Initial release: streams one live CAN / CAN FD interface through Qt Serial Bus
  (SocketCAN, PEAK, Vector, SYS TEC, Tiny-CAN, J2534 PassThru, VirtualCAN), with
  the Qt Serial Bus libraries and CAN backends bundled next to the plugin.
- Backend, interface, bitrate and CAN FD data bitrate (2, 4, 5 or 8 Mbit/s)
  chosen in the dialog. A SocketCAN interface keeps its own `ip link` rate
  ("Keep device setting"; any other choice fails the start); vendor backends
  open with the backend's default rate unless one is chosen, and a rate the
  adapter rejects fails the start.
- Decoding with any number of `.dbc` files and ARUS-style CSV dictionaries to
  `CAN/<interface>/<Message>` topics (the same names as the candump loader),
  with a raw fallback to `CAN/<interface>/0x<ID>` (`byte0..byteN`).
- Adapter-clock timestamps anchored to wall-clock time, or arrival time.
- A lost bus reports an error and stops the stream: a SocketCAN interface going
  down or disappearing (checked every 500 ms), VirtualCAN losing its TCP
  server, or a vendor driver raising connection errors or ten consecutive read
  errors. Stopping reports a summary of decoded, unmatched, undecodable, error
  and remote frames.
