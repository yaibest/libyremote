#!/bin/bash
# The layers of src/yremote/ include only what is below them (CLAUDE.md "目录与分层"):
#   base < proto, os;  session: base proto os (+ libnpf);  host, viewer: base proto os session;  service: + host;
#   ui: base proto os viewer (+ CUI)
# Also: the library's own headers always with the yremote/ prefix (a bare "base/x.h" is ybase's); no YB_APP defined in
# the library (it is the program's); no bare snprintf (yb_snprintf: never a character cut in half); version.h's version
# is the CHANGELOG's newest. Prints what breaks a rule and exits 1.
cd "$(dirname "$0")/.."
status=0
allowed() {
    case $1 in
    base) echo "base" ;;
    proto) echo "base proto" ;;
    os) echo "base os" ;;
    session) echo "base proto os session" ;;
    host) echo "base proto os session host" ;;
    viewer) echo "base proto os session viewer" ;;
    service) echo "base proto os session host service" ;;
    ui) echo "base proto os viewer ui" ;;
    esac
}
for layer in base proto os session host viewer service ui; do
    [ -d "src/yremote/$layer" ] || continue
    ok=" $(allowed $layer) "
    while IFS= read -r line; do
        f=${line%%:*}
        inc=$(echo "$line" | sed -E 's/.*#include "yremote\/([^/"]+)\/.*/\1/')
        [ "$inc" = "$line" ] && continue
        case "$ok" in *" $inc "*) ;; *) echo "check-deps: $f includes yremote/$inc/ (a $layer file may include only:$ok)"; status=1 ;; esac
    done < <(grep -rn '#include "yremote/[a-z]*/' "src/yremote/$layer" 2>/dev/null)
    if [ "$layer" != ui ] && grep -rln '#include <cui/\|#include <ykit/' "src/yremote/$layer" >/dev/null 2>&1; then
        echo "check-deps: CUI outside src/yremote/ui: $(grep -rln '#include <cui/\|#include <ykit/' "src/yremote/$layer" | tr '\n' ' ')"; status=1
    fi
done
# a bare include of a name the library has (the yremote/ prefix forgotten: it would find ybase's, or nothing)
while IFS= read -r line; do
    h=$(echo "$line" | sed -E 's/.*#include "([a-z]+\/[A-Za-z0-9_]+\.h)".*/\1/')
    if [ -f "src/yremote/$h" ]; then echo "check-deps: ${line%%:*} includes \"$h\" without yremote/"; status=1; fi
done < <(grep -rn '#include "[a-z]*/[A-Za-z0-9_]*\.h"' src tests 2>/dev/null)
if grep -rn 'yb_app_info YB_APP' src; then echo "check-deps: YB_APP defined in the library (it is the program's)"; status=1; fi
if grep -rnE '(^|[^_a-z])snprintf\(' src --include=*.c --include=*.m --include=*.h | grep -v 'yb_snprintf\|vsnprintf'; then
    echo "check-deps: bare snprintf (use yb_snprintf)"; status=1
fi
v=$(sed -nE 's/^#define YREMOTE_LIB_VERSION_(MAJOR|MINOR|PATCH) +//p' src/yremote/version.h | paste -sd. -)
c=$(sed -n 's/^## \([0-9][0-9.]*\) .*/\1/p' CHANGELOG.md | head -1)
if [ -z "$v" ] || [ "$v" != "$c" ]; then echo "check-deps: src/yremote/version.h says $v, CHANGELOG.md's newest is $c"; status=1; fi
[ $status = 0 ] && echo "check-deps ok"
exit $status
