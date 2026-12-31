/* The control page's words (yr_desk): YKit's i18n catalog kit_tr_yremote_desk, from src/yremote/ui/locales/<tag>/desk.ftl
 * (en-US the source, zh-CN) by tools/gen-i18n.sh (desk_ids.h, desk_table.c: generated, not edited). The language is the
 * program's (kit_tr_set_locale). A program may use these words too (a session's state in its own rows). */
#ifndef YR_DESK_WORDS_H
#define YR_DESK_WORDS_H

#include "yremote/ui/desk_ids.h"

#include <stddef.h>
#include <stdint.h>

void yr_desk_size_text(char *out, size_t cap, uint64_t bytes);   /* "1.2 MB" */

#define YRD_S(id) kit_tr(&kit_tr_yremote_desk, (id))
#define YRD_N__(...) ((int)(sizeof((const kit_targ[]){ __VA_ARGS__ }) / sizeof(kit_targ)))
#define YRD_F(out, cap, id, ...) kit_tr_fmt((out), (cap), &kit_tr_yremote_desk, (id), YRD_N__(__VA_ARGS__), (const kit_targ[]){ __VA_ARGS__ })

#endif
