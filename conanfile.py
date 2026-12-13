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
        # FTS5 is the search engine (02 §5); a sqlite3 build without it cannot start (01 §3.3).
        self.options["sqlite3"].enable_fts5 = True

    def layout(self):
        cmake_layout(self, build_folder=".")

    def generate(self):
        CMakeDeps(self).generate()

        toolchain = CMakeToolchain(self)
        # Conan presets would otherwise land in <source>/CMakeUserPresets.json and shadow the
        # project presets of the same name. Keep them inside the ignored build tree.
        toolchain.user_presets_path = "build/conan-presets"
        toolchain.cache_variables["CMAKE_EXPORT_COMPILE_COMMANDS"] = True
        toolchain.generate()
