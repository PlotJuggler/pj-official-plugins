# CANsub Stream

Streams live CAN from a
[CSS Electronics CANsub](https://www.csselectronics.com/products/can-fd-usb-interface-ethernet-cansub-2) over its
WebSocket API and decodes it to timeseries with a DBC. Signal decoding uses the shared `pj_can_dbc` library, the same
decoder as the MF4, BLF and candump loaders, and message topics are named like the MF4 and BLF loaders'
(`CAN/ch{N}/{message}`).

The CANsub's stream format (HDLC frames, CRC-32, the CAN frame layout) is decoded by the `cansub_protocol` module of CSS
Electronics' [C SDK](https://github.com/CSS-Electronics/c-cpp-sdk-cansub) (MIT), pinned by commit and compiled
unmodified (`cmake/cansub_protocol.cmake`). The connection is `common/websocket`, so the plugin needs no Qt and also runs
in the browser app.

## Features

- **Connect**: enter the CANsub host name (`{device id}-eth.local`) and pick a CAN channel. A lost connection is
  re-established automatically.
- **DBC decoding** (optional): each message becomes a topic with its signals, `CAN/ch{N}/{message}`. J1939 and
  NMEA 2000 are supported (matched by PGN, incl. NMEA 2000 fast packets).
- **Raw frames**: IDs the DBC does not decode can be plotted as bytes, `CAN/ch{N}/0x{id}`.
- **Timestamps**: frames use the CANsub's own time when its clock is set (e.g. by PTP or webCAN), so several CANsubs
  share a time base; otherwise they are aligned to the PC clock.
- **Bit rate**: the bit rate, CAN FD data bit rate and sample point (webCAN's presets) and listen only. The dialog
  preselects the channel's current setting and, as webCAN, puts a changed setting on the CANsub at once; the plugin
  also sets it before each connection. Each channel serves one client at a time.
- **Several channels**: start one stream per channel. A stream started on a channel another stream holds (e.g. to
  change its bit rate) takes it over: the older stream ends, its data staying loaded.

Licences: the SDK's stream decoder is MIT; the two Zephyr sources it uses (`net_buf`, CRC-32) are Apache-2.0.

## Browser app

The browser connects with its own WebSocket and `fetch()` and verifies the CANsub against the browser's certificate
store:

1. Install the CANsub root certificate
   ([CANsub docs](https://canlogger.csselectronics.com/cansub-docs/cansub2/getting_started/certificate/index.html)) and
   connect by host name (`{device id}-eth.local`).
2. Allow the browser's local network access prompt for the PlotJuggler page (Chrome asks once per site).

## Building

```bash
./build.sh data_stream_cansub
ctest --test-dir build/data_stream_cansub/Release --output-on-failure
```

CPM downloads the pinned C SDK tarball (SHA-256 checked) at configure time.
