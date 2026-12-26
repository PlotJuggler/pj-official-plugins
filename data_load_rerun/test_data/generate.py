#!/usr/bin/env python3
"""Writes the test recordings. Run it once per rerun-sdk version to cover:

    pip install rerun-sdk==<version> pillow
    python generate.py scene_<version>.rrd [second.rrd [late.rrd]]
    python generate.py shapes shapes_<version>.rrd
    python generate.py overlays overlays_<version>.rrd
    python generate.py cases cases_<version>.rrd
    python generate.py projected projected_<version>.rrd

The tests compare against the values logged here.
"""

import io
import struct
import sys

import numpy as np
import rerun as rr
from PIL import Image

ROWS = 10


def set_time(i: int) -> None:
    rr.set_time("frame", sequence=i)
    rr.set_time("sim_time", duration=i * 0.1)
    rr.set_time("stamp", timestamp=np.datetime64(1_700_000_000_000_000_000 + i * 100_000_000, "ns"))


def write_scene(path: str) -> None:
    rr.init("pj_test", recording_id="scene")
    rr.save(path)

    rr.log("robot/wheels", rr.SeriesLines(names=["left", "right"]), static=True)
    rr.log("robot/lidar", rr.Transform3D(translation=[0, 0, 0.5]), static=True)
    rr.log("robot/fixed", rr.Transform3D(translation=[1, 1, 1]), static=True)
    rr.log("robot/mass", rr.Scalars(12.5), static=True)
    rr.log("robot/cam", rr.Pinhole(focal_length=[100, 110], principal_point=[3, 2], width=6, height=4), static=True)

    jpeg = rr.Image(np.full((16, 16, 3), 128, np.uint8)).compress(jpeg_quality=80)
    for i in range(ROWS):
        set_time(i)
        rr.log("robot/speed", rr.Scalars(0.5 * i))
        rr.log("robot/wheels", rr.Scalars([1.0 * i, 2.0 * i]))
        # 90 degrees around z.
        half = float(np.sqrt(0.5))
        rr.log("robot", rr.Transform3D(translation=[i, 0, 1], quaternion=rr.Quaternion(xyzw=[0, 0, half, half])))
        rr.log(
            "robot/arm",
            rr.Transform3D(rotation=rr.RotationAxisAngle(axis=[0, 0, 1], radians=float(np.pi / 2)), scale=2.0),
        )
        points = np.array([[i, 0, 0], [0, i, 0], [0, 0, i]], dtype=np.float32)
        rr.log("robot/lidar/points", rr.Points3D(points, colors=[[255, 0, 0, 255], [0, 255, 0, 128]]))
        rr.log("robot/cam/rgb", rr.Image(np.full((4, 6, 3), [i, 100, 200], np.uint8)))
        rr.log("robot/cam/jpg", jpeg)
        rr.log("robot/cam/depth", rr.DepthImage(np.full((4, 6), 1000 + i, np.uint16), meter=1000.0))
        rr.log("robot/cam/depth_f64", rr.DepthImage(np.full((4, 6), 2.0 * i, np.float64), meter=2.0))
        rr.log("robot/fixed", rr.Transform3D(translation=[9, 9, 9]))
        rr.log("robot/boxes", rr.Boxes2D(mins=[[1, i]], sizes=[[2, 4]], labels=["a"]))
        rr.log("events", rr.TextLog(f"message {i}", level="WARN"))
        rr.log("custom", rr.AnyValues(count=i, label="text"))

    # Logged on one timeline only.
    rr.reset_time()
    rr.set_time("frame", sequence=3)
    rr.log("only_frame", rr.Scalars(7.0))

    if hasattr(rr, "VideoStream"):
        rr.log("robot/video", rr.VideoStream(codec=rr.VideoCodec.H264), static=True)
        for i in range(ROWS):
            set_time(i)
            # An Annex B start code and an IDR header; the loader does not decode it.
            rr.log("robot/video", rr.VideoStream.from_fields(sample=bytes([0, 0, 0, 1, 0x65, i])))
    if hasattr(rr, "CoordinateFrame"):
        set_time(0)
        rr.log("named/tf", rr.Transform3D(translation=[1, 2, 3], parent_frame="map", child_frame="odom"))
        rr.log("named/points", rr.CoordinateFrame("odom"), static=True)
        rr.log("named/points", rr.Points3D([[1.0, 1.0, 1.0]]))
    rr.disconnect()


