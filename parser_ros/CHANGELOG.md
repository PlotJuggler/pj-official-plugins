# Changelog — parser_ros

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `parser_ros/`.

## Upcoming

### Changed
- Messages decode faster, most of all those with many numeric fields; the decoded fields and values are the same.

### Fixed
- A message cut off in the padding before a value is reported as a parse error instead of being read past its end.
- A `bool` stored as a byte other than 0 or 1 reads as true.

## [1.5.1] - 2026-12-08

### Fixed
- `pal_statistics_msgs` values whose names list contains an empty or repeated name are plotted. Each such value
  gets its own series (`unnamed_<index>`, `<name>#<n>`); before, every record of the topic was lost.
- `pal_statistics_msgs` values recorded before their names message are kept and written once the names arrive,
  instead of being dropped and leaving `header/stamp` and `header/frame_id` series on the topic.

## [1.5.0] - 2026-11-28

### Added
- Navigation messages show in the 3D view: `geometry_msgs/PoseWithCovarianceStamped` (AMCL's pose) and
  `nav2_msgs/ParticleCloud` (its particles) as poses, `geometry_msgs/PolygonStamped` (robot footprints) as a
  closed outline that moves with its frame, and `nav2_msgs/Costmap` with its `nav2_msgs/CostmapUpdate` patches
  (`costmap_raw`, `costmap_raw_updates`) as an occupancy grid holding the same values as nav2's `costmap` topic;
  pick "Costmap" in the layer's Colors for its palette.

## [1.4.3] - 2026-11-19

### Fixed
- A message that does not deserialize is a parse error ("CDR read error: <reason>") instead of an empty record that vanished without a message. Loaders report it as a warning.

## [1.4.2] - 2026-11-16

### Fixed
- `diagnostic_msgs/DiagnosticArray` is read in the field order its schema
  declares. Recordings whose DiagnosticStatus puts `name` before `level`, such
  as Waymo's converted MCAP files, failed to decode every message and now plot
  as `/{hardware_id}/{name}/...` like the standard layout. A status layout with
  fields the plugin does not know is decoded generically instead of failing.

## [1.4.1] - 2026-11-16

### Changed
- ROS messages import and decode about twice as fast, with lower memory use.
  The decoded fields and values are unchanged.

### Fixed
- A corrupt `sensor_msgs/JointState` message whose array length exceeds its
  size is rejected before memory is reserved for it, so it no longer leaves
  that memory held for the rest of the import.

## [1.4.0] - 2026-11-10

### Added
- ROS 2 `rcl_interfaces/msg/Log` and ROS 1 `rosgraph_msgs/Log` messages are
  published as log objects (level, text, and the logger name as source) for the log viewer. The scalar columns (`level`, `line`, ...) are still emitted.
- `foxglove_msgs/Log`, `mavros_msgs/StatusText`, `px4_msgs/LogMessage` and
  `px4_msgs/MavlinkLog` messages are published as log objects too, with their
  severity mapped to the log levels. Their scalar columns are unchanged.

### Fixed
- A `robot_description` topic in a recorded file reaches the 3D view again;
  it was dropped on import, so no robot was shown.

### Changed
- Emphasised text in the dialog uses DemiBold (600) instead of Bold, matching the app.

## [1.3.1] - 2026-11-03

### Fixed
- MCAP messages with `ros2idl` schemas are recognized and decoded. The parser
  resolves bundled IDL files and includes, preserves include ordering, and
  normalizes ROS2 resource names for decoding and builtin-object classification.
- IDL annotations whose arguments hold quoted text with commas, parentheses or
  escaped quotes (rosidl `@verbatim` comments) parse, with rosx_introspection 3.1.3.
- Empty or truncated ROS2 CDR headers no longer crash the parser (null-buffer reads
  in rosx_introspection, fixed in 3.1.3). Marker objects and specialized handlers
  report a parser error; a generic message yields no fields.
- Specialized scalar handlers return decoder-initialization failures as parser
  errors instead of letting exceptions escape.

## [1.3.0] - 2026-11-03

### Added
- DataTamer text values (`std::string`, recorded by data_tamer 2.0.0 as the schema type
  `string`) from `data_tamer_msgs/Snapshot` are imported as text series.

### Changed
- DataTamer schemas and snapshots are decoded with data_tamer 2.0.0, the same parser as
  the DataTamer Parser plugin. Schemas of data_tamer 1.x (version 4) still decode.
- A snapshot whose payload does not match its schema is reported as an error instead of
  being dropped silently.

### Fixed
- Accept the full 64-bit range of DataTamer schema hashes on Windows. The schema text's
  hash was converted with the 32-bit `stoul` there.

## [1.2.5] - 2026-09-29

### Fixed
- Messages that the datastore rejects no longer register all of their fields.
  An example is a `tf2_msgs/TFMessage` that lists the same parent/child pair
  twice. In 1.2.4 such a message could add empty series, and it could set the
  type of a field whose value type varies between messages. It now affects
  columns exactly as it did before 1.2.4.
- The error for such a message names the repeated field again
  (`duplicate field name '…'`), as before 1.2.4, instead of a numeric field
  id.

## [1.2.4] - 2026-09-28

### Changed
- Direct ingest appends records by field handle. Handles are cached by the
  field's position in the flattened message (a repeat costs one string
  compare), so the host no longer normalizes, hashes and looks up every
  field name of every message. About 33% faster on 368 k real
  `sensor_msgs/Imu` messages. Records whose shape or types change still go
  through the by-name path, so accepted data and error messages are
  unchanged.

## [1.2.3] - 2026-09-28

### Fixed
- `sensor_msgs/CompressedImage`: accept `compressed_image_transport` PNG formats (`"<encoding>; png compressed ..."`) and formats that name only the raw encoding (e.g. `"16UC1"`), identifying the codec from the payload's magic bytes. A 16UC1 PNG is routed to the depth path. These topics previously failed with "unsupported CompressedImage format".

## [1.2.2] - 2026-09-12

### Changed
- Bumped `rosx_introspection` to 3.1.2: picks up the unsigned CDR sequence-length fix (rosx #47) and 3.1.1's in-position DDS `@key` path rendering.

## [1.2.1] - 2026-09-06

### Fixed
- `diagnostic_msgs/DiagnosticArray`: read `level` before `name` (the actual wire order in ROS 1 and ROS 2). Every DiagnosticArray message desynced and failed with "Buffer overrun in deserializeString".
- `diagnostic_msgs/DiagnosticArray`: repeated keys within one message are suffixed `key[1]`, `key[2]`, ... and empty keys are skipped, instead of the whole message failing with "duplicate field name".

## [1.2.0] - 2026-09-06

### Added
- `grid_map_msgs/GridMap` and foxglove `Grid` message mapping.
### Fixed
- ROS 1 headered topics: emit `/header/stamp` once — the duplicate column silently dropped every headered ROS 1 topic.
- Assorted parser hardening (bounds checks on malformed input).
