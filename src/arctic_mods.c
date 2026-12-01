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
 * A model file (.mif) is exported as one OBJ, with its textures' PNGs as
 * the MTL's maps; an edited OBJ or MTL rebuilds the models it names
 * (mif_from_obj). A material whose map_Kd is a PNG no game texture is named
 * after becomes a new texture of that name, made the first time the game
 * opens it.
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
    char name[64];                      /* .wms, .wav or .mif name, lower   */
    char png[MAX_PATH];                 /* the edited .png, .wav or .obj    */
    char done[MAX_PATH];                /* the converted file, once made   */
    int  tried;
    int  fresh;                         /* a new texture: no game file      */
    uint32_t w, h;                      /* its size, when fresh             */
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

static am_tex_t *add_entry(const char *name, const char *path)
{
    am_tex_t *e;
    unsigned i;

    if (strlen(name) >= sizeof s_tex->name || strlen(path) >= sizeof s_tex->png)
        return NULL;
    for (i = 0; i < s_ntex; i++)
        if (!_stricmp(s_tex[i].name, name))
            return &s_tex[i];
    if (s_ntex == s_cap) {
        unsigned nc = s_cap ? s_cap * 2u : 64u;
        am_tex_t *g = (am_tex_t *)realloc(s_tex, nc * sizeof *g);
        if (!g)
            return NULL;
        s_tex = g;
        s_cap = nc;
    }
    e = &s_tex[s_ntex++];
    memset(e, 0, sizeof *e);
    memcpy(e->name, name, strlen(name) + 1);
    lower(e->name);
    memcpy(e->png, path, strlen(path) + 1);
    return e;
}

/* ctx: the game file's extension. An MTL stands for its OBJ. */
static int visit(void *ctx, const char *path, const char *name)
{
    size_t len = strlen(name);
    char game[64], file[MAX_PATH];

    if (len < 5 || len - 4 + 4 >= sizeof game || !fits(file, sizeof file, "%s", path))
        return 0;
    memcpy(game, name, len - 4);
    memcpy(game + len - 4, (const char *)ctx, 5);
    if (!_stricmp(name + len - 4, ".mtl"))
        memcpy(file + strlen(file) - 4, ".obj", 5);
    return add_entry(game, file) != NULL;
}

