# Rerun Data Loader

Imports [Rerun](https://rerun.io) recordings (`.rrd`). The format is read directly; the Rerun SDK is not needed.

## What gets imported

Each entity is a topic named after its path. With several recordings in one file, topics start with the recording id.

| Rerun | PlotJuggler |
|---|---|
| `Scalars` | Series `scalars`, or `scalars[0]`, `scalars[1]`, ...; the names given by a static `SeriesLines` / `SeriesPoints` replace them |
| `Transform3D` | Series such as `Transform3D/translation/x`, and a transform for the 3D scene |
| `Points3D` | Point cloud with colors |
| `Image`, `EncodedImage` | Image: 8-bit L/RGB/RGBA/BGR/BGRA, 16-bit L, 8-bit Bayer, JPEG, PNG |
| `DepthImage` | Depth image, in meters or millimeters |
| `VideoStream` | Video: H.264, H.265, AV1 |
| `TextLog` | Log |
| Other archetypes and custom components | Series for the numbers, booleans and strings they contain, one per instance |

Images, depth images, clouds and video samples are read from the file when shown, so the file must stay in place.

A component with more values per row than the limit set in the dialog (100) is not plotted.

## Time axis

PlotJuggler has one time axis, a Rerun recording can have several timelines: the dialog picks one. Rows not logged on it
are not loaded; the import reports how many. The default is a timeline defined by the user rather than `log_time` /
`log_tick`, and among those that cover most rows, one with real time rather than a sequence. A layout that names a
timeline the file lacks gets the default.

- A sequence timeline (`frame`) has no unit: one step is one second. Steps too large for that are taken as nanoseconds.
- Static data appears where its recording starts on the timeline.

## Frames

Rerun places every entity relative to its parent; the loader reproduces that tree. The frame of an entity is its path
(`/robot/lidar`), or the one named by `CoordinateFrame`. Entities without a `Transform3D` are linked to their parent with
an identity, in the topic `/_entity_tree`.

With several recordings in one file, each has its own tree: frames start with the recording id, as `run1/robot/lidar` or,
for a named frame, `run1:map`.

Clouds carry no timestamp of their own, so that PlotJuggler places them, as Rerun does, with the transforms at the time
cursor.

## Limits

- Rerun versions before 0.23 used an incompatible format: such files are refused.
- Not shown in the scenes: boxes, arrows, line strips, meshes, `InstancePoses3D`, `EncodedDepthImage`, `AssetVideo`,
  chroma-subsampled images (NV12, YUY2, ...), VP8/VP9 video.
- PlotJuggler's transforms have no scale: a `Transform3D` that scales keeps its rotation and translation.
- Depth images show in the 2D view, not as clouds in the 3D one. `Pinhole` is only plotted.
- `Clear` is ignored.
- Chunks of an entity that overlap in time are held in memory together up to 256 MB; larger groups are decoded
  repeatedly, and the import is slower when more than four of them interleave.

## Test data

`test_data/generate.py` writes the recordings used by the tests. To cover another Rerun version, run it with that SDK and
add the file to `RerunSceneTest`.