def write_second(path: str) -> None:
    rr.init("pj_test", recording_id="second")
    rr.save(path)
    for i in range(3):
        set_time(i)
        rr.log("robot/speed", rr.Scalars(100.0 + i))
    rr.disconnect()


def write_late(path: str) -> None:
    """Starts after the others; the components of one object come in separate rows."""
    rr.init("pj_test", recording_id="late")
    rr.save(path)
    rr.log("robot/mass", rr.Scalars(3.0), static=True)
    set_time(100)
    rr.log("rgb", rr.Image.from_fields(buffer=np.full(72, 5, np.uint8).tobytes()))
    rr.log("rgb", rr.Image.from_fields(format=rr.components.ImageFormat(6, 4, color_model="RGB", channel_datatype="U8")))
    rr.log("depth", rr.DepthImage.from_fields(buffer=np.full(24, 2000, np.uint16).tobytes()))
    rr.log("depth", rr.DepthImage.from_fields(format=rr.components.ImageFormat(6, 4, channel_datatype="U16")))
    rr.log("named/tf", rr.Transform3D(translation=[1, 2, 3], parent_frame="map", child_frame="odom"))
    rr.log("points", rr.Points3D([[1.0, 1.0, 1.0]]))
    for i, frame in ((101, "odom"), (102, "odom"), (103, "map")):
        set_time(i)
        rr.log("points", rr.CoordinateFrame(frame))
    set_time(104)
    rr.log("depth", rr.DepthImage.from_fields(meter=500.0))
    rr.disconnect()


def write_shapes(path: str) -> None:
    rr.init("pj_test", recording_id="shapes")
    rr.save(path)
    half = float(np.sqrt(0.5))
    around_z = rr.Quaternion(xyzw=[0, 0, half, half])
    rr.log("world", rr.AnnotationContext([(7, "car", (10, 20, 30)), (8, "unknown")]), static=True)

    set_time(0)
    rr.log(
        "world/boxes",
        rr.Boxes3D(
            half_sizes=[[1, 2, 3], [0.5, 0.5, 0.5]],
            centers=[[10, 0, 0], [0, 10, 0]],
            quaternions=[around_z, rr.Quaternion(xyzw=[0, 0, 0, 1])],
            colors=[[255, 0, 0, 255], [0, 255, 0, 128]],
            labels=["a", "b"],
        ),
    )
    rr.log("world/solid", rr.Boxes3D(half_sizes=[1, 2, 3], centers=[1, 1, 1], fill_mode="solid", class_ids=[7]))
    rr.log("world/round", rr.Ellipsoids3D(half_sizes=[1, 2, 3], centers=[0, 0, 5], colors=[1, 2, 3]))
    if hasattr(rr, "Cylinders3D"):
        rr.log(
            "world/round",
            rr.Cylinders3D(
                lengths=[4],
                radii=[0.5],
                centers=[1, 2, 3],
                rotation_axis_angles=[rr.RotationAxisAngle(axis=[0, 1, 0], radians=float(np.pi / 2))],
            ),
        )
    rr.log("world/round", rr.Capsules3D(lengths=[2], radii=[0.25], translations=[[1, 0, 0]]))
    rr.log(
        "world/arrows",
        rr.Arrows3D(vectors=[[2, 0, 0], [-2, 0, 0], [0, 0, 3]], origins=[[0, 0, 0], [1, 1, 1]], radii=[0.05]),
    )
    rr.log(
        "world/strips",
        rr.LineStrips3D(
            [[[0, 0, 0], [1, 0, 0], [1, 1, 0]], [[5, 5, 5], [6, 6, 6]]], colors=[[9, 8, 7]], radii=[0.1]
        ),
    )
    rr.log(
        "world/mesh",
        rr.Mesh3D(
            vertex_positions=[[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]],
            triangle_indices=[[0, 1, 2], [0, 2, 3]],
            vertex_colors=[[255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 255]],
        ),
    )
    rr.log("world/mesh", rr.InstancePoses3D(translations=[[0, 0, 1], [0, 0, 2]], scales=[[1, 1, 1], [2, 2, 2]]))
    triangle = struct.pack("<12fH", 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0)
    rr.log(
        "world/asset",
        rr.Asset3D(contents=bytes(80) + struct.pack("<I", 1) + triangle, media_type="model/stl", albedo_factor=[5, 6, 7]),
        static=True,
    )
    rr.log("world/asset", rr.InstancePoses3D(translations=[1, 2, 3], quaternions=[around_z]), static=True)
    rr.log("tensor", rr.Tensor(np.zeros((2, 2, 2), np.uint8)))

    # Each of these changes one component: the rest of the entity stays as it was.
    set_time(1)
    rr.log("world/boxes", rr.Boxes3D.from_fields(colors=[[0, 0, 255, 255]]))
    rr.log("world/mesh", rr.InstancePoses3D(quaternions=[around_z]))
    set_time(2)
    rr.log("world/boxes", rr.Boxes3D.from_fields(half_sizes=[]))
    rr.disconnect()


