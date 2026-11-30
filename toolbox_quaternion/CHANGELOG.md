# Changelog — toolbox_quaternion

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `toolbox_quaternion/`.

## Upcoming

### Added
- Each of the X/Y/Z/W fields is its own drop target, so any series can be assigned to any component.
- Several series dropped at once fill the X, Y, Z and W fields in drop order.
- A 4x4 button grid next to the fields swaps two components.

### Changed
- A drop is no longer rejected when its sibling fields are missing from the catalog, which was stale for series created
  after the toolbox opened. The catalog is re-read on every drop, and a drop that cannot be matched explains why in the
  status line.

## [1.0.2] - 2026-11-19

### Added
- Browser build: the toolbox is included in PlotJuggler's WebAssembly app.

## [1.0.1] - 2026-08-04
