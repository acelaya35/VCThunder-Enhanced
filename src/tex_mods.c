/* tex_mods.c -- [mods] textures and models: Hydro Thunder's HT.R2, edited.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * `extract` writes every texture as <mods_dir>\hydro\...\NAME.png and every
 * model as NAME.obj, NAME being its HT.R2 directory name. Files edited since
 * then (mods_files.c) are given to the game as it reads HT.R2, so it loads
 * them through its own code and never knows:
 *
 *  - a texture keeps its size, so its new texels are laid over the old ones
 *    by file offset. An edit must be the texture's size, or a whole multiple
 *    of it, which is averaged down; every mip level is rebuilt from it.
 *  - a model changes size, so it is rebuilt (asset_codec.c's model_from_obj)
 *    and appended past the end of the file, and its 76-byte directory entry
 *    is laid over with the new offset, size and reference count. The game
 *    packs a directory entry's offset into 27 bits of 4-byte units, so
 *    anything up to 512 MB is addressable and the file is 179 MB.
 *
 * ReadFile and CloseHandle are bound here (win32_bind.c) for the handles
 * CreateFileA opened on HT.R2. A read is located by the file pointer, which
 * is how the C runtime the game links reads: synchronously, one handle per
 * open. A read that runs past the real end continues into the appended
 * models, and the pointer moves as if the file were that long.
 *
 * The files are found at startup, but decoded the first time the game
 * opens HT.R2, from the very file the game opened.
 */
#include "vcthunder.h"
#include "asset_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TM_HANDLES 8

typedef struct {
    char name[R2_NAME_LEN + 1];
    char path[MAX_PATH];
    int  model;                         /* an .obj, not a .png              */
} tm_png_t;

typedef struct {
    uint64_t off;
    uint32_t len;
    uint8_t *bytes;
} tm_overlay_t;

static CRITICAL_SECTION s_cs;
static int          s_ready;            /* install ran                      */
static int          s_built;            /* overlays made (or tried)         */
static tm_png_t    *s_png;
static unsigned     s_npng, s_cap;
static tm_overlay_t *s_ov;
static unsigned     s_nov;
static HANDLE       s_handles[TM_HANDLES];
static volatile LONG s_live;            /* any handle tracked               */
static uint8_t     *s_tail;             /* the appended models              */
static size_t       s_tail_n;
static uint64_t     s_real_end, s_tail_at;  /* the file's end; tail's start */

static int visit(void *ctx, const char *path, const char *name)
{
    size_t len = strlen(name);
    int model = ctx != NULL;

    if (len < 5 || len - 4 > R2_NAME_LEN)
        return 0;
    if (s_npng == s_cap) {
        unsigned nc = s_cap ? s_cap * 2u : 64u;
        tm_png_t *g = (tm_png_t *)realloc(s_png, nc * sizeof *g);
        if (!g)
            return 0;
        s_png = g;
        s_cap = nc;
    }
    memcpy(s_png[s_npng].name, name, len - 4);
    s_png[s_npng].name[len - 4] = '\0';
    s_png[s_npng].model = model;
    snprintf(s_png[s_npng].path, MAX_PATH, "%s", path);
    s_npng++;
    return 1;
}

void tex_mods_install(void)
{
    char root[MAX_PATH];
    mods_manifest_t *man;
    unsigned unedited = 0;

    InitializeCriticalSection(&s_cs);
    s_ready = 1;
    if ((!g_cfg.mod_textures && !g_cfg.mod_models) || strcmp(G->id, "hydro"))
        return;
    if (snprintf(root, sizeof root, "%s\\%s", g_cfg.mods_dir, G->id) >=
        (int)sizeof root)
        return;
    man = mods_manifest_load(root);
    if (g_cfg.mod_textures) {
        mods_walk(root, ".png", man, visit, NULL, &unedited);
        LOGI("texture mods: %u edited texture(s) under %s (%u unedited)",
             s_npng, root, unedited);
    }
    if (g_cfg.mod_models) {
        unsigned before = s_npng;
        mods_walk(root, ".obj", man, visit, (void *)1, &unedited);
        LOGI("model mods: %u edited model(s) under %s (%u unedited)",
             s_npng - before, root, unedited);
    }
    mods_manifest_free(man);
}