def write_overlays(path: str) -> None:
    """2D shapes, segmentation, depth seen by a camera, converted pixel formats and Clear."""
    rr.init("pj_test", recording_id="overlays")
    rr.save(path)
    skeleton = rr.ClassDescription(info=(4, "skeleton"), keypoint_annotations=[(0, "nose", (9, 8, 7)), (1, "eye")])
    rr.log(
        "/", rr.AnnotationContext([(1, "person", (10, 20, 30)), (2, "car"), (300, "wide", (1, 2, 3)), skeleton]), static=True
    )
    rr.log("cleared/kept", rr.Points3D([[1, 1, 1]]), static=True)
    rr.log("gone", rr.Clear(recursive=True), static=True)

    set_time(0)
    rr.log("cam", rr.Image(np.full((4, 6, 3), 50, np.uint8)))
    rr.log("cam/boxes", rr.Boxes2D(mins=[[1, 1], [2, 2]], sizes=[[2, 1], [3, 2]], class_ids=[1, 2], labels=["mine"]))
    rr.log("cam/discs", rr.Points2D([[1, 2], [3, 4]], radii=[2], colors=[[255, 0, 0], [0, 255, 0]]))
    rr.log("cam/pose", rr.Points2D([[1, 2], [3, 4]], class_ids=[4], keypoint_ids=[0, 1]))
    rr.log("cam/lines", rr.LineStrips2D([[[0, 0], [1, 0], [1, 1]], [[2, 2], [3, 3]]], colors=[[9, 9, 9]]))
    rr.log("cam/arrows", rr.Arrows2D(vectors=[[30, 0]], origins=[[1, 1]]))
    rr.log("mask", rr.SegmentationImage(np.array([[0, 1, 2], [300, 301, 1]], np.uint16)))
    red = {"nv12": [81] * 8 + [90, 240] * 2, "yuy2": [81, 90, 81, 240] * 4}
    for name, data in red.items():
        pixels = np.array(data, np.uint8).tobytes()
        rr.log("red/" + name, rr.Image(bytes=pixels, width=4, height=2, pixel_format=name.upper()))
    if hasattr(rr, "EncodedDepthImage"):
        for name, dtype in (("gray16", np.uint16), ("gray8", np.uint8)):
            png = io.BytesIO()
            Image.fromarray(np.full((4, 6), 200, dtype)).save(png, format="png")
            rr.log("png/" + name, rr.EncodedDepthImage(blob=png.getvalue(), media_type="image/png", meter=1000.0))

    depth = np.full((4, 6), 1000, np.uint16)
    depth[0, 0] = 0
    camera = {"focal_length": [100, 110], "principal_point": [3, 2], "width": 6, "height": 4}
    rr.log("rig/camera", rr.Pinhole(**camera))
    rr.log("rig/camera/depth", rr.DepthImage(depth, meter=1000.0))
    rr.log("rig/camera/marks", rr.Points2D([[3, 2]]))
    rr.log("cloud", rr.Points3D([[1, 2, 3], [4, 5, 6]], radii=[0.5], class_ids=[1, 2]))
    rr.log("cloud", rr.InstancePoses3D(translations=[[10, 0, 0]]))
    for name in ("a", "b"):
        rr.log("geo/" + name, rr.GeoPoints(lat_lon=[[1, 2]]))

    for name in ("own", "below"):
        rr.log("cleared/" + name, rr.Boxes3D(half_sizes=[1, 1, 1]))
    rr.log("cleared/below/points", rr.Points3D([[1, 1, 1]]))
    rr.log("cleared/below/marks", rr.Points2D([[1, 1]]))
    rr.log("cleared/kept", rr.Points3D.from_fields(colors=[[1, 2, 3]]))
    rr.log("gone/points", rr.Points3D([[1, 1, 1]]))

    set_time(1)
    rr.log("rig/camera", rr.Pinhole(camera_xyz=rr.ViewCoordinates.FLU, **camera))
    rr.log("cleared", rr.Clear(recursive=False))
    rr.log("cleared/own", rr.Clear(recursive=False))
    set_time(2)
    rr.log("rig/camera/depth", rr.DepthImage(depth * 2, meter=1000.0))
    rr.log("cleared", rr.Clear(recursive=True))
    set_time(3)
    rr.log("rig", rr.Clear(recursive=True))
    # Forgotten positions do not come back with a color.
    rr.log("cleared/below/points", rr.Points3D.from_fields(colors=[[1, 2, 3]]))
    rr.log("cleared/below", rr.Boxes3D(half_sizes=[2, 2, 2]))
    rr.disconnect()


