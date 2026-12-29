from conan import ConanFile
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy
import os


class OoxpressConan(ConanFile):
    name = "ooxpress"
    version = "0.1.3-alpha"
    description = "High-performance, self-contained, Zero-External C++20 library for ECMA-376 (.docx) documents"
    license = "MIT"
    url = "https://github.com/Masterhard1/ooxpress"
    homepage = "https://github.com/Masterhard1/ooxpress"
    topics = ("docx", "openxml", "ecma-376", "word", "document", "cpp20")
    package_type = "library"

    settings = "os", "arch", "compiler", "build_type"
    options = {
        "shared": [True, False],
        "fPIC": [True, False],
    }
    default_options = {
        "shared": False,
        "fPIC": True,
    }

    exports_sources = (
        "CMakeLists.txt",
        "cmake/*",
        "include/*",
        "src/*",
        "vendor/*",
        "LICENSE*",
        "README*",
        "CHANGELOG.md",
    )

    def config_options(self):
        if self.settings.os == "Windows":
            del self.options.fPIC

    def configure(self):
        if self.options.shared:
            self.options.rm_safe("fPIC")

    def layout(self):
        cmake_layout(self)

    def validate(self):
        if self.settings.compiler.get_safe("cppstd"):
            check_min_cppstd(self, 20)

    def generate(self):
        tc = CMakeToolchain(self)
        # The tests/, examples/, and benchmarks/ directories are not part of exports_sources —
        # the corresponding options must be disabled, otherwise cmake.configure() fails
        # on missing sources
        tc.variables["OOXPRESS_BUILD_TESTS"] = False
        tc.variables["OOXPRESS_BUILD_EXAMPLES"] = False
        tc.variables["OOXPRESS_BUILD_BENCHMARKS"] = False
        tc.variables["OOXPRESS_STRICT_WARNINGS"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        licenses = os.path.join(self.package_folder, "licenses")
        copy(
            self,
            pattern="LICENSE*",
            src=self.source_folder,
            dst=licenses,
        )
        # License texts of the vendored third-party libraries (vendor/pugixml, vendor/miniz)
        for dep in ("pugixml", "miniz"):
            copy(
                self,
                pattern="LICENSE*",
                src=os.path.join(self.source_folder, "vendor", dep),
                dst=os.path.join(licenses, dep),
            )
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "ooxpress")
        self.cpp_info.set_property("cmake_target_name", "ooxpress::ooxpress")
        self.cpp_info.set_property("pkg_config_name", "ooxpress")

        self.cpp_info.libs = ["ooxpress"]

        if self.options.shared:
            self.cpp_info.defines.append("OOXPRESS_SHARED_DEFINE")
        else:
            self.cpp_info.defines.append("OOXPRESS_STATIC_DEFINE")