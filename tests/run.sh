#!/bin/bash
# libyremote's automatic tests: the layering check, the unit tests (ASan/UBSan), the fuzz seeds. Built on its own: the
# shared libraries from YREMOTE_DEPS_DIR (default: the folder around it, a program's third_party/; checked out alone,
# they are fetched first: tools/fetch-deps.sh). The program's end-to-end checks (YRemote's tools/lab/*-check.sh) are the
# program's.
# Usage: tests/run.sh [arguments of yremote_unit]    (-video_codec -video_rate -video_floor -video_colour -video_crowd: no hardware encoder here)
#   JOBS (8)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
tools/check-deps.sh
if [ -z "${YREMOTE_DEPS_DIR:-}" ] && [ ! -f ../ybase/CMakeLists.txt ]; then tools/fetch-deps.sh; fi
LOG=$(mktemp "${TMPDIR:-/tmp}/libyremote-build.XXXXXX")
trap 'rm -f "$LOG"' EXIT
quiet() { "$@" > "$LOG" 2>&1 || { tail -60 "$LOG"; echo "FAILED: $*"; exit 1; }; }
quiet cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DYREMOTE_ASAN=ON ${YREMOTE_DEPS_DIR:+-DYREMOTE_DEPS_DIR="$YREMOTE_DEPS_DIR"}
quiet cmake --build build -j"${JOBS:-8}"
build/yremote_unit "$@"
build/yremote_host_unit
[ "$(uname)" != Darwin ] || build/yremote_view_unit   # (an image is the system's: not on Linux)
tools/fuzz.sh replay
echo "libyremote ok"
