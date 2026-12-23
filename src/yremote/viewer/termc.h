/* The viewer's side of the terminals (proto/term.h): opened, typed into, and brought back by their tokens when the
 * connection was broken. A part of the viewer (viewer.h's yr_viewer_term...): its engine's thread sends, no call waits.
 *
 * Bounds: YR_TERMS_MAX terminals; YR_TERMC_QUEUE bytes typed and not gone yet, past it refused; what the host sends is
 * bounded by what the program took in (yr_termc_ack). */
#ifndef YR_TERMC_H
#define YR_TERMC_H

#include "yremote/proto/term.h"

#define YR_TERMC_QUEUE (1u << 20)

enum { YR_TV_OPENED = 1,    /* it runs (again); lost: bytes of it are gone, what comes is its last ones: clear first */
       YR_TV_BYTES, YR_TV_EXIT /* status */, YR_TV_FAILED /* why: YR_TS_*, or YR_TC_* below; it is over */,
       YR_TV_LINK /* term 0: up or not: what is typed goes nowhere while it is not */,
       YR_TV_SHELLS /* term 0: the host's list */ };
enum { YR_TC_DENIED = 20, YR_TC_BUSY, YR_TC_UNAVAILABLE };
typedef struct {
    uint8_t kind, why;
    uint32_t term;
    bool lost, up;
    int status;
    const char *data;       /* lent for the call */
    size_t len;
    const yr_term_shells *shells;
} yr_term_ev;

typedef struct {
    int (*send)(void *u, uint32_t channel, const void *buf, size_t len);   /* 0, 1 full, -1 gone (yr_termc_pump's thread) */
    void (*wake)(void *u);                               /* yr_termc_pump soon */
    void (*event)(void *u, const yr_term_ev *e);         /* (libnpf's thread, or the pump's) */
    void *u;
} yr_termc_cfg;

typedef struct yr_termc yr_termc;
yr_termc *yr_termc_open(const yr_termc_cfg *c);
void yr_termc_free(yr_termc *t);
/* any thread */
uint32_t yr_termc_new(yr_termc *t, int cols, int rows, int shell);              /* its number, 0: YR_TERMS_MAX are open */
bool yr_termc_type(yr_termc *t, uint32_t term, const char *data, size_t len);   /* false: not sent (no link, too much) */
void yr_termc_size(yr_termc *t, uint32_t term, int cols, int rows);
void yr_termc_ack(yr_termc *t, uint32_t term, size_t n);                        /* n more of its bytes are taken in */
void yr_termc_end(yr_termc *t, uint32_t term);                                  /* 0: every one */
/* one that goes on over this viewer's end: what brings it back, and nothing more of it comes here (its events so far
 * are all of its stream up to have). false: none, or it never ran. adopt: its new number in another viewer's (0: no) */
typedef struct { uint8_t token[YR_TERM_TOKEN]; uint64_t have; int cols, rows; } yr_term_kept;
bool yr_termc_keep(yr_termc *t, uint32_t term, yr_term_kept *k);
uint32_t yr_termc_adopt(yr_termc *t, const yr_term_kept *k);
/* the channel */
void yr_termc_up(yr_termc *t, uint32_t channel);     /* on libnpf's thread, before its first byte */
void yr_termc_down(yr_termc *t, uint32_t channel);   /* (one that is not the present one: nothing) */
bool yr_termc_data(yr_termc *t, const void *buf, size_t len);   /* false: nonsense, to be closed */
void yr_termc_refused(yr_termc *t, uint8_t tool_why);           /* YR_TOOL_* */
bool yr_termc_wants(yr_termc *t);
void yr_termc_pump(yr_termc *t);

#endif
