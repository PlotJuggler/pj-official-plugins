# Changelog — toolbox_quaternion

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `toolbox_quaternion/`.

## [1.1.0] - 2026-12-08

### Added
- Each of the X/Y/Z/W fields is its own drop target, so any series can be assigned to any component. Dropping one
  series on the frame fills all four components from its siblings: `.../x` brings `.../y`, `.../z`, `.../w`, and one
  element of an array (e.g. PX4's `vehicle_attitude/q.01`) brings the rest of the array.
- Several series dropped at once are matched to the components: by name (`x`, `qx`, `quat_x`, `orientation.x`,
  `q_RS_x []`), or by index (`q/0..q/3`, `q.00..q.03`, `q[0]`, `orientation[0]`, or 1-based `1..4`), looking through a
  trailing `/data` or `/value`. Series whose names give no hint fill the components in name order, starting at the
  field they were dropped on. More than four series, or two series naming the same component, are rejected with a
  message.
- "Index order" setting selects how indices and name order map to components: wxyz (the default, as in PX4 and
  MAVLink) or xyzw. It is saved with the layout, re-maps the last drop that depended on it, and is disabled when every
  input names its component.

### Changed
- The output prefix follows the inputs on every drop: it is their common path plus `rpy/`.
- A drop that cannot be matched explains why in the status line, including series missing from the data.
- Opening the dialog and dropping series read only the four selected series, not every series loaded.

### Fixed
- The preview chart now plots quaternion series of any numeric type (float32, integers), not only float64. Missing
  samples leave a gap instead of reading as zero.

## [1.0.2] - 2026-11-19

### Added
- Browser build: the toolbox is included in PlotJuggler's WebAssembly app.

## [1.0.1] - 2026-08-04
