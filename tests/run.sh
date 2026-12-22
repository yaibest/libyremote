#!/bin/bash
# libyremote's automatic tests: the layering check, the unit tests (ASan/UBSan), the fuzz seeds. Built on its own: the
# shared libraries from YREMOTE_DEPS_DIR (default: the folder around it, a program's third_party/). The program's
# end-to-end checks (YRemote's tools/lab/*-check.sh) are the program's. Usage: tests/run.sh
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
tools/check-deps.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DYREMOTE_ASAN=ON ${YREMOTE_DEPS_DIR:+-DYREMOTE_DEPS_DIR="$YREMOTE_DEPS_DIR"} >/dev/null
cmake --build build -j8 >/dev/null
build/yremote_unit
tools/fuzz.sh replay
echo "libyremote ok"
