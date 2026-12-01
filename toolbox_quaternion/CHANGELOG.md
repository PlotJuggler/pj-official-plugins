# Changelog — toolbox_quaternion

One entry per released version (newest first). Introduced at the version
below; for earlier releases see the git history of `toolbox_quaternion/`.

## Upcoming

### Added
- Each of the X/Y/Z/W fields is its own drop target, so any series can be assigned to any component.
- Several series dropped at once are matched to the components: by name (`x/y/z/w`, `qx/qy/qz/qw`), or by bare index
  (`q/0..q/3`, `q/00..q/03`, `q[0]`, `q.00`, or 1-based `1..4`). Series whose names give no hint fill the components in
  drop order; only more than four series are rejected.
- "Index order" setting (xyzw for ROS, wxyz for PX4/Eigen) selects how bare indices map to components. It is saved with
  the layout and re-maps the last index drop when changed.
- A 4x4 button grid next to the fields swaps two components.

### Changed
- A drop is no longer rejected when its sibling fields are missing from the catalog, which was stale for series created
  after the toolbox opened. The catalog is re-read on every drop, and a drop that cannot be matched explains why in the
  status line.

## [1.0.2] - 2026-11-19

### Added
- Browser build: the toolbox is included in PlotJuggler's WebAssembly app.

## [1.0.1] - 2026-08-04