/* ---- building ----------------------------------------------------------- */
static uint8_t *read_at(HANDLE h, uint64_t off, size_t n)
{
    LARGE_INTEGER li;
    uint8_t *p = (uint8_t *)malloc(n ? n : 1);
    DWORD got = 0;

    li.QuadPart = (LONGLONG)off;
    if (!p || !SetFilePointerEx(h, li, NULL, FILE_BEGIN) ||
        !ReadFile(h, p, (DWORD)n, &got, NULL) || got != n) {
        free(p);
        return NULL;
    }
    return p;
}

static uint8_t *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p = NULL;
    long len;

    if (!f)
        return NULL;
    if (!fseek(f, 0, SEEK_END) && (len = ftell(f)) > 0 && len < (64L << 20) &&
        !fseek(f, 0, SEEK_SET) && (p = (uint8_t *)malloc((size_t)len)) != NULL &&
        fread(p, 1, (size_t)len, f) != (size_t)len) {
        free(p);
        p = NULL;
    }
    if (p)
        *n = (size_t)len;
    fclose(f);
    return p;
}

/* A k-times image averaged down to w x h, in place of *rgba. */
static int fit(uint8_t **rgba, uint32_t pw, uint32_t ph, uint32_t w, uint32_t h)
{
    uint32_t k = pw / w, x, y, c, i, j;
    uint8_t *out;

    if (pw == w && ph == h)
        return 1;
    if (!k || pw != w * k || ph != h * k)
        return 0;
    out = (uint8_t *)malloc((size_t)w * h * 4);
    if (!out)
        return 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            for (c = 0; c < 4; c++) {
                uint32_t sum = 0;
                for (j = 0; j < k; j++)
                    for (i = 0; i < k; i++)
                        sum += (*rgba)[4 * ((size_t)(y * k + j) * pw + x * k + i) + c];
                out[4 * ((size_t)y * w + x) + c] = (uint8_t)((sum + k * k / 2) / (k * k));
            }
    free(*rgba);
    *rgba = out;
    return 1;
}

static int ov_cmp(const void *a, const void *b)
{
    uint64_t x = ((const tm_overlay_t *)a)->off, y = ((const tm_overlay_t *)b)->off;
    return x < y ? -1 : x > y;
}

/* One edited model: rebuilt, appended to the tail, and its directory entry
 * pointed there. */
static int build_model(HANDLE h, const uint8_t *dir, uint32_t dir_off,
                       uint32_t count, const tm_png_t *src)
{
    r2_entry_t e;
    uint32_t i;
    uint8_t *obj = NULL, *text = NULL, *g;
    size_t tn = 0, on, img_n, at;
    model_built_t mb;
    char why[160] = "";
    int ok = 0;

    for (i = 0; i < count; i++) {
        r2_entry(dir + (size_t)i * R2_DIRENT_SIZE, &e);
        if (!_stricmp(e.name, src->name) && e.name[0] == 'G')
            break;
    }
    if (i == count) {
        LOGW("model mods: %s names no model in HT.R2; skipped", src->path);
        return 0;
    }
    on = (size_t)e.size + 4;
    /* The object, the reference count the game repeats after it, and the
     * references. */
    if (!(obj = read_at(h, e.off, on + 4 + (size_t)e.nref * R2_REF_SIZE)) ||
        !(text = read_file(src->path, &tn))) {
        LOGW("model mods: cannot read %s or its original; skipped", src->path);
        goto out;
    }
    if (!model_from_obj(obj, on, obj + on + 4, e.nref, (const char *)text, tn,
                        &mb, why, sizeof why)) {
        LOGW("model mods: %s: %s; skipped", src->path, why);
        goto out;
    }
    /* On disk: object, nref, references, then the name again. */
    img_n = mb.obj_n + 4 + (size_t)mb.nref * R2_REF_SIZE + R2_NAME_LEN;
    at = (s_tail_n + 3) & ~(size_t)3;
    if (s_tail_at + at + img_n >= (512ull << 20) ||
        !(g = (uint8_t *)realloc(s_tail, at + img_n))) {
        LOGW("model mods: no room for %s; skipped", src->path);
        model_built_free(&mb);
        goto out;
    }
    s_tail = g;
    memset(s_tail + s_tail_n, 0, at - s_tail_n);
    memcpy(s_tail + at, mb.obj, mb.obj_n);
    memcpy(s_tail + at + mb.obj_n, &mb.nref, 4);
    memcpy(s_tail + at + mb.obj_n + 4, mb.refs, (size_t)mb.nref * R2_REF_SIZE);
    memcpy(s_tail + at + img_n - R2_NAME_LEN,
           dir + (size_t)i * R2_DIRENT_SIZE + 12, R2_NAME_LEN);
    s_tail_n = at + img_n;
    {
        /* The entry: offset, size (less the object's own header) and
         * reference count; its name and the rest are untouched. */
        uint8_t *ent = (uint8_t *)malloc(12);
        uint32_t v[3];

        if (!ent) {
            model_built_free(&mb);
            goto out;
        }
        v[0] = (uint32_t)(s_tail_at + at);
        v[1] = (uint32_t)(mb.obj_n - 4);
        v[2] = mb.nref;
        memcpy(ent, v, 12);
        s_ov[s_nov].off = (uint64_t)dir_off + (uint64_t)i * R2_DIRENT_SIZE;
        s_ov[s_nov].len = 12;
        s_ov[s_nov].bytes = ent;
        s_nov++;
    }
    LOGI("model mods: %s replaces %s (%s)", src->path, e.name, why);
    model_built_free(&mb);
    ok = 1;
out:
    free(obj);
    free(text);
    return ok;
}