def write_cases(path: str) -> None:
    """Rows with a part of a component set, emptied depth images, late colors, frames of all kinds, refused input."""
    rr.init("pj_test", recording_id="cases")
    rr.save(path)
    half = float(np.sqrt(0.5))
    around_z = rr.Quaternion(xyzw=[0, 0, half, half])
    camera = {"focal_length": [100, 110], "principal_point": [3, 2], "width": 6, "height": 4}
    depth = np.full((4, 6), 1000, np.uint16).tobytes()
    depth_format = rr.components.ImageFormat(6, 4, channel_datatype="U16")
    rr.log("still/depth", rr.DepthImage.from_fields(buffer=depth), static=True)

    set_time(0)
    rr.log("arm", rr.Transform3D(translation=[1, 2, 3]))
    rr.log("invalid/points", rr.Points3D([[1, 1, 1]]))
    rr.log("invalid", rr.Transform3D(quaternion=rr.Quaternion(xyzw=[0, 0, 0, 0])))
    rr.log("late", rr.Points3D([[1, 1, 1]]))
    rr.log("_entity_tree", rr.Points3D([[1, 1, 1]]))
    rr.log("/".join(["deep"] * 65), rr.Scalars(1.0))
    rr.log("ply", rr.Asset3D(contents=b"ply\nformat ascii 1.0\n", media_type="model/ply"))
    for name in ("rig", "still"):
        rr.log(name, rr.Pinhole(**camera))
    rr.log("rig/depth", rr.DepthImage.from_fields(buffer=depth, format=depth_format))
    rr.log("still/depth", rr.DepthImage.from_fields(format=depth_format))
    rr.log("cam", rr.Pinhole(**camera))
    rr.log("cam/depth", rr.DepthImage.from_fields(buffer=depth, format=depth_format))
    if hasattr(rr, "CoordinateFrame"):
        rr.log("tf/slash", rr.Transform3D(translation=[1, 0, 0], parent_frame="/map", child_frame="/odom"))
        rr.log("tf/implicit", rr.Transform3D(translation=[1, 0, 0], parent_frame="tf#/plain/below", child_frame="sensor"))
        rr.log("tf/empty", rr.Transform3D(translation=[1, 0, 0], parent_frame="", child_frame=""))
        rr.log("tf/moves", rr.Transform3D(translation=[1, 0, 0], parent_frame="a", child_frame="moving"))

    set_time(1)
    rr.log("arm", rr.Transform3D.from_fields(quaternion=around_z))
    rr.log("cam", rr.Pinhole.from_fields(camera_xyz=rr.ViewCoordinates.FLU))
    rr.log("late", rr.Points3D([[1, 1, 1]], colors=[[1, 2, 3]], radii=[0.5], class_ids=[7]))
    rr.log("rig/depth", rr.DepthImage.from_fields(buffer=[]))
    rr.log("still/depth", rr.DepthImage.from_fields(format=[]))
    if hasattr(rr, "CoordinateFrame"):
        rr.log("tf/moves", rr.Transform3D(translation=[1, 0, 0], parent_frame="b", child_frame="moving"))

    # A camera that changes after its depth image is gone.
    set_time(2)
    for name in ("rig", "still"):
        rr.log(name, rr.Pinhole(camera_xyz=rr.ViewCoordinates.FLU, **camera))
    # The last entity, long enough for a stop within it.
    times = [rr.TimeColumn("stamp", timestamp=1_700_000_000.0 + np.arange(1100) * 1e-3)]
    rr.send_columns("zz", indexes=times, columns=rr.Scalars.columns(scalars=np.zeros(1100)))
    rr.disconnect()


