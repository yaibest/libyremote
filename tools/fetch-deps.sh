#!/bin/bash
# libyremote's dependencies for a build of it alone (deps.lock) into build/deps/third_party: CUI, YKit, libnpf, ybase,
# and ycode's third_party/ (sparse: the vendored C libraries), laid out as a program's third_party/, so that
# cmake/deps.cmake finds them the same way. Already there at the right commit: nothing done.
# In a program's third_party/ this is not needed: libyremote uses the copies beside it.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/build/deps
T=$OUT/third_party
mkdir -p "$T"

clone_at() {   # clone_at <dir> <name in deps.lock> [sparse paths...]
    local dir=$1 url rev
    read -r url rev <<<"$(awk -v n="$2" '$1 == n { print $2, $3 }' "$ROOT/deps.lock")"
    shift 2
    if [ -f "$dir/.git/fetched" ] && [ "$(git -C "$dir" rev-parse HEAD)" = "$rev" ]; then return; fi
    for try in 1 2 3; do   # (the network fails at times)
        rm -rf "$dir"
        if git clone -q --filter=blob:none --no-checkout "$url" "$dir" &&
           { [ $# -eq 0 ] || git -C "$dir" sparse-checkout set --no-cone "$@"; } &&
           git -C "$dir" checkout -q "$rev"; then break; fi
        [ $try -lt 3 ] || return 1
        sleep $((try * 5))
    done
    touch "$dir/.git/fetched"   # (the checkout ended: one cut short is fetched again)
    echo "deps: $(basename "$dir") $rev"
}

pids=()
for d in cui ykit libnpf ybase; do clone_at "$T/$d" "$d" & pids+=($!); done
V=(libuv yyjson monocypher xz-embedded wuffs libghostty-vt)
P=()
for d in "${V[@]}"; do P+=("third_party/$d/"); done   # (no slash before it: Git Bash would make a Windows path of it)
clone_at "$OUT/ycode" ycode "${P[@]}" & pids+=($!)
for p in "${pids[@]}"; do wait "$p" || { echo "deps: a clone failed" >&2; exit 1; }; done
for d in "${V[@]}"; do
    case $(uname -s) in
    MINGW*|MSYS*) rm -rf "${T:?}/$d"; cp -R "$OUT/ycode/third_party/$d" "$T/$d" ;;   # (Git Bash: no links without rights)
    *) ln -sfn "../ycode/third_party/$d" "$T/$d" ;;
    esac
done
echo "deps: in $T"
