# Builds the dependencies with the same minimum macOS and C++ standard as the app
# (see CMakeLists.txt).
include(default)

[settings]
os.version=15.0
compiler.cppstd=17