def write_projected(path: str) -> None:
    """3D shapes in front of a camera that moves, and of one on top of another transform. The red of a shape tells it."""
    rr.init("pj_test", recording_id="projected")
    rr.save(path)
    half = float(np.sqrt(0.5))
    around_z = rr.Quaternion(xyzw=[0, 0, half, half])
    camera = {"focal_length": [100, 110], "principal_point": [32, 24], "width": 64, "height": 48}
    rr.log("world/cam", rr.Pinhole(**camera), static=True)
    rr.log("world/objects", rr.Transform3D(translation=[1, 0, 10]), static=True)

    def line(name: str, red: int, start: list[float], end: list[float]) -> None:
        rr.log(name, rr.LineStrips3D([[start, end]], colors=[[red, 0, 0]]))

    # Transforms on top of each other, for the shape and for the camera.
    rr.log("world/a", rr.Transform3D(translation=[0, 0, 2], quaternion=around_z), static=True)
    rr.log("world/a/b", rr.Transform3D(translation=[0.5, 0, 0], quaternion=rr.Quaternion(xyzw=[1, 0, 0, 0])), static=True)
    rr.log("world/rig", rr.Transform3D(translation=[0, 0, 20], quaternion=around_z), static=True)
    rr.log("world/rig/eye", rr.Transform3D(translation=[1, 0, 0], quaternion=rr.Quaternion(xyzw=[0, 1, 0, 0])), static=True)
    rr.log("world/rig/eye", rr.Pinhole(**camera), static=True)

    set_time(0)
    line("world/a/b/line", 5, [0, 0.9, -8], [1, 0.9, -8])
    rr.log("world/rig/eye", rr.Image(np.full((48, 64, 3), 50, np.uint8)))
    rr.log("world/rig/eye/half", rr.Image(np.full((24, 32, 3), 50, np.uint8)))
    # In no frame of the tree, though it looks like an entity.
    rr.log("world/mapped", rr.CoordinateFrame("/map"), static=True)
    line("world/mapped", 6, [2, 0.1, 1], [2, 0.1, 5])
    for i in range(300):
        rr.log("chain", rr.Transform3D(translation=[0, 0, 0], parent_frame=f"f{i}" if i else "tf#/", child_frame=f"f{i + 1}"))
    for red, frame in ((7, "f200"), (8, "f300")):
        rr.log(f"chained/{frame}", rr.CoordinateFrame(frame), static=True)
        line(f"chained/{frame}", red, [2, 0.1, 1], [2, 0.1, 5])
    rr.log("world/cleared", rr.Transform3D(translation=[0, 0.2, 0]))
    line("world/cleared/line", 9, [2, 0.1, 1], [2, 0.1, 5])
    for i in range(3):
        set_time(i)
        rr.log("world/cam", rr.Transform3D(translation=[1 + min(i, 1), 0, 0], quaternion=around_z))
        rr.log("world/cam", rr.Image(np.full((48, 64, 3), 50, np.uint8)))
        if i == 0:
            rr.log("world/objects/box", rr.Boxes3D(half_sizes=[0.5, 1, 2], colors=[[1, 2, 3]], fill_mode="solid"))
            rr.log("world/cam/own", rr.Boxes3D(half_sizes=[0.5, 1, 2], centers=[0, 0, 5]))
        if i == 1:
            line("world/late/line", 4, [2, 0.1, 1], [2, 0.1, 5])
        if i == 2:
            rr.log("world/objects", rr.Clear(recursive=True))
            rr.log("world/late", rr.Transform3D(translation=[0, 0.1, 0]))
            rr.log("world/cleared", rr.Clear(recursive=False))
    rr.disconnect()


RECIPES = {"shapes": write_shapes, "overlays": write_overlays, "cases": write_cases, "projected": write_projected}
if sys.argv[1] in RECIPES:
    RECIPES[sys.argv[1]](sys.argv[2])
    sys.exit()
write_scene(sys.argv[1])
if len(sys.argv) > 2:
    write_second(sys.argv[2])
if len(sys.argv) > 3:
    write_late(sys.argv[3])