static void build(const char *r2_path)
{
    HANDLE h = CreateFileA(r2_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    uint8_t hdr[R2_HEADER_SIZE], *dir = NULL;
    uint32_t dir_off, count, i;
    DWORD got = 0;
    unsigned p, done = 0;

    if (h == INVALID_HANDLE_VALUE) {
        LOGW("texture mods: cannot open %s to read it; none used", r2_path);
        return;
    }
    if (!ReadFile(h, hdr, sizeof hdr, &got, NULL) || got != sizeof hdr ||
        !r2_header(hdr, sizeof hdr, &dir_off, &count) ||
        !(dir = read_at(h, dir_off, (size_t)count * R2_DIRENT_SIZE))) {
        LOGW("texture mods: %s is not an archive this reads; none used", r2_path);
        CloseHandle(h);
        return;
    }
    {
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(h, &sz)) {
            CloseHandle(h);
            free(dir);
            return;
        }
        s_real_end = (uint64_t)sz.QuadPart;
        s_tail_at = (s_real_end + 3) & ~3ull;
    }
    s_ov = (tm_overlay_t *)calloc(s_npng ? s_npng : 1, sizeof *s_ov);
    for (p = 0; s_ov && p < s_npng; p++) {
        r2_entry_t e;
        uint8_t *obj = NULL, *png = NULL, *rgba = NULL, *texels = NULL;
        size_t pn = 0;
        uint32_t pw, ph;
        tex_info_t t;
        char why[96] = "";

        if (s_png[p].model) {
            done += (unsigned)build_model(h, dir, dir_off, count, &s_png[p]);
            continue;
        }

        for (i = 0; i < count; i++) {
            r2_entry(dir + (size_t)i * R2_DIRENT_SIZE, &e);
            if (!_stricmp(e.name, s_png[p].name) &&
                (e.name[0] == 'T' || e.name[0] == 'M'))
                break;
        }
        if (i == count) {
            LOGW("texture mods: %s names no texture in HT.R2; skipped",
                 s_png[p].path);
            continue;
        }
        if (!(obj = read_at(h, e.off, (size_t)e.size + 4)) ||
            !tex_parse(obj, (size_t)e.size + 4, &t)) {
            LOGW("texture mods: %s's texture is not one this writes; skipped",
                 e.name);
        } else if (!(png = read_file(s_png[p].path, &pn)) ||
                   !png_read(png, pn, &rgba, &pw, &ph, why, sizeof why)) {
            LOGW("texture mods: %s: %s; skipped", s_png[p].path,
                 why[0] ? why : "cannot read it");
        } else if (!fit(&rgba, pw, ph, t.w, t.h)) {
            LOGW("texture mods: %s is %ux%u; %s is %ux%u (or a whole multiple "
                 "of it); skipped", s_png[p].path, pw, ph, e.name, t.w, t.h);
        } else if (!(texels = (uint8_t *)malloc(t.texel_bytes)) ||
                   !tex_encode(&t, obj, (size_t)e.size + 4, rgba, texels)) {
            LOGW("texture mods: %s could not be converted; skipped", e.name);
        } else {
            s_ov[s_nov].off = (uint64_t)e.off + t.texel_off;
            s_ov[s_nov].len = (uint32_t)t.texel_bytes;
            s_ov[s_nov].bytes = texels;
            texels = NULL;
            s_nov++;
            done++;
            LOGI("texture mods: %s replaces %s (%ux%u, format %u, %u level(s))",
                 s_png[p].path, e.name, t.w, t.h, t.fmt, t.levels);
        }
        free(obj);
        free(png);
        free(rgba);
        free(texels);
    }
    if (s_nov > 1)
        qsort(s_ov, s_nov, sizeof *s_ov, ov_cmp);
    free(dir);
    CloseHandle(h);
    LOGI("texture mods: %u of %u edited texture(s) and model(s) in use; %u KB "
         "of models appended", done, s_npng, (unsigned)(s_tail_n >> 10));
}

