/* (qr.h) */
#include "yremote/proto/qr.h"

#include <stdlib.h>
#include <string.h>

#define WORDS_MAX 581               /* version 14's codewords, all of them */
#define ECC_MAX 30

/* error correction M, by version: its codewords a block, and the blocks (the standard's table 9) */
static const uint8_t ECC[YR_QR_VERSION_MAX + 1] = { 0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24 };
static const uint8_t BLOCKS[YR_QR_VERSION_MAX + 1] = { 0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9 };

typedef struct { yr_qr *q; uint8_t fixed[YR_QR_SIZE_MAX][YR_QR_SIZE_MAX]; } board;

static int aligns(int version, int at[4]) {        /* the alignment patterns' centers, along either side */
    if (version == 1) return 0;
    int n = version / 7 + 2, last = 4 * version + 10, step = n == 2 ? 0 : (last - 6 + n - 2) / (n - 1);
    step += step & 1;
    for (int i = n - 1; i > 0; i--, last -= step) at[i] = last;
    at[0] = 6;
    return n;
}

static int words_of(int version) {                 /* the codewords that fit: the modules no pattern takes, over 8 */
    int bits = (16 * version + 128) * version + 64, n = version / 7 + 2;
    if (version >= 2) bits -= (25 * n - 10) * n - 55;
    if (version >= 7) bits -= 36;
    return bits / 8;
}

/* ---- Reed-Solomon over GF(256), x^8 + x^4 + x^3 + x^2 + 1 ---- */

static uint8_t mul(uint8_t a, uint8_t b) {
    int z = 0;
    for (int i = 7; i >= 0; i--) z = (z << 1) ^ ((z >> 7) * 0x11d) ^ ((b >> i & 1) * a);
    return (uint8_t)z;
}

static void divisor(int n, uint8_t *d) {
    memset(d, 0, (size_t)n);
    d[n - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < n; i++, root = mul(root, 2))
        for (int j = 0; j < n; j++) d[j] = (uint8_t)(mul(d[j], root) ^ (j + 1 < n ? d[j + 1] : 0));
}

static void remainder_of(const uint8_t *data, int len, const uint8_t *d, int n, uint8_t *r) {
    memset(r, 0, (size_t)n);
    for (int i = 0; i < len; i++) {
        uint8_t f = data[i] ^ r[0];
        memmove(r, r + 1, (size_t)n - 1);
        r[n - 1] = 0;
        for (int j = 0; j < n; j++) r[j] ^= mul(d[j], f);
    }
}

/* ---- the patterns ---- */

static void put(board *b, int x, int y, bool dark) {
    if (x < 0 || y < 0 || x >= b->q->size || y >= b->q->size) return;
    b->q->dark[y][x] = dark;
    b->fixed[y][x] = 1;
}

static void format_bits(board *b, int mask) {      /* (M is 00) */
    int data = mask, rem = data, s = b->q->size;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
    for (int i = 0; i < 15; i++) {
        bool on = bits >> i & 1;
        if (i < 6) put(b, 8, i, on);
        else if (i < 8) put(b, 8, i + 1, on);
        else if (i == 8) put(b, 7, 8, on);
        else put(b, 14 - i, 8, on);
        if (i < 8) put(b, s - 1 - i, 8, on);
        else put(b, 8, s - 15 + i, on);
    }
    put(b, 8, s - 8, true);
}

static void patterns(board *b, int version) {
    int s = b->q->size, at[4], n = aligns(version, at);
    for (int i = 0; i < s; i++) { put(b, 6, i, !(i & 1)); put(b, i, 6, !(i & 1)); }
    const int fx[3] = { 3, s - 4, 3 }, fy[3] = { 3, 3, s - 4 };
    for (int k = 0; k < 3; k++)
        for (int dy = -4; dy <= 4; dy++)
            for (int dx = -4; dx <= 4; dx++) {
                int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                put(b, fx[k] + dx, fy[k] + dy, d != 2 && d != 4);
            }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            if ((!i && !j) || (!i && j == n - 1) || (i == n - 1 && !j)) continue;   /* (a finder is there) */
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) put(b, at[i] + dx, at[j] + dy, (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) != 1);
        }
    format_bits(b, 0);                             /* (their places; written again with the mask) */
    if (version >= 7) {
        int rem = version;
        for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1f25);
        long bits = (long)version << 12 | rem;
        for (int i = 0; i < 18; i++) { put(b, s - 11 + i % 3, i / 3, bits >> i & 1); put(b, i / 3, s - 11 + i % 3, bits >> i & 1); }
    }
}

