# Changelog — data_load_rerun

One entry per released version (newest first).

## Upcoming

### Added
- Open Rerun recordings (`.rrd`) written by Rerun 0.23 or later: scalars, transforms and custom components as
  series; images, segmentation and depth images, point clouds, 3D shapes, meshes and assets, 2D shapes, transforms,
  H.264/H.265/AV1 video and text logs as objects.
- Depth images seen by a `Pinhole` are also shown as point clouds.
- Boxes, line strips and arrows in 3D are also shown over the images of the `Pinhole` cameras that see them.
- The dialog picks which Rerun timeline becomes the time axis.
- Requires PlotJuggler 4.2.0 or newer.
