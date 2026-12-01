/* hd.c -- HD replacements for the textures a game downloads.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The host (VCThunder.dll) knows which textures a player has redrawn larger
 * than the game holds them; this provider knows only texture memory. They
 * meet on content: the host registers, for each, the key of the texels the
 * GAME will download at its largest level (vgl_hd_key over the format, the
 * level's size and its bytes, which are what the host itself gives the game),
 * with the larger picture. The GPU backend hashes a texture's largest level
 * when it first meets it and, on a match, samples the larger picture instead:
 * same coordinates, more texels. Nothing about the game's own texture memory
 * changes, so the CPU renderer and every capture still see the original.
 *
 * Append-only and fixed in size, so the render thread reads it without a
 * lock while the host is still adding to it: an entry is complete before the
 * count that publishes it moves.
 */
#include "vgl.h"
#include "vcglide.h"

#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define VGL_HD_MAX 4096

static vgl_hd_t      s_hd[VGL_HD_MAX];
static volatile LONG s_hd_count;

uint64_t vgl_hd_key(int format, int w, int h, const uint8_t *texels,
                    size_t bytes)
{
    uint32_t head[3];
    const uint8_t *p = (const uint8_t *)head;
    uint64_t k = 14695981039346656037ULL;
    size_t i;

    head[0] = (uint32_t)format;
    head[1] = (uint32_t)w;
    head[2] = (uint32_t)h;
    for (i = 0; i < sizeof head; i++) {
        k ^= p[i];
        k *= 1099511628211ULL;
    }
    for (i = 0; i < bytes; i++) {
        k ^= texels[i];
        k *= 1099511628211ULL;
    }
    return k;
}

unsigned vgl_hd_count(void)
{
    return (unsigned)InterlockedCompareExchange(&s_hd_count, 0, 0);
}

const vgl_hd_t *vgl_hd_find(uint64_t key)
{
    unsigned i, n = vgl_hd_count();

    for (i = 0; i < n; i++)
        if (s_hd[i].key == key)
            return &s_hd[i];
    return NULL;
}

/* key (its two halves, for a __stdcall export), and RGBA8 of w x h, both
 * powers of two. Copied, with a 2x2 box chain under it down to 1x1. */
int __stdcall vglSetHdTexture(uint32_t key_lo, uint32_t key_hi,
                              const void *rgba, int w, int h)
{
    vgl_hd_t *e;
    unsigned n = vgl_hd_count();
    int l, lw, lh;

    if (!rgba || w <= 0 || h <= 0 || w > 4096 || h > 4096 ||
        (w & (w - 1)) || (h & (h - 1)) || n >= VGL_HD_MAX)
        return 0;
    e = &s_hd[n];
    memset(e, 0, sizeof *e);
    e->key = (uint64_t)key_hi << 32 | key_lo;
    e->w = w;
    e->h = h;
    lw = w;
    lh = h;
    for (l = 0; l < VGL_HD_LEVELS; l++) {
        e->px[l] = (uint8_t *)malloc((size_t)lw * lh * 4);
        if (!e->px[l])
            goto fail;
        if (!l) {
            memcpy(e->px[0], rgba, (size_t)lw * lh * 4);
        } else {
            /* The level above, 2x2 (2x1 or 1x2 once a side is 1). */
            int pw = e->lw[l - 1], ph = e->lh[l - 1];
            int x, y, c;
            const uint8_t *s = e->px[l - 1];

            for (y = 0; y < lh; y++)
                for (x = 0; x < lw; x++)
                    for (c = 0; c < 4; c++) {
                        int x0 = x * pw / lw, y0 = y * ph / lh;
                        int x1 = pw > lw ? x0 + 1 : x0, y1 = ph > lh ? y0 + 1 : y0;
                        e->px[l][4 * (y * lw + x) + c] = (uint8_t)(
                            (s[4 * (y0 * pw + x0) + c] + s[4 * (y0 * pw + x1) + c] +
                             s[4 * (y1 * pw + x0) + c] + s[4 * (y1 * pw + x1) + c] +
                             2) / 4);
                    }
        }
        e->lw[l] = lw;
        e->lh[l] = lh;
        e->levels = l + 1;
        if (lw == 1 && lh == 1)
            break;
        lw = lw > 1 ? lw / 2 : 1;
        lh = lh > 1 ? lh / 2 : 1;
    }
    /* Complete: publish it. */
    InterlockedIncrement(&s_hd_count);
    vgl_log(0, "hd: texture %08lx%08lx registered at %dx%d", (unsigned long)key_hi,
            (unsigned long)key_lo, w, h);
    return 1;
fail:
    for (l = 0; l < VGL_HD_LEVELS; l++)
        free(e->px[l]);
    memset(e, 0, sizeof *e);
    return 0;
}

/* ---- material classes ---------------------------------------------------
 * What a texture is a picture of, as the host sorted it: water, a
 * waterfall, grass, sand or rock (VGL_MAT_*), for the effects that treat
 * each differently. Keyed as the HD pictures are, by the texels the game
 * downloads. An open-addressed table the host fills at startup; a slot's
 * class is written before its key is published. */
#define VGL_CLASS_SLOTS 16384

static volatile LONG64 s_class_key[VGL_CLASS_SLOTS];
static uint8_t         s_class[VGL_CLASS_SLOTS];
static volatile LONG   s_class_count;

int __stdcall vglSetMaterialClass(uint32_t key_lo, uint32_t key_hi, int cls)
{
    uint64_t key = (uint64_t)key_hi << 32 | key_lo;
    unsigned i, h;

    if (!key || cls <= 0 || cls >= VGL_MAT_COUNT)
        return 0;
    h = (unsigned)(key ^ key >> 29) & (VGL_CLASS_SLOTS - 1);
    for (i = 0; i < VGL_CLASS_SLOTS; i++, h = (h + 1) & (VGL_CLASS_SLOTS - 1)) {
        uint64_t k = (uint64_t)s_class_key[h];
        if (k == key) {
            s_class[h] = (uint8_t)cls;
            return 1;
        }
        if (!k) {
            s_class[h] = (uint8_t)cls;
            InterlockedExchange64(&s_class_key[h], (LONG64)key);
            InterlockedIncrement(&s_class_count);
            return 1;
        }
    }
    return 0;
}

unsigned vgl_class_count(void)
{
    return (unsigned)InterlockedCompareExchange(&s_class_count, 0, 0);
}

int vgl_class_find(uint64_t key)
{
    unsigned i, h;

    if (!key || !vgl_class_count())
        return 0;
    h = (unsigned)(key ^ key >> 29) & (VGL_CLASS_SLOTS - 1);
    for (i = 0; i < VGL_CLASS_SLOTS; i++, h = (h + 1) & (VGL_CLASS_SLOTS - 1)) {
        uint64_t k = (uint64_t)s_class_key[h];
        if (k == key)
            return s_class[h];
        if (!k)
            return 0;
    }
    return 0;
}