/* ---- the game's file calls ---------------------------------------------- */
static int is_r2(const char *path)
{
    size_t n = strlen(path);
    return n >= 5 && !_stricmp(path + n - 5, "HT.R2") &&
           (n == 5 || path[n - 6] == '\\' || path[n - 6] == '/');
}

void tex_mods_opened(const char *path, HANDLE h, DWORD access)
{
    int i;

    if (!s_ready || !s_npng || h == INVALID_HANDLE_VALUE ||
        (access & (GENERIC_WRITE | FILE_APPEND_DATA)) || !is_r2(path))
        return;
    EnterCriticalSection(&s_cs);
    if (!s_built) {
        s_built = 1;
        build(path);
    }
    if (s_nov || s_tail_n)
        for (i = 0; i < TM_HANDLES; i++)
            if (!s_handles[i]) {
                s_handles[i] = h;
                InterlockedIncrement(&s_live);
                break;
            }
    LeaveCriticalSection(&s_cs);
}

static int tracked(HANDLE h)
{
    int i;
    for (i = 0; i < TM_HANDLES; i++)
        if (s_handles[i] == h)
            return i;
    return -1;
}

void tex_mods_closed(HANDLE h)
{
    int i;

    if (!s_live)
        return;
    EnterCriticalSection(&s_cs);
    if ((i = tracked(h)) >= 0) {
        s_handles[i] = NULL;
        InterlockedDecrement(&s_live);
    }
    LeaveCriticalSection(&s_cs);
}

static void overlay(uint64_t start, uint8_t *buf, DWORD got)
{
    uint64_t end = start + got;
    unsigned lo = 0, hi = s_nov;

    /* The first overlay that ends after start. */
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (s_ov[mid].off + s_ov[mid].len <= start)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < s_nov && s_ov[lo].off < end; lo++) {
        uint64_t a = s_ov[lo].off > start ? s_ov[lo].off : start;
        uint64_t b = s_ov[lo].off + s_ov[lo].len < end ? s_ov[lo].off + s_ov[lo].len : end;

        if (a < b)
            memcpy(buf + (a - start), s_ov[lo].bytes + (a - s_ov[lo].off),
                   (size_t)(b - a));
    }
}

BOOL tex_mods_readfile(HANDLE h, void *buf, DWORD n, DWORD *got,
                       OVERLAPPED *ov)
{
    LARGE_INTEGER zero, pos;
    uint64_t start;
    DWORD real = 0;
    int mine = 0;
    BOOL ok;

    if (s_live) {
        EnterCriticalSection(&s_cs);
        mine = tracked(h) >= 0;
        LeaveCriticalSection(&s_cs);
    }
    if (!mine)
        return ReadFile(h, buf, n, got, ov);
    zero.QuadPart = 0;
    if (ov)
        start = (uint64_t)ov->OffsetHigh << 32 | ov->Offset;
    else if (SetFilePointerEx(h, zero, &pos, FILE_CURRENT))
        start = (uint64_t)pos.QuadPart;
    else
        return ReadFile(h, buf, n, got, ov);
    ok = ReadFile(h, buf, n, &real, ov);
    if (!ok)
        return ok;
    /* Past the real end: the appended models, as if the file went on. */
    if (real < n && s_tail_n && start + real >= s_real_end) {
        uint64_t at = start + real, end = start + n;
        uint64_t tail_end = s_tail_at + s_tail_n;

        if (end > tail_end)
            end = tail_end;
        while (at < end) {
            ((uint8_t *)buf)[at - start] =
                at < s_tail_at ? 0 : s_tail[at - s_tail_at];
            at++;
        }
        if (at > start + real) {
            real = (DWORD)(at - start);
            if (!ov) {
                LARGE_INTEGER to;
                to.QuadPart = (LONGLONG)at;
                SetFilePointerEx(h, to, NULL, FILE_BEGIN);
            }
        }
    }
    if (got)
        *got = real;
    if (real)
        overlay(start, (uint8_t *)buf, real);
    return ok;
}