void arctic_mods_install(void)
{
    char rel[MAX_PATH];
    mods_manifest_t *man;
    unsigned unedited = 0;

    InitializeCriticalSection(&s_cs);
    s_ready = 1;
    if ((!g_cfg.mod_textures && !g_cfg.mod_sounds && !g_cfg.mod_models) ||
        !fits(rel, sizeof rel, "%s\\arctic", g_cfg.mods_dir) ||
        !GetFullPathNameA(rel, sizeof s_root, s_root, NULL))
        return;
    man = mods_manifest_load(s_root);
    if (g_cfg.mod_textures)
        mods_walk(s_root, ".png", man, visit, (void *)".wms", &unedited);
    if (g_cfg.mod_sounds) {
        unsigned u2 = 0;
        mods_walk(s_root, ".wav", man, visit, (void *)".wav", &u2);
        unedited += u2;
    }
    if (g_cfg.mod_models) {
        unsigned u2 = 0, u3 = 0;
        mods_walk(s_root, ".obj", man, visit, (void *)".mif", &u2);
        mods_walk(s_root, ".mtl", man, visit, (void *)".mif", &u3);
        unedited += u2 + u3;
    }
    mods_manifest_free(man);
    LOGI("arctic mods: %u edited texture(s), sound(s) and model(s) under %s "
         "(%u unedited)", s_ntex, s_root, unedited);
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

/* A picture at another size: each output pixel the average of the input
 * pixels under it (or the nearest, where it is bigger). */
static uint8_t *resample(const uint8_t *in, uint32_t iw, uint32_t ih,
                         uint32_t ow, uint32_t oh)
{
    uint8_t *out = (uint8_t *)malloc((size_t)ow * oh * 4);
    uint32_t x, y;

    if (!out)
        return NULL;
    for (y = 0; y < oh; y++) {
        uint32_t y0 = (uint32_t)((uint64_t)y * ih / oh),
                 y1 = (uint32_t)((uint64_t)(y + 1) * ih / oh);
        if (y1 <= y0)
            y1 = y0 + 1;
        for (x = 0; x < ow; x++) {
            uint32_t x0 = (uint32_t)((uint64_t)x * iw / ow),
                     x1 = (uint32_t)((uint64_t)(x + 1) * iw / ow), xx, yy, c;
            uint64_t sum[4] = { 0, 0, 0, 0 }, cnt;
            if (x1 <= x0)
                x1 = x0 + 1;
            for (yy = y0; yy < y1; yy++)
                for (xx = x0; xx < x1; xx++)
                    for (c = 0; c < 4; c++)
                        sum[c] += in[((size_t)yy * iw + xx) * 4 + c];
            cnt = (uint64_t)(x1 - x0) * (y1 - y0);
            for (c = 0; c < 4; c++)
                out[((size_t)y * ow + x) * 4 + c] = (uint8_t)((sum[c] + cnt / 2) / cnt);
        }
    }
    return out;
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

    if (e->fresh) {
        abuf_t b = { 0 };
        if (!wms_blank(e->w, e->h, &b) || !wms_parse(b.p, b.n, &t)) {
            abuf_free(&b);
            goto out;
        }
        f = b.p;
        fn = b.n;
    } else if (!(f = read_all(orig, &fn)) || !wms_parse(f, fn, &t)) {
        LOGW("arctic mods: %s is not a texture this writes; %s unused", orig,
             e->png);
        goto out;
    }
    if (!(png = read_all(e->png, &pn)) ||
        !png_read(png, pn, &rgba, &pw, &ph, why, sizeof why)) {
        LOGW("arctic mods: %s: %s", e->png, why[0] ? why : "cannot read it");
        goto out;
    }
    /* A new texture's picture, of any size: resampled to its size, or to
     * 2, 4 or 8 times it for the GPU renderer when it is that big. */
    if (e->fresh && (pw % t.w || ph % t.h || pw / t.w != ph / t.h)) {
        uint32_t k2 = 1, nw, nh;
        uint8_t *r2;
        while (k2 < 8 && pw >= t.w * k2 * 2 && ph >= t.h * k2 * 2 &&
               t.w * k2 * 2 <= 2048 && t.h * k2 * 2 <= 2048)
            k2 *= 2;
        nw = t.w * k2;
        nh = t.h * k2;
        if (!(r2 = resample(rgba, pw, ph, nw, nh)))
            goto out;
        free(rgba);
        rgba = r2;
        pw = nw;
        ph = nh;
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

/* ---- models -------------------------------------------------------------- */
typedef struct {
    char game[MAX_PATH];                /* the folder the game's files are in */
    char objdir[MAX_PATH];              /* the edited OBJ's                  */
} am_mif_t;

/* A game texture's size, from its header. */
static int game_dims(const char *dir, const char *tex, uint32_t *w, uint32_t *h)
{
    char path[MAX_PATH];
    uint8_t head[40];
    FILE *f;
    int ok;

    if (!fits(path, sizeof path, "%s\\%s", dir, tex) || !(f = fopen(path, "rb")))
        return 0;
    ok = fread(head, 1, sizeof head, f) == sizeof head;
    fclose(f);
    if (!ok)
        return 0;
    *w = (uint32_t)head[16] | (uint32_t)head[17] << 8;
    *h = (uint32_t)head[20] | (uint32_t)head[21] << 8;
    return *w && *h && *w <= 256 && *h <= 256;
}

static int mif_dims(void *ctx, const char *tex, uint32_t *w, uint32_t *h)
{
    const am_mif_t *c = (const am_mif_t *)ctx;
    unsigned i;

    for (i = 0; i < s_ntex; i++)
        if (s_tex[i].fresh && !_stricmp(s_tex[i].name, tex)) {
            *w = s_tex[i].w;
            *h = s_tex[i].h;
            return 1;
        }
    return game_dims(c->game, tex, w, h);
}

/* A material's map that no game texture is named after: a new texture. */
static void mif_new_tex(void *ctx, const char *tex, const char *path)
{
    const am_mif_t *c = (const am_mif_t *)ctx;
    char abs[MAX_PATH], *p;
    uint32_t w, h, pw, ph;
    uint8_t *png, *rgba = NULL;
    size_t pn = 0;
    char why[96] = "";
    am_tex_t *e;

    if (game_dims(c->game, tex, &w, &h) || strlen(tex) >= 32)
        return;
    if (path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':')) {
        if (!fits(abs, sizeof abs, "%s", path))
            return;
    } else if (!fits(abs, sizeof abs, "%s\\%s", c->objdir, path)) {
        return;
    }
    for (p = abs; *p; p++)
        if (*p == '/')
            *p = '\\';
    if (!(png = read_all(abs, &pn)) ||
        !png_read(png, pn, &rgba, &pw, &ph, why, sizeof why)) {
        LOGW("arctic mods: new texture %s: %s: %s", tex, abs,
             why[0] ? why : "cannot read it");
        free(png);
        return;
    }
    free(png);
    free(rgba);
    wms_new_dims(pw, ph, &w, &h);
    if ((e = add_entry(tex, abs)) != NULL && !e->tried) {
        e->fresh = 1;
        e->w = w;
        e->h = h;
        LOGI("arctic mods: %s is new: %s, %ux%u", tex, abs, w, h);
    }
}

/* The converted .mif for entry k, from the game's own at orig. */
static int convert_mif(unsigned k, const char *orig)
{
    am_mif_t c;
    uint8_t *f = NULL, *obj = NULL, *mtl = NULL;
    size_t fn = 0, on = 0, mn = 0;
    char mtl_path[MAX_PATH], why[160], dir[MAX_PATH], done[MAX_PATH], name[64],
         png[MAX_PATH], *slash;
    abuf_t out = { 0 };
    int ok = 0;

    memcpy(name, s_tex[k].name, sizeof name);
    memcpy(png, s_tex[k].png, sizeof png);
    if (!fits(c.game, sizeof c.game, "%s", orig) || !fits(c.objdir, sizeof c.objdir, "%s", png))
        return 0;
    if ((slash = strrchr(c.game, '\\')) != NULL)
        *slash = '\0';
    if ((slash = strrchr(c.objdir, '\\')) != NULL)
        *slash = '\0';
    if (!(f = read_all(orig, &fn)) || !(obj = read_all(png, &on))) {
        LOGW("arctic mods: cannot read %s or %s", orig, png);
        goto out;
    }
    if (fits(mtl_path, sizeof mtl_path, "%s", png) && strlen(mtl_path) > 4) {
        memcpy(mtl_path + strlen(mtl_path) - 4, ".mtl", 5);
        mtl = read_all(mtl_path, &mn);
    }
    if (mtl)
        mtl_maps((const char *)mtl, mn, mif_new_tex, &c);
    if (!mif_from_obj(f, fn, (const char *)obj, on, mtl ? (const char *)mtl : "",
                      mn, mif_dims, &c, &out, why, sizeof why)) {
        LOGW("arctic mods: %s not used: %s", png, why);
        goto out;
    }
    if (!fits(dir, sizeof dir, "%s\\_converted", s_root) ||
        !fits(done, sizeof done, "%s\\%s", dir, name))
        goto out;
    CreateDirectoryA(dir, NULL);
    {
        FILE *o = fopen(done, "wb");
        ok = o && fwrite(out.p, 1, out.n, o) == out.n;
        if (o)
            fclose(o);
    }
    if (ok) {
        memcpy(s_tex[k].done, done, sizeof done);
        LOGI("arctic mods: %s rebuilds %s (%u models)", png, name,
             (unsigned)mif_models(out.p, out.n));
    }
out:
    abuf_free(&out);
    free(f);
    free(obj);
    free(mtl);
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
    EnterCriticalSection(&s_cs);
    /* A texture the game has not got, opened before the model that names
     * it: the edited models' MTLs say whether it is a new one. */
    {
        size_t l = strlen(name);
        if (l > 4 && !strcmp(name + l - 4, ".wms") &&
            GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES)
            for (i = 0; i < s_ntex; i++) {
                size_t l2 = strlen(s_tex[i].name);
                am_mif_t c;
                char mtl_path[MAX_PATH], *slash;
                uint8_t *mtl;
                size_t mn = 0;

                if (l2 <= 4 || strcmp(s_tex[i].name + l2 - 4, ".mif") ||
                    !fits(c.game, sizeof c.game, "%s", path) ||
                    !fits(c.objdir, sizeof c.objdir, "%s", s_tex[i].png) ||
                    !fits(mtl_path, sizeof mtl_path, "%s", s_tex[i].png))
                    continue;
                if ((slash = strrchr(c.game, '\\')) != NULL)
                    *slash = '\0';
                if ((slash = strrchr(c.objdir, '\\')) != NULL)
                    *slash = '\0';
                memcpy(mtl_path + strlen(mtl_path) - 4, ".mtl", 5);
                if ((mtl = read_all(mtl_path, &mn)) != NULL) {
                    mtl_maps((const char *)mtl, mn, mif_new_tex, &c);
                    free(mtl);
                }
            }
    }
    for (i = 0; i < s_ntex; i++) {
        size_t l = strlen(s_tex[i].name);

        if (strcmp(s_tex[i].name, name))
            continue;
        if (!s_tex[i].tried) {
            s_tex[i].tried = 1;
            if (l > 4 && !strcmp(s_tex[i].name + l - 4, ".wav"))
                convert_snd(&s_tex[i]);
            else if (l > 4 && !strcmp(s_tex[i].name + l - 4, ".mif"))
                convert_mif(i, path);       /* may add entries: s_tex moves */
            else
                convert(&s_tex[i], path);
        }
        if (s_tex[i].done[0] && strlen(s_tex[i].done) < cap)
            memcpy(path, s_tex[i].done, strlen(s_tex[i].done) + 1);
        break;
    }
    LeaveCriticalSection(&s_cs);
}