static bool masked(int mask, int x, int y) {
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

static void mask_over(board *b, int mask) {
    for (int y = 0; y < b->q->size; y++)
        for (int x = 0; x < b->q->size; x++) if (!b->fixed[y][x] && masked(mask, x, y)) b->q->dark[y][x] ^= 1;
}

static long penalty(const yr_qr *q) {
    static const uint8_t LIKE[2][11] = { { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 }, { 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1 } };   /* a finder's look */
    long p = 0, dark = 0;
    int s = q->size;
    for (int turn = 0; turn < 2; turn++)
        for (int i = 0; i < s; i++) {
#define AT(k) (turn ? q->dark[k][i] : q->dark[i][k])
            int run = 1;
            for (int k = 1; k <= s; k++) {
                if (k < s && AT(k) == AT(k - 1)) { run++; continue; }
                if (run >= 5) p += run - 2;
                run = 1;
            }
            for (int k = 0; k + 11 <= s; k++)
                for (int w = 0; w < 2; w++) {
                    int m = 0;
                    while (m < 11 && AT(k + m) == LIKE[w][m]) m++;
                    if (m == 11) p += 40;
                }
#undef AT
        }
    for (int y = 0; y < s; y++)
        for (int x = 0; x < s; x++) {
            dark += q->dark[y][x];
            if (x + 1 < s && y + 1 < s && q->dark[y][x] == q->dark[y][x + 1] && q->dark[y][x] == q->dark[y + 1][x] && q->dark[y][x] == q->dark[y + 1][x + 1]) p += 3;
        }
    long off = labs(dark * 20 - (long)s * s * 10) / ((long)s * s);   /* (each 5 % away from half) */
    return p + off * 10;
}

/* ---- */

static void bits_put(uint8_t *w, int *at, unsigned v, int n) {
    for (int i = n - 1; i >= 0; i--, ++*at) if (v >> i & 1) w[*at >> 3] |= (uint8_t)(0x80 >> (*at & 7));
}

bool yr_qr_make(const char *text, size_t len, yr_qr *q) {
    memset(q, 0, sizeof *q);
    int v = 1, room = 0;
    for (; v <= YR_QR_VERSION_MAX; v++) {
        room = words_of(v) - ECC[v] * BLOCKS[v];
        if (len <= (size_t)room && 4 + (v < 10 ? 8 : 16) + len * 8 <= (size_t)room * 8) break;
    }
    if (v > YR_QR_VERSION_MAX) return false;
    uint8_t data[WORDS_MAX] = { 0 }, all[WORDS_MAX], d[ECC_MAX], ecc[16][ECC_MAX];
    int at = 0;
    bits_put(data, &at, 4, 4);                     /* bytes */
    bits_put(data, &at, (unsigned)len, v < 10 ? 8 : 16);
    for (size_t i = 0; i < len; i++) bits_put(data, &at, (uint8_t)text[i], 8);
    at += room * 8 - at < 4 ? room * 8 - at : 4;
    int used = (at + 7) / 8;
    for (int i = used; i < room; i++) data[i] = (i - used) & 1 ? 0x11 : 0xec;

    /* the blocks (the later ones a byte longer), each with its own correction, dealt out one byte at a time */
    int words = words_of(v), nb = BLOCKS[v], ne = ECC[v], shorts = nb - words % nb, slen = words / nb - ne, n = 0;
    divisor(ne, d);
    const uint8_t *start[16];
    for (int i = 0, o = 0; i < nb; i++) {
        int l = slen + (i >= shorts);
        start[i] = data + o;
        remainder_of(data + o, l, d, ne, ecc[i]);
        o += l;
    }
    for (int k = 0; k <= slen; k++)
        for (int i = 0; i < nb; i++) if (k < slen || i >= shorts) all[n++] = start[i][k];
    for (int k = 0; k < ne; k++)
        for (int i = 0; i < nb; i++) all[n++] = ecc[i][k];

    board b = { q, { { 0 } } };
    q->size = 17 + 4 * v;
    patterns(&b, v);
    int i = 0;
    for (int right = q->size - 1; right >= 1; right -= 2) {   /* two columns at a time, up and down by turns */
        if (right == 6) right = 5;
        for (int k = 0; k < q->size; k++)
            for (int j = 0; j < 2; j++) {
                int x = right - j, y = (right + 1) & 2 ? k : q->size - 1 - k;
                if (b.fixed[y][x] || i >= n * 8) continue;
                q->dark[y][x] = all[i >> 3] >> (7 - (i & 7)) & 1;
                i++;
            }
    }
    int best = 0;
    long least = -1;
    for (int m = 0; m < 8; m++) {
        mask_over(&b, m);
        format_bits(&b, m);
        long p = penalty(q);
        if (least < 0 || p < least) { least = p; best = m; }
        mask_over(&b, m);
    }
    mask_over(&b, best);
    format_bits(&b, best);
    return true;
}
