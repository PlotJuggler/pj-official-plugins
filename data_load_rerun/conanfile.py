import os
from conan import ConanFile


_SDK_VERSION = (
    open(os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, "SDK_VERSION"))
    .read()
    .strip()
)


class DataLoadRerunConan(ConanFile):
    name = "data_load_rerun"
    version = "0"
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeDeps", "CMakeToolchain"
    requires = (
        f"plotjuggler_sdk/{_SDK_VERSION}",
        "gtest/1.18.0",
        "nlohmann_json/3.12.0",
        "arrow/26.0.1",
    )
    default_options = {
        "*:shared": False,
        "arrow/*:parquet": True,
        "arrow/*:with_snappy": True,
        # Rerun compresses chunks with lz4. The other options match data_load_parquet, to share its Arrow package.
        "arrow/*:with_lz4": True,
        "arrow/*:with_zstd": True,
        # mimalloc uses initial-exec TLS, making every .so linking it require static
        # TLS and fail to dlopen once the process's static-TLS surplus is exhausted.
        "arrow/*:with_mimalloc": False,
        "boost/*:without_test": True,
        "boost/*:without_cobalt": True,
    }
