/* The terminals' channel (tag 20, reliable, prio 0; YRemote docs/design/tools.md "终端"): a viewer's terminals all on it,
 * each by the viewer's own number. The host runs only a shell from its own list (YR_MSG_TERM_SHELLS), never a command
 * line that came. What a shell writes is a stream of bytes counted from its start; the viewer says how far it has taken
 * it in (ACK), and with YR_TERM_WINDOW not taken in the shell is not read further. A terminal outlives its connection:
 * the 32 bytes OPENED gave bring it back (OPEN with `again`), the bytes since then sent again while they are kept. */
#ifndef YR_TERM_PROTO_H
#define YR_TERM_PROTO_H

#include "yremote/proto/msg.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define YR_TERMS_MAX 4                  /* of one viewer */
#define YR_TERM_TOKEN 32
#define YR_TERM_WINDOW (256u << 10)     /* sent and not taken in; then the shell waits */
#define YR_TERM_DATA_MAX (32u << 10)    /* one DATA's bytes */
#define YR_TERM_SHELLS_MAX 24
#define YR_TERM_SHELL_NAME 512
#define YR_TERM_COLS_MAX 1000
#define YR_TERM_ROWS_MAX 500

enum {   /* (msg.h: 48 .. 55) */
    YR_MSG_TERM_OPEN = 48,              /* viewer -> host: yr_term_open */
    YR_MSG_TERM_OPENED = 49,            /* host -> viewer: yr_term_opened */
    YR_MSG_TERM_DATA = 50,              /* either: u32 term, u64 its place in the stream (the viewer's: 0), bytes */
    YR_MSG_TERM_ACK = 51,               /* viewer -> host: u32 term, u64 taken in up to here */
    YR_MSG_TERM_SIZE = 52,              /* viewer -> host: u32 term, u16 columns, u16 rows */
    YR_MSG_TERM_CLOSE = 53,             /* viewer -> host: u32 term: hung up */
    YR_MSG_TERM_EXIT = 54,              /* host -> viewer: u32 term, i32 its shell's exit status; after its last byte */
    YR_MSG_TERM_SHELLS = 55             /* host -> viewer, first, and when it changes: yr_term_shells */
};

enum { YR_TS_OK = 0, YR_TS_START /* the shell would not start */, YR_TS_MANY, YR_TS_GONE /* `again`: no such terminal any more */,
       YR_TS_LOCKED, YR_TS_END };

typedef struct {
    uint32_t term;                      /* not 0 */
    uint16_t cols, rows;
    uint8_t shell;                      /* an index into the host's list */
    bool again;                         /* that one, not a new one: */
    uint64_t have;                      /* what the viewer has of its stream */
    uint8_t token[YR_TERM_TOKEN];
} yr_term_open;
typedef struct {
    uint32_t term;
    uint8_t status;                     /* YR_TS_* */
    uint64_t from;                      /* where the next DATA begins: past what the viewer had, some is lost */
    uint8_t token[YR_TERM_TOKEN];
} yr_term_opened;
typedef struct { uint32_t term; uint64_t at; const uint8_t *data; size_t len; } yr_term_data;   /* data lent */
typedef struct {
    bool locked;                        /* the person's screen: nothing typed is taken, no new one opened */
    int n;
    char name[YR_TERM_SHELLS_MAX][YR_TERM_SHELL_NAME + 1];   /* the host's own paths, the default first */
} yr_term_shells;

/* each the whole message's length, 0 when it does not fit */
size_t yr_term_open_put(uint8_t *out, size_t cap, const yr_term_open *o);
bool yr_term_open_get(const yr_msg *m, yr_term_open *o);
size_t yr_term_opened_put(uint8_t *out, size_t cap, const yr_term_opened *o);
bool yr_term_opened_get(const yr_msg *m, yr_term_opened *o);
size_t yr_term_data_put(uint8_t *out, size_t cap, const yr_term_data *d);
bool yr_term_data_get(const yr_msg *m, yr_term_data *d);
size_t yr_term_ack_put(uint8_t *out, size_t cap, uint32_t term, uint64_t to);
bool yr_term_ack_get(const yr_msg *m, uint32_t *term, uint64_t *to);
size_t yr_term_size_put(uint8_t *out, size_t cap, uint32_t term, int cols, int rows);
bool yr_term_size_get(const yr_msg *m, uint32_t *term, int *cols, int *rows);   /* held to 1 .. the most */
size_t yr_term_close_put(uint8_t *out, size_t cap, uint32_t term);
bool yr_term_close_get(const yr_msg *m, uint32_t *term);
size_t yr_term_exit_put(uint8_t *out, size_t cap, uint32_t term, int32_t status);
bool yr_term_exit_get(const yr_msg *m, uint32_t *term, int32_t *status);
size_t yr_term_shells_put(uint8_t *out, size_t cap, const yr_term_shells *s);
bool yr_term_shells_get(const yr_msg *m, yr_term_shells *s);

#endif
