/* A QR code (ISO/IEC 18004) of a short text: byte mode, error correction M, the smallest version that holds it, up to
 * YR_QR_VERSION_MAX. For the computer's "this computer" page (proto/invite.h). Pure. */
#ifndef YR_PROTO_QR_H
#define YR_PROTO_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_QR_VERSION_MAX 14                       /* 362 bytes: more than YR_INVITE_MAX; longer refused */
#define YR_QR_SIZE_MAX (17 + 4 * YR_QR_VERSION_MAX)

typedef struct {
    int size;                                      /* modules a side, 0 none; the 4 of light around it are the drawer's */
    uint8_t dark[YR_QR_SIZE_MAX][YR_QR_SIZE_MAX];  /* [row][column] */
} yr_qr;

bool yr_qr_make(const char *text, size_t len, yr_qr *q);

#endif
