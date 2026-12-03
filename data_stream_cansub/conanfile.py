import os
from conan import ConanFile


_SDK_VERSION = (
    open(os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, "SDK_VERSION"))
    .read()
    .strip()
)


class DataStreamCansubConan(ConanFile):
    name = "data_stream_cansub"
    version = "0"
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeDeps", "CMakeToolchain"
    # The CANsub frame decoder (CSS Electronics' C SDK) comes via CPM, DBC decoding through common/can_dbc.
    requires = (
        f"plotjuggler_sdk/{_SDK_VERSION}",
        "gtest/1.17.0",
        "nlohmann_json/3.12.0",
        "ixwebsocket/12.0.0",
    )
    default_options = {"*:shared": False}
