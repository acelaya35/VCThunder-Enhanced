/* edl.c -- EDL1, the packing of the PC release's Hydro.fsd blocks.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Written from the format, which is DEFLATE's in all but its framing:
 *
 *   12 bytes: "EDL", a method byte (1), the packed size, the unpacked size.
 *   Then 32-bit little-endian words, read from bit 0 up. Blocks follow,
 *   each ended by one bit, 1 on the last:
 *     a bit 0: stored, a 15-bit count and that many 8-bit bytes;
 *     a bit 1: two Huffman tables, then codes. The literal/length table
 *       comes first, then the distance table; each is a 9-bit symbol
 *       count and, per symbol, a bit: 1 and a 4-bit code length, or 0
 *       and the length before it again (one running value for the whole
 *       stream, from 0). Codes are canonical, as DEFLATE's, read from
 *       their first bit. Symbols 0..255 are bytes, 256 ends the block,
 *       257..285 are DEFLATE's lengths and 0..29 its distances.
 */
#include "edl.h"

#include <string.h>

#define MAXBITS 15

typedef struct {
    const uint8_t *p, *end;
    uint64_t buf;                       /* bits not yet taken, from bit 0   */
    int have;
    int bad;
} bits_t;

static void fill(bits_t *b)
{
    while (b->have <= 32) {
        uint32_t w = 0;

        if (b->p + 4 <= b->end) {
            w = (uint32_t)b->p[0] | (uint32_t)b->p[1] << 8 |
                (uint32_t)b->p[2] << 16 | (uint32_t)b->p[3] << 24;
            b->p += 4;
        } else if (b->p < b->end) {
            int k = 0;

            while (b->p < b->end)
                w |= (uint32_t)*b->p++ << (8 * k++);
        } else {
            /* Past the end: zeros, and a reader that went too far. */
            if (b->have == 0)
                b->bad = 1;
        }
        b->buf |= (uint64_t)w << b->have;
        b->have += 32;
    }
}

static unsigned take(bits_t *b, int n)
{
    unsigned v;

    if (!n)
        return 0;
    if (b->have < n)
        fill(b);
    v = (unsigned)(b->buf & ((1ull << n) - 1));
    b->buf >>= n;
    b->have -= n;
    return v;
}

/* A canonical code: how many codes of each length, and the symbols in
 * code order. */
typedef struct {
    uint16_t count[MAXBITS + 1];
    uint16_t sym[512];
    int n;
} huff_t;

static int build(huff_t *h, const uint8_t *len, int n)
{
    int i, l, k = 0;

    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++)
        h->count[len[i]]++;
    for (l = 1; l <= MAXBITS; l++)
        for (i = 0; i < n; i++)
            if (len[i] == l)
                h->sym[k++] = (uint16_t)i;
    h->count[0] = 0;
    h->n = k;
    return k;
}

/* One symbol, its code read a bit at a time from its first bit. */
static int decode(bits_t *b, const huff_t *h)
{
    int code = 0, first = 0, index = 0, l;

    for (l = 1; l <= MAXBITS; l++) {
        int c = h->count[l];

        code |= (int)take(b, 1);
        if (code - first < c)
            return h->sym[index + (code - first)];
        index += c;
        first += c;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int read_table(bits_t *b, huff_t *h, unsigned *prev)
{
    uint8_t len[512];
    unsigned n = take(b, 9), i;

    for (i = 0; i < n; i++) {
        if (take(b, 1))
            *prev = take(b, 4);
        len[i] = (uint8_t)*prev;
    }
    return build(h, len, (int)n);
}

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
    67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
    5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
    769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13 };

long edl_unpack(const uint8_t *src, size_t n, uint8_t *dst, size_t cap)
{
    bits_t b;
    huff_t lit, dist;
    unsigned prev = 0;
    size_t out = 0, want;

    if (n < 12 || memcmp(src, "EDL", 3) || (src[3] & 0x0f) != 1)
        return -1;
    want = (size_t)src[8] | (size_t)src[9] << 8 | (size_t)src[10] << 16 |
           (size_t)src[11] << 24;
    if (want > cap)
        return -1;
    memset(&b, 0, sizeof b);
    b.p = src + 12;
    b.end = src + n;
    for (;;) {
        if (!take(&b, 1)) {
            unsigned k = take(&b, 15);

            if (out + k > cap)
                return -1;
            while (k--)
                dst[out++] = (uint8_t)take(&b, 8);
        } else {
            read_table(&b, &lit, &prev);
            read_table(&b, &dist, &prev);
            for (;;) {
                int s = decode(&b, &lit);

                if (s < 0 || b.bad)
                    return -1;
                if (s < 256) {
                    if (out >= cap)
                        return -1;
                    dst[out++] = (uint8_t)s;
                } else if (s == 256) {
                    break;
                } else {
                    unsigned l, d;
                    int ds;

                    s -= 257;
                    if (s >= 29)
                        return -1;
                    l = len_base[s] + take(&b, len_extra[s]);
                    ds = decode(&b, &dist);
                    if (ds < 0 || ds >= 30)
                        return -1;
                    d = dist_base[ds] + take(&b, dist_extra[ds]);
                    if (d > out || out + l > cap)
                        return -1;
                    while (l--) {
                        dst[out] = dst[out - d];
                        out++;
                    }
                }
            }
        }
        if (take(&b, 1) || b.bad)
            break;
    }
    return b.bad ? -1 : (long)out;
}
