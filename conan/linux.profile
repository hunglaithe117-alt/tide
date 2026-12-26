# Conan 2 profile for Tide on Linux.
# Run `conan profile detect` once per machine so Conan populates `default` with
# your detected compiler, compiler version, and CPU architecture.
#
# Standard settings targeted by Tide:
#   os=Linux
#   compiler=gcc               (or clang, inherited from `default`)
#   compiler.cppstd=17
#   compiler.libcxx=libstdc++11
#   build_type=Release         (override with `-s build_type=Debug` for debug builds)
#
# Explicit overrides (e.g. cross-compiling or containers):
#   arch=x86_64
#   # arch=aarch64
#   compiler=gcc
#   compiler.version=13
include(default)

[settings]
os=Linux
compiler.cppstd=17
compiler.libcxx=libstdc++11
build_type=Release
