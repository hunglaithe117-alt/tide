#!/usr/bin/env bash
# Builds and runs tide_bench.
#
# Usage: scripts/run_bench.sh [--preset <name>] [--with-rules] [--with-extraction] [--json <file>] [tide_bench args...]
# Example:
#   scripts/run_bench.sh --preset conan-release --feeds 500 --articles 200000 --with-rules --with-extraction --json out/bench.json
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

preset="conan-release"
json_path=""
bench_args=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --preset)
      [[ $# -ge 2 && -n "$2" ]] || { echo "run_bench: --preset requires a value" >&2; exit 2; }
      preset="$2"
      shift 2
      ;;
    --preset=*)
      preset="${1#--preset=}"
      shift
      ;;
    --json)
      [[ $# -ge 2 && -n "$2" ]] || { echo "run_bench: --json requires a file path" >&2; exit 2; }
      json_path="$2"
      bench_args+=("--json" "$2")
      shift 2
      ;;
    --json=*)
      json_path="${1#--json=}"
      [[ -n "$json_path" ]] || { echo "run_bench: --json requires a file path" >&2; exit 2; }
      bench_args+=("$1")
      shift
      ;;
    --with-rules|--with-extraction)
      bench_args+=("$1")
      shift
      ;;
    *)
      bench_args+=("$1")
      shift
      ;;
  esac
done

case "$preset" in
  conan-release) build_dir="build/Release" ;;
  conan-debug)   build_dir="build/Debug" ;;
  conan-asan)    build_dir="build/Asan" ;;
  conan-tsan)    build_dir="build/Tsan" ;;
  fuzz)          build_dir="build/Fuzz" ;;
  *)
    echo "run_bench: unknown preset '$preset' (expected conan-release, conan-debug, conan-asan, conan-tsan, or fuzz)" >&2
    exit 2
    ;;
esac

if [[ "$preset" != "conan-release" ]]; then
  echo "run_bench: warning — preset '$preset' is not conan-release; budget numbers are only valid on release builds" >&2
fi

if [[ -n "$json_path" ]]; then
  mkdir -p "$(dirname "$json_path")"
fi

cmake --build --preset "$preset" --target tide_bench
export QT_QPA_PLATFORM=offscreen
exec "$build_dir/tests/tide_bench" ${bench_args[@]+"${bench_args[@]}"}
