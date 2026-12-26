# Rerun Data Loader

Imports [Rerun](https://rerun.io) recordings (`.rrd`). The format is read directly; the Rerun SDK is not needed.

## What gets imported

Each entity is a topic named after its path. With several recordings in one file, topics start with the recording id.

| Rerun | PlotJuggler |
|---|---|
| `Scalars` | Series `scalars`, or `scalars[0]`, `scalars[1]`, ...; the names given by a static `SeriesLines` / `SeriesPoints` replace them |
| `Transform3D` | Series such as `Transform3D/translation/x`, and a transform for the 3D scene |
| `Points3D` | Point cloud, with colors and the fields `radius` and `class_id` when the entity ever logs them; placed by the first of its `InstancePoses3D` |
| `Image`, `EncodedImage` | Image: 8-bit L/RGB/RGBA/BGR/BGRA, 16-bit L, 8-bit Bayer, NV12 and YUY2 (as RGB), JPEG, PNG |
| `SegmentationImage` | Image with the color of each class; class 0 is transparent unless it has a color |
| `DepthImage` | Depth image, in meters or millimeters. With a `Pinhole` on its entity or above it, also a point cloud, in the topic of the depth image followed by `/cloud` |
| `EncodedDepthImage` | Depth image: 16-bit gray PNG in millimeters |
| `Boxes2D`, `Points2D`, `LineStrips2D`, `Arrows2D` | Annotations to lay over an image, all those of an entity in one topic, with their labels |
| `Boxes3D`, `Ellipsoids3D`, `Cylinders3D`, `Capsules3D`, `Arrows3D`, `LineStrips3D`, `Mesh3D`, `Asset3D` | Shapes in the 3D scene, all those of an entity in one topic, placed by its `InstancePoses3D` |
| `Boxes3D`, `LineStrips3D`, `Arrows3D` with a `Pinhole` in the recording | Also annotations, as the camera sees them, for each `Image` or `EncodedImage` on the entity of the `Pinhole` or below it: in the topic of the image followed by `/projected` |
| `VideoStream` | Video: H.264, H.265, AV1. Needs the Protobuf parser extension installed |
| `TextLog` | Log |
| `Clear` | An object with nothing in it, for the clouds, shapes and annotations it applies to |
| Other archetypes and custom components | Series for the numbers, booleans and strings they contain, one per instance |

Images, clouds, shapes, annotations and video samples are read from the file when shown, so the file must stay in place.

A shape or point without a color has that of its keypoint or class in the nearest `AnnotationContext`, on its entity or
above it. When the context gives none, the color is derived from the id; it is not the one Rerun picks. A context that
changes over time is used with its last value. 2D shapes also take their labels from it.

Annotations name the image they belong to: that of their entity or of the nearest one above, or the only image below the
nearest `Pinhole`. When that is not clear they name none; they can be laid over any image by hand either way.

The shapes that a camera sees are those of the time of the image, placed with the transforms of that time. A shape in
a named frame that no transform relates to the camera then is left out, and so are those on the entity of the camera or
below it. Before its first transform and after a `Clear` of it, an entity is where its parent is.

A component with more values per row than the limit set in the dialog (100), or more than 10000 in one instance, is not
plotted.

## Time axis

PlotJuggler has one time axis, a Rerun recording can have several timelines: the dialog picks one. Rows not logged on it
are not loaded; the import reports how many. The default is a timeline defined by the user rather than `log_time` /
`log_tick`, and among those that cover most rows, one with real time rather than a sequence. A layout that names a
timeline the file lacks gets the default, and so does a file opened after another one: the choice is kept for the file
it was made for.

- A sequence timeline (`frame`) has no unit: one step is one second. Steps too large for that are taken as nanoseconds.
- Static data appears where its recording starts on the timeline.

## Frames

Rerun places every entity relative to its parent; the loader reproduces that tree. The frame of an entity is its path
(`/robot/lidar`), or the one named by `CoordinateFrame`. Entities without a `Transform3D` are linked to their parent with
an identity, in the topic `/_entity_tree`. A named frame that no transform places under another is put at the root `/`
in the same way: Rerun shows such a frame only in a view set to it.

In recordings of Rerun before 0.28, a row of `Transform3D`, `InstancePoses3D` or `Pinhole` updates the components it logs
and keeps the others; in later ones it replaces the previous row as a whole.

With several recordings in one file, each has its own tree: frames start with the recording id, as `run1/robot/lidar` or,
for a named frame, `run1:map`.

The cloud of a depth image is in the frame of the entity with the `Pinhole`, along the axes of its `camera_xyz`.

Clouds and shapes carry no timestamp of their own, so that PlotJuggler places them, as Rerun does, with the transforms
at the time cursor.

## Limits

- Rerun versions before 0.23 used an incompatible format: such files are refused.
- Not shown, with a warning: `Ellipses2D`, `Tensor`, `TextDocument`, `BarChart`, graphs, geographic points and lines,
  `GridMap`, `VoxelGridMap`, `Volume3D`, `GaussianSplats3D`, `AssetVideo`, `AssetAudio`, other chroma-subsampled images
  (I420, ...), encoded depth images that are not PNGs in millimeters, VP8/VP9 video.
- Annotations are measured in image pixels: a radius that Rerun takes in screen points is used as pixels. The lines that
  an `AnnotationContext` draws between keypoints are not shown, nor is the draw order.
- Only boxes, line strips and arrows are projected into camera images, as lines of one width: no points, meshes,
  ellipsoids, cylinders or capsules, no filled boxes, arrow heads or labels. A `Pinhole` without a `resolution` gets no
  projection. Shapes beyond 64 MB for one image, also those the camera does not see, are left out, and so are lines
  beyond 64 MB and shapes more than 256 frames deep. The pixels of an `EncodedImage` are taken to be those of the
  `resolution`: a smaller or larger picture has its lines misplaced. An import that is stopped has no projections.
- PlotJuggler shows one image at a time: a segmentation image takes the place of the image below it. Its `opacity` is
  ignored.
- NV12 and YUY2 are converted with BT.601.
- Boxes are wireframes unless their fill mode is solid, as in Rerun; the other solids are always filled. Their
  labels are not shown, nor are mesh textures and normals. Vertex colors replace the albedo factor of a mesh.
- `ViewCoordinates` is not applied: PlotJuggler views are Z up, so a recording that declares Y up lies on its side. A
  mesh has no shading, because scene triangles carry no normals.
- An `InstancePoses3D` that shears a solid or an asset loses the shear.
- `Asset3D` is shown when it is glTF, GLB, STL or OBJ; other types give a warning.
- The shapes of an entity beyond 512 MB, copies made by its instance poses included, are left out; PlotJuggler does not
  draw objects of that size.
- A 2D view draws annotations only over an image: the 2D shapes of a recording without images are loaded but not seen.
- PlotJuggler's transforms have no scale: a `Transform3D` that scales keeps its rotation and translation.
- PlotJuggler keeps the first parent of a frame: when a later `Transform3D` gives a `child_frame` another `parent_frame`,
  the frame stays where it was, with a warning.
- `Pinhole` is plotted, places the clouds of depth images and projects 3D shapes; the camera itself is not drawn. These clouds have no color,
  and those of an `EncodedDepthImage` are not made. The frames that a `Pinhole` names are not used, with a warning.
- `Clear` has no effect on images, video and the transforms of the 3D scene: the last one stays, as PlotJuggler has no
  empty form for them.
- Entities with a path longer than 1024 bytes or deeper than 64 levels are not loaded, with a warning.
- Chunks of an entity that overlap in time are held in memory together up to 256 MB; larger groups are decoded
  repeatedly, and the import is slower when more than four of them interleave.

## Test data

`test_data/generate.py` writes the recordings used by the tests. To cover another Rerun version, run it with that SDK and
add the file to `RerunSceneTest`; the 3D shapes have their own recording, for `RerunShapesTest`, and so do
2D shapes, segmentation, depth clouds and `Clear`, for `RerunOverlaysTest`, and partial rows, frame names and refused
input, for `RerunCasesTest`. `projected` has the 3D shapes that a camera sees.
