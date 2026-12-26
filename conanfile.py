from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain, cmake_layout


class TideRecipe(ConanFile):
    name = "tide"
    version = "0.1.0"
    package_type = "application"
    license = "MIT"
    settings = "os", "arch", "compiler", "build_type"

    # Catch2 is a test-only requirement; it must not leak into tide_app.
    test_requires = "catch2/3.16.1"

    def requirements(self):
        self.requires("sqlite3/3.55.0")
        self.requires("libxml2/2.15.4")
        self.requires("lexbor/3.0.0")
        self.requires("spdlog/1.17.0")

    def configure(self):
        # Full-text search needs FTS5; the app cannot start without it.
        self.options["sqlite3"].enable_fts5 = True

    def layout(self):
        cmake_layout(self, build_folder=".")

    def generate(self):
        CMakeDeps(self).generate()

        toolchain = CMakeToolchain(self)
        # The project ships its own CMakePresets.json; do not let Conan generate more.
        toolchain.user_presets_path = False
        toolchain.generate()
