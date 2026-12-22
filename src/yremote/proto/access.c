#include "yremote/proto/access.h"

int yr_access_way(const yr_access_in *in) {
    if (in->grant_given || in->grant_only) return YR_WAY_GRANT;
    if (in->has_password) return in->owner && in->owner_free ? YR_WAY_OWNER : YR_WAY_PASSWORD;
    if (in->owner) return YR_WAY_OWNER;
    if (in->trusted) return YR_WAY_TRUSTED;
    return YR_WAY_ASK;
}
