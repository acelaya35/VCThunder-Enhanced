/* arctic_mods.c -- [mods] textures for Arctic Thunder: its .wms files, edited.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Arctic keeps every texture as a loose .wms file, and every file the game
 * opens is routed through arctic_fs.c. `extract` writes each as NAME.png
 * under <mods_dir>\arctic; one edited since (mods_files.c) is converted
 * back into a .wms of the original's own size, format and levels -- a YIQ
 * texture matched against the original's own NCC table -- the first time the
 * game opens that texture, written under <mods_dir>\arctic\_converted, and
 * the open is pointed there. An edit at 2, 4 or 8 times the size reaches the
 * game averaged down and the GPU renderer as the full picture, as for the
 * other titles.
 *
 * The engine loops are .wav files the game opens by name (englow1.WAV and
 * the rest; the .snd copies beside them are never opened), 16-bit mono at
 * 15625 Hz. An edited NAME.wav, of any rate, mono or stereo 16-bit, is
 * converted to that and served the same way.
 */
#include "vcthunder.h"
#include "asset_codec.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARCTIC_SND_RATE 15625u

typedef struct {
    char name[64];                      /* .wms or .wav file name, lower    */
    char png[MAX_PATH];                 /* the edited .png or .wav          */
    char done[MAX_PATH];                /* the converted file, once made   */
    int  tried;
} am_tex_t;

static CRITICAL_SECTION s_cs;
static int       s_ready;
static am_tex_t *s_tex;
static unsigned  s_ntex, s_cap;
static char      s_root[MAX_PATH];      /* <mods_dir>\arctic, absolute     */

static int fits(char *out, size_t sz, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static int fits(char *out, size_t sz, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(out, sz, fmt, ap);
    va_end(ap);
    return n >= 0 && (size_t)n < sz;
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s + 32);
}

static int visit(void *ctx, const char *path, const char *name)
{
    size_t len = strlen(name);
    const char *ext = ctx ? ".wav" : ".wms";
    am_tex_t *e;

    if (len < 5 || len - 4 + 4 >= sizeof s_tex->name)
        return 0;
    if (s_ntex == s_cap) {
        unsigned nc = s_cap ? s_cap * 2u : 64u;
        am_tex_t *g = (am_tex_t *)realloc(s_tex, nc * sizeof *g);
        if (!g)
            return 0;
        s_tex = g;
        s_cap = nc;
    }
    e = &s_tex[s_ntex];
    memset(e, 0, sizeof *e);
    memcpy(e->name, name, len - 4);
    memcpy(e->name + len - 4, ext, 5);
    lower(e->name);
    if (!fits(e->png, sizeof e->png, "%s", path))
        return 0;
    s_ntex++;
    return 1;
}

void arctic_mods_install(void)
{
    char rel[MAX_PATH];
    mods_manifest_t *man;
    unsigned unedited = 0;

    InitializeCriticalSection(&s_cs);
    s_ready = 1;
    if ((!g_cfg.mod_textures && !g_cfg.mod_sounds) ||
        !fits(rel, sizeof rel, "%s\\arctic", g_cfg.mods_dir) ||
        !GetFullPathNameA(rel, sizeof s_root, s_root, NULL))
        return;
    man = mods_manifest_load(s_root);
    if (g_cfg.mod_textures)
        mods_walk(s_root, ".png", man, visit, NULL, &unedited);
    if (g_cfg.mod_sounds) {
        unsigned u2 = 0;
        mods_walk(s_root, ".wav", man, visit, (void *)1, &u2);
        unedited += u2;
    }
    mods_manifest_free(man);
    LOGI("arctic mods: %u edited texture(s) and sound(s) under %s (%u "
         "unedited)", s_ntex, s_root, unedited);
}

static uint8_t *read_all(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p = NULL;
    long len;

    if (!f)
        return NULL;
    if (!fseek(f, 0, SEEK_END) && (len = ftell(f)) > 0 && len < (64L << 20) &&
        !fseek(f, 0, SEEK_SET) && (p = (uint8_t *)malloc((size_t)len)) != NULL) {
        if (fread(p, 1, (size_t)len, f) != (size_t)len) {
            free(p);
            p = NULL;
        } else {
            *n = (size_t)len;
        }
    }
    fclose(f);
    return p;
}

/* A k-times picture averaged down to w x h, in place of *rgba. */
static int fit(uint8_t **rgba, uint32_t pw, uint32_t ph, uint32_t w, uint32_t h)
{
    uint8_t *out;

    if (pw == w && ph == h)
        return 1;
    if (!w || !h || pw % w || ph % h || pw / w != ph / h)
        return 0;
    out = (uint8_t *)malloc((size_t)w * h * 4);
    if (!out)
        return 0;
    rgba_shrink(*rgba, pw, ph, out, w, h);
    free(*rgba);
    *rgba = out;
    return 1;
}

