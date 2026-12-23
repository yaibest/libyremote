#!/bin/bash
# Fuzzes the parsers of outside input (tests/fuzz). Usage:
#   tools/fuzz.sh [seconds per target] [target ...]    default 60 s, every target
#   tools/fuzz.sh replay                               only the seeds, once each
# libyremote built on its own (CMakeLists.txt: the shared libraries from YREMOTE_DEPS_DIR, by default the folder
# around it). Needs a clang with libFuzzer (Homebrew LLVM) for fuzzing; replay works with any clang. A crash stops it; keep the
# input as a seed in tests/fuzz/corpus/<target>/.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SECS=60
if [ "${1:-}" = replay ]; then SECS=0; shift; elif [[ "${1:-}" =~ ^[0-9]+$ ]]; then SECS=$1; shift; fi
TARGETS=("$@")
[ ${#TARGETS[@]} -eq 0 ] && TARGETS=(fuzz_msg fuzz_frame fuzz_input fuzz_caps fuzz_cursor fuzz_npipe fuzz_files fuzz_fs fuzz_audio fuzz_recent fuzz_lists fuzz_keymap fuzz_grant fuzz_upipe fuzz_record fuzz_term fuzz_fwd fuzz_mp4)
CC=${CC:-}
for c in /opt/homebrew/opt/llvm/bin/clang /usr/local/opt/llvm/bin/clang clang; do [ -z "$CC" ] && command -v "$c" >/dev/null && CC=$c; done
B=$ROOT/build-fuzz
cmake -S "$ROOT" -B "$B" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER="$CC" -DYREMOTE_FUZZ=ON -DYREMOTE_LIB_TESTS=OFF \
    ${YREMOTE_DEPS_DIR:+-DYREMOTE_DEPS_DIR="$YREMOTE_DEPS_DIR"} >/dev/null
cmake --build "$B" -j8 --target "${TARGETS[@]}" >/dev/null
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
for t in "${TARGETS[@]}"; do
    seeds=$ROOT/tests/fuzz/corpus/${t#fuzz_}
    work=$B/corpus/${t#fuzz_}
    mkdir -p "$work" "$seeds"
    bin=$B/fuzz/$t
    if [ "$SECS" = 0 ] || ! grep -q LLVMFuzzerRunDriver "$bin" 2>/dev/null; then
        echo "== $t: replay"
        if grep -q LLVMFuzzerRunDriver "$bin" 2>/dev/null; then "$bin" -runs=0 "$seeds" >/dev/null 2>&1 || { echo "FAILED $t"; exit 1; }
        else "$bin" "$seeds"/* >/dev/null 2>&1 || { echo "FAILED $t"; exit 1; }; fi
    else
        echo "== $t: $SECS s"
        (cd "$work" && "$bin" -max_total_time="$SECS" -max_len=200000 "$work" "$seeds" >"$work/log.txt" 2>&1) || { tail -30 "$work/log.txt"; echo "FAILED $t"; exit 1; }
        grep -E "^#[0-9]+ +DONE" "$work/log.txt" | tail -1
    fi
done
echo "fuzz ok"
