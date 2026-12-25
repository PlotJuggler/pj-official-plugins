#!/usr/bin/env python3
"""Writes the test recordings. Run it once per rerun-sdk version to cover:

    pip install rerun-sdk==<version> pillow
    python generate.py scene_<version>.rrd [second.rrd [late.rrd]]

The tests compare against the values logged here.
"""

import sys

import numpy as np
import rerun as rr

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


write_scene(sys.argv[1])
if len(sys.argv) > 2:
    write_second(sys.argv[2])
if len(sys.argv) > 3:
    write_late(sys.argv[3])