/* The converted file for e, from the game's own at orig. */
static int convert(am_tex_t *e, const char *orig)
{
    uint8_t *f = NULL, *png = NULL, *rgba = NULL, *hd = NULL;
    size_t fn = 0, pn = 0;
    uint32_t pw, ph, k = 0;
    tex_info_t t;
    char why[96] = "", dir[MAX_PATH];
    int ok = 0;

    if (!(f = read_all(orig, &fn)) || !wms_parse(f, fn, &t)) {
        LOGW("arctic mods: %s is not a texture this writes; %s unused", orig,
             e->png);
        goto out;
    }
    if (!(png = read_all(e->png, &pn)) ||
        !png_read(png, pn, &rgba, &pw, &ph, why, sizeof why)) {
        LOGW("arctic mods: %s: %s", e->png, why[0] ? why : "cannot read it");
        goto out;
    }
    for (k = 2; k <= 8; k *= 2)
        if (pw == t.w * k && ph == t.h * k && pw <= 2048 && ph <= 2048)
            break;
    if (k <= 8 && (hd = (uint8_t *)malloc((size_t)pw * ph * 4)) != NULL)
        memcpy(hd, rgba, (size_t)pw * ph * 4);
    if (!fit(&rgba, pw, ph, t.w, t.h)) {
        LOGW("arctic mods: %s is %ux%u; %s is %ux%u (or a whole multiple of "
             "it)", e->png, pw, ph, e->name, t.w, t.h);
        goto out;
    }
    if (!tex_encode(&t, f, fn, rgba, f + t.texel_off)) {
        LOGW("arctic mods: %s could not be converted", e->png);
        goto out;
    }
    if (hd) {
        uint64_t key = tex_hd_key(t.fmt, t.w, t.h, f + t.texel_off,
                                  (size_t)t.w * t.h * t.bpp);
        if (glide_set_hd_texture(key, hd, (int)pw, (int)ph))
            LOGI("arctic mods: %s drawn from its %ux%u picture", e->name, pw, ph);
    }
    if (!fits(dir, sizeof dir, "%s\\_converted", s_root) ||
        !fits(e->done, sizeof e->done, "%s\\%s", dir, e->name))
        goto out;
    CreateDirectoryA(dir, NULL);
    {
        FILE *o = fopen(e->done, "wb");
        ok = o && fwrite(f, 1, fn, o) == fn;
        if (o)
            fclose(o);
    }
    if (ok)
        LOGI("arctic mods: %s replaces %s (%ux%u, format %u, %u level(s))",
             e->png, e->name, t.w, t.h, t.fmt, t.levels);
out:
    if (!ok)
        e->done[0] = '\0';
    free(f);
    free(png);
    free(rgba);
    free(hd);
    return ok;
}

/* An edited engine loop: its WAV as 16-bit mono at 15625 Hz. */
static int convert_snd(am_tex_t *e)
{
    uint8_t *w = NULL;
    size_t wn = 0;
    uint32_t out_n = 0;
    int16_t *out = NULL;
    char dir[MAX_PATH];
    int ok = 0;

    if (!(w = read_all(e->png, &wn)) ||
        !(out = wav_to_mono16(w, wn, ARCTIC_SND_RATE, &out_n))) {
        LOGW("arctic mods: %s is not 16-bit PCM mono or stereo; unused", e->png);
        goto out;
    }
    if (!fits(dir, sizeof dir, "%s\\_converted", s_root) ||
        !fits(e->done, sizeof e->done, "%s\\%s", dir, e->name))
        goto out;
    CreateDirectoryA(dir, NULL);
    {
        abuf_t wav = { 0 };
        FILE *o;

        wav_write(&wav, out, out_n, ARCTIC_SND_RATE);
        o = wav.oom ? NULL : fopen(e->done, "wb");
        ok = o && fwrite(wav.p, 1, wav.n, o) == wav.n;
        if (o)
            fclose(o);
        abuf_free(&wav);
    }
    if (ok)
        LOGI("arctic mods: %s replaces %s (%u frames at %u Hz)", e->png,
             e->name, out_n, ARCTIC_SND_RATE);
out:
    if (!ok)
        e->done[0] = '\0';
    free(w);
    free(out);
    return ok;
}

/* ---- sound banks -------------------------------------------------------- */
/* A bank's sounds are whole WAVs back to back, and its playlists point into
 * it by offset, so nothing may move: an edited sound is converted to its
 * original's rate and laid over the original's samples, cut short or
 * padded with silence to the same length. */
#define AM_BANKS 32
#define AM_BANK_WAVS 512

typedef struct {
    char name[64];                      /* the .bnk file name, lower case   */
    char done[MAX_PATH];
    int  tried;
} am_bank_t;

static am_bank_t s_bank[AM_BANKS];
static unsigned  s_nbank;

/* "speechw_012.wav" for speechw.bnk: 12, else -1. */
static int bank_index(const char *wav_name, const char *bank_stem)
{
    size_t l = strlen(bank_stem);
    const char *p;
    char *end;
    long v;

    if (strncmp(wav_name, bank_stem, l) || wav_name[l] != '_')
        return -1;
    p = wav_name + l + 1;
    if (*p < '0' || *p > '9')
        return -1;
    v = strtol(p, &end, 10);
    return !strcmp(end, ".wav") ? (int)v : -1;
}

