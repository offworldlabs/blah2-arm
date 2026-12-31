#!/bin/bash
# Build retina-sdr-bridge as one universal (arm64 + x86_64) macOS binary.
# Usage: build.sh [--test] [build-dir] [-- <extra cmake configure args>]
#   --test     also run the stream test (ctest)
#   build-dir  default: build/ next to this script
# Example, offline: build.sh -- -DFETCHCONTENT_SOURCE_DIR_RAPIDJSON=$HOME/src/rapidjson

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
build_dir="$here/build"
run_test=0
cmake_args=()

while [ $# -gt 0 ]; do
    case "$1" in
        --test) run_test=1 ;;
        -h|--help) sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        --) shift; cmake_args=("$@"); break ;;
        -*) echo "build.sh: unknown option $1" >&2; exit 2 ;;
        *) build_dir=$1 ;;
    esac
    shift
done

cmake -S "$here" -B "$build_dir" ${cmake_args[@]+"${cmake_args[@]}"}
cmake --build "$build_dir" --parallel
if [ "$run_test" -eq 1 ]; then
    ctest --test-dir "$build_dir" --output-on-failure
fi
lipo -info "$build_dir/retina-sdr-bridge"
