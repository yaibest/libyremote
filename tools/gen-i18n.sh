#!/bin/bash
# The control page's words (src/yremote/ui/locales/<tag>/desk.ftl) as YKit's i18n tables (its tools/gen-i18n.py, from
# the shared libraries' folder: YREMOTE_DEPS_DIR, default the folder around this library):
#   tools/gen-i18n.sh            src/yremote/ui/desk_ids.h and desk_table.c made again (after changing a .ftl)
#   tools/gen-i18n.sh --check    fails when they are not what the .ftl files make (tests/run.sh)
set -eu
cd "$(dirname "$0")/.."
DEPS=${YREMOTE_DEPS_DIR:-$(cd .. && pwd)}
exec python3 -I "$DEPS/ykit/tools/gen-i18n.py" --src src/yremote/ui/locales --ids src/yremote/ui/desk_ids.h \
    --table src/yremote/ui/desk_table.c --name yremote_desk --prefix YRD_ --include yremote/ui/desk_ids.h "$@"