static int convert_bnk(am_bank_t *b, const char *orig)
{
    static uint32_t off[AM_BANK_WAVS], len[AM_BANK_WAVS];
    char stem[64], dir[MAX_PATH], *dot;
    uint8_t *f = NULL;
    size_t fn = 0;
    int n, used = 0, ok = 0;
    unsigned i;

    memcpy(stem, b->name, strlen(b->name) + 1);
    if ((dot = strrchr(stem, '.')) != NULL)
        *dot = '\0';
    if (!(f = read_all(orig, &fn)) ||
        (n = bnk_wavs(f, fn, off, len, AM_BANK_WAVS)) <= 0) {
        LOGW("arctic mods: %s is not a bank this reads; its edits unused", orig);
        goto out;
    }
    for (i = 0; i < s_ntex; i++) {
        int k = bank_index(s_tex[i].name, stem);
        uint32_t rate, ch, bits, frames = 0, want, j;
        size_t doff, dn;
        int16_t *pcm;
        uint8_t *slot;

        if (k < 0)
            continue;
        if (k >= n ||
            !wav_parse(f + off[k], len[k], &rate, &ch, &bits, &doff, &dn) ||
            bits != 16 || ch != 1) {
            LOGW("arctic mods: %s names no sound of %s", s_tex[i].png, b->name);
            continue;
        }
        {
            uint8_t *w;
            size_t wn = 0;
            w = read_all(s_tex[i].png, &wn);
            pcm = w ? wav_to_mono16(w, wn, rate, &frames) : NULL;
            free(w);
        }
        if (!pcm) {
            LOGW("arctic mods: %s is not 16-bit PCM mono or stereo; unused",
                 s_tex[i].png);
            continue;
        }
        slot = f + off[k] + doff;
        want = (uint32_t)(dn / 2);
        for (j = 0; j < want; j++) {
            int16_t v = j < frames ? pcm[j] : 0;
            slot[2 * j] = (uint8_t)v;
            slot[2 * j + 1] = (uint8_t)((uint16_t)v >> 8);
        }
        LOGI("arctic mods: %s replaces sound %d of %s (%u of its %u frames "
             "at %u Hz%s)", s_tex[i].png, k, b->name,
             frames < want ? frames : want, want, rate,
             frames > want ? "; the rest cut" : frames < want ? "; silence after" : "");
        free(pcm);
        used++;
    }
    if (!used)
        goto out;
    if (!fits(dir, sizeof dir, "%s\\_converted", s_root) ||
        !fits(b->done, sizeof b->done, "%s\\%s", dir, b->name))
        goto out;
    CreateDirectoryA(dir, NULL);
    {
        FILE *o = fopen(b->done, "wb");
        ok = o && fwrite(f, 1, fn, o) == fn;
        if (o)
            fclose(o);
    }
out:
    if (!ok)
        b->done[0] = '\0';
    free(f);
    return ok;
}

void arctic_mods_redirect(char *path, size_t cap)
{
    const char *base;
    char name[64];
    unsigned i;

    if (!s_ready || !s_ntex || !path)
        return;
    base = strrchr(path, '\\');
    if (strrchr(path, '/') > base)
        base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (strlen(base) >= sizeof name)
        return;
    memcpy(name, base, strlen(base) + 1);
    lower(name);
    {
        size_t l = strlen(name);

        if (l > 4 && !strcmp(name + l - 4, ".bnk")) {
            am_bank_t *b = NULL;

            EnterCriticalSection(&s_cs);
            for (i = 0; i < s_nbank; i++)
                if (!strcmp(s_bank[i].name, name))
                    b = &s_bank[i];
            if (!b && s_nbank < AM_BANKS) {
                b = &s_bank[s_nbank++];
                memset(b, 0, sizeof *b);
                memcpy(b->name, name, l + 1);
            }
            if (b && !b->tried) {
                b->tried = 1;
                convert_bnk(b, path);
            }
            LeaveCriticalSection(&s_cs);
            if (b && b->done[0] && strlen(b->done) < cap)
                memcpy(path, b->done, strlen(b->done) + 1);
            return;
        }
    }
    for (i = 0; i < s_ntex; i++) {
        am_tex_t *e = &s_tex[i];

        if (strcmp(e->name, name))
            continue;
        EnterCriticalSection(&s_cs);
        if (!e->tried) {
            size_t l = strlen(e->name);
            e->tried = 1;
            if (l > 4 && !strcmp(e->name + l - 4, ".wav"))
                convert_snd(e);
            else
                convert(e, path);
        }
        LeaveCriticalSection(&s_cs);
        if (e->done[0] && strlen(e->done) < cap)
            memcpy(path, e->done, strlen(e->done) + 1);
        return;
    }
}
