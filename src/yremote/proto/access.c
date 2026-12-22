#include "yremote/proto/access.h"
#include "yremote/proto/caps.h"

int yr_access_way(const yr_access_in *in) {
    if (in->grant_given || in->grant_only) return YR_WAY_GRANT;
    if (in->has_password) return in->owner && in->owner_free ? YR_WAY_OWNER : YR_WAY_PASSWORD;
    if (in->owner) return YR_WAY_OWNER;
    if (in->trusted) return YR_WAY_TRUSTED;
    return YR_WAY_ASK;
}

unsigned yr_access_max(int way, const yr_access_conf *c, bool login) {
    const unsigned person = YR_PERM_VIEW | YR_PERM_CONTROL | YR_PERM_CLIP | YR_PERM_FILE | YR_PERM_AUDIO;
    switch (way) {
    case YR_WAY_GRANT:      /* (the grant says less) */
    case YR_WAY_PASSWORD:
    case YR_WAY_OWNER: return person | (login ? YR_PERM_LOGIN : 0) | (c->tools & YR_PERM_TOOLS);
    case YR_WAY_TRUSTED:
    case YR_WAY_ASK: return person;
    default: return 0;
    }
}
