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
 *
 * [graphics] bonus_tracks = always adds the console tracks the same way:
 * from the HT.R2 inside the player's own PC Hydro.fsd (pc_fsd.c), every
 * object of Catacomb (track letter D) and Castle Von Dandy (M), and the
 * shared ones only the PC has, are appended whole (an object names what
 * it refers to, so it needs no fixing) and given directory entries: the
 * PC's own entry, at its new offset, over the arcade's of the same name or
 * after its last.
 */
#include "vcthunder.h"
#include "asset_codec.h"
#include "pc_fsd.h"

#include <stdarg.h>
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
static const char  *s_r2_name;          /* HT.R2 or GD3.R2                  */
static int          s_ready;            /* install ran                      */
static int          s_built;            /* overlays made (or tried)         */
static int          s_pc;               /* bonus_tracks: merge the PC's     */
static unsigned     s_npc;              /* entries the PC's added           */
static int          s_pc_done;          /* the PC's objects are in place    */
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
    /* The titles whose assets are an R2 archive (asset_extract.c). */
    if (!strcmp(G->id, "hydro"))
        s_r2_name = "HT.R2";
    else if (!strcmp(G->id, "offroad"))
        s_r2_name = "GD3.R2";
    if (s_r2_name && !strcmp(G->id, "hydro") &&
        !_stricmp(g_cfg.bonus_tracks, "always")) {
        char fsd[MAX_PATH + 32];

        /* [paths] pc_hydro_fsd, or where the launcher's import puts it. */
        if (g_cfg.pc_hydro_fsd[0])
            snprintf(fsd, sizeof fsd, "%s", g_cfg.pc_hydro_fsd);
        else {
            /* In the game the data folder is the title's own (data\hydro);
             * the import put it beside that, in data\hydro_pc. */
            char top[MAX_PATH];
            char *slash;
            size_t n;

            snprintf(top, sizeof top, "%s", g_cfg.data_dir);
            n = strlen(top);
            while (n && (top[n - 1] == '\\' || top[n - 1] == '/'))
                top[--n] = 0;
            slash = strrchr(top, '\\');
            if (!slash)
                slash = strrchr(top, '/');
            if (!_stricmp(slash ? slash + 1 : top, G->id)) {
                if (slash)
                    *slash = 0;
                else
                    snprintf(top, sizeof top, ".");
            }
            snprintf(fsd, sizeof fsd, "%s\\hydro_pc\\Hydro.fsd", top);
        }
        if (pc_fsd_open(fsd))
            s_pc = 1;
        else
            LOGW("bonus_tracks: no PC Hydro Thunder at %s: import your "
                 "Hydro.fsd in the launcher (or drop it on VCThunder.exe); "
                 "no bonus tracks", fsd);
    }
    if (!s_r2_name || (!g_cfg.mod_textures && !g_cfg.mod_models))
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

/* An HD picture for a texture: hd is w*k x h*k RGBA for a power-of-two k
 * up to 8, texels the level-0 bytes the game will download. Logged; 0 when
 * it is not one the renderer takes. */
static int register_hd(const char *what, uint32_t fmt, uint32_t w, uint32_t h,
                       uint32_t bpp, const uint8_t *texels, const uint8_t *hd,
                       uint32_t hw, uint32_t hh)
{
    uint64_t key = tex_hd_key(fmt, w, h, texels, (size_t)w * h * bpp);

    if (!glide_set_hd_texture(key, hd, (int)hw, (int)hh)) {
        LOGW("texture mods: %s: the renderer took no %ux%u picture (it needs "
             "the GPU renderer and a vcglide.dll of this build)", what, hw, hh);
        return 0;
    }
    LOGI("texture mods: %s drawn from its %ux%u picture (the game holds %ux%u "
         "format %u, key %016llx)", what, hw, hh, w, h, fmt,
         (unsigned long long)key);
    return 1;
}

/* k when pw x ph is t's size times a power of two from 2 to 8, else 0. */
static uint32_t hd_factor(uint32_t pw, uint32_t ph, uint32_t w, uint32_t h)
{
    uint32_t k;
    for (k = 2; k <= 8; k *= 2)
        if (pw == w * k && ph == h * k && pw <= 2048 && ph <= 2048)
            return k;
    return 0;
}

static unsigned s_ov_cap;

/* snprintf that says whether it all fitted: a cut-off path is a wrong
 * file, so callers treat it as none. */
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

/* bytes is the overlay's from now on. */
static int add_overlay(uint64_t off, uint32_t len, uint8_t *bytes)
{
    if (s_nov == s_ov_cap) {
        unsigned nc = s_ov_cap ? s_ov_cap * 2u : 64u;
        tm_overlay_t *g = (tm_overlay_t *)realloc(s_ov, nc * sizeof *g);
        if (!g) {
            free(bytes);
            return 0;
        }
        s_ov = g;
        s_ov_cap = nc;
    }
    s_ov[s_nov].off = off;
    s_ov[s_nov].len = len;
    s_ov[s_nov].bytes = bytes;
    s_nov++;
    return 1;
}

/* An object as it sits on disk -- the object, the reference count again,
 * the references, the name again -- appended to the tail. Its offset in
 * the file the game sees, or 0. */
static uint64_t tail_append(const uint8_t *obj, size_t obj_n,
                            const uint8_t *refs, uint32_t nref,
                            const uint8_t name[R2_NAME_LEN])
{
    size_t img_n = obj_n + 4 + (size_t)nref * R2_REF_SIZE + R2_NAME_LEN;
    size_t at = (s_tail_n + 3) & ~(size_t)3;
    uint8_t *g;

    if (s_tail_at + at + img_n >= (512ull << 20) ||
        !(g = (uint8_t *)realloc(s_tail, at + img_n)))
        return 0;
    s_tail = g;
    memset(s_tail + s_tail_n, 0, at - s_tail_n);
    memcpy(s_tail + at, obj, obj_n);
    memcpy(s_tail + at + obj_n, &nref, 4);
    if (nref)
        memcpy(s_tail + at + obj_n + 4, refs, (size_t)nref * R2_REF_SIZE);
    memcpy(s_tail + at + img_n - R2_NAME_LEN, name, R2_NAME_LEN);
    s_tail_n = at + img_n;
    return s_tail_at + at;
}

/* ---- textures a model's own MTL adds ---------------------------------- */
typedef struct {
    char path[MAX_PATH];
    char name[R2_NAME_LEN + 1];
} tm_newtex_t;

static const uint8_t *s_dir;            /* during build() only              */
static uint32_t     s_dir_off, s_count;
static tm_newtex_t *s_newtex;
static unsigned     s_nnew, s_newtex_cap;
static int          s_tmpl_ent = -1;    /* a texture's entry, for the rest  */

static int dir_has(const char *name)
{
    uint32_t i;
    unsigned k;

    for (i = 0; i < s_count; i++) {
        r2_entry_t e;
        r2_entry(s_dir + (size_t)i * R2_DIRENT_SIZE, &e);
        if (!_stricmp(e.name, name))
            return 1;
    }
    for (k = 0; k < s_nnew; k++)
        if (!_stricmp(s_newtex[k].name, name))
            return 1;
    return 0;
}

/* The texture an MTL's map_Kd shows, as an HT.R2 name: the game's own when
 * the image is named after one of its textures (an exported PNG, or an edit
 * of one), else a new texture made from the image. 0, having said why. */
static int texture_for(const char *image, const char *model, char out[R2_NAME_LEN + 1])
{
    const char *base = strrchr(image, '\\'), *b2 = strrchr(image, '/');
    char stem[MAX_PATH], name[R2_NAME_LEN + 1];
    uint8_t *png = NULL, *rgba = NULL;
    size_t pn = 0, k;
    uint32_t w, h, tw, th, fmt;
    uint64_t hsh, at;
    abuf_t o = { 0 };
    char why[96] = "";
    unsigned j;
    uint8_t ent[R2_DIRENT_SIZE], *ov;
    uint8_t *hd_pending = NULL;
    uint32_t hd_w = 0, hd_h = 0;
    tex_info_t hd_ti;

    if (b2 > base)
        base = b2;
    base = base ? base + 1 : image;
    snprintf(stem, sizeof stem, "%s", base);
    stem[strcspn(stem, ".")] = '\0';
    if (strlen(stem) <= R2_NAME_LEN && dir_has(stem)) {
        r2_entry_t e;
        uint32_t i;
        for (i = 0; i < s_count; i++) {
            r2_entry(s_dir + (size_t)i * R2_DIRENT_SIZE, &e);
            if (!_stricmp(e.name, stem) && (e.name[0] == 'T' || e.name[0] == 'M')) {
                snprintf(out, R2_NAME_LEN + 1, "%s", e.name);
                return 1;
            }
        }
    }
    for (j = 0; j < s_nnew; j++)
        if (!_stricmp(s_newtex[j].path, image)) {
            snprintf(out, R2_NAME_LEN + 1, "%s", s_newtex[j].name);
            return 1;
        }
    if (s_tmpl_ent < 0) {
        LOGW("model mods: HT.R2 has no texture entry to copy; %s unused", image);
        return 0;
    }
    if (!(png = read_file(image, &pn)) ||
        !png_read(png, pn, &rgba, &w, &h, why, sizeof why) ||
        !tex_build(rgba, w, h, &o, &tw, &th, &fmt)) {
        LOGW("model mods: %s: %s (a texture must be a PNG)", image,
             why[0] ? why : "cannot read it");
        free(png);
        free(rgba);
        abuf_free(&o);
        return 0;
    }
    free(png);
    /* An image larger than the texture made from it is drawn at up to 8x. */
    {
        uint32_t f = 1;
        while (f < 8 && tw * f * 2 <= w && th * f * 2 <= h && tw * f * 2 <= 2048 &&
               th * f * 2 <= 2048)
            f *= 2;
        if (f > 1) {
            tex_info_t ti;
            uint8_t *big = (uint8_t *)malloc((size_t)tw * f * th * f * 4);
            if (big && tex_parse(o.p, o.n, &ti)) {
                rgba_shrink(rgba, w, h, big, tw * f, th * f);
                hd_pending = big;
                hd_w = tw * f;
                hd_h = th * f;
                hd_ti = ti;
                big = NULL;
            }
            free(big);
        }
    }
    free(rgba);
    /* M, the model's own two letters, X, and seven of the image's path:
     * a name the game's 6-bit directory can hold. */
    hsh = snd_key(image, strlen(image));
    do {
        snprintf(name, sizeof name, "M%c%cX%07llX", model[1], model[2],
                 (unsigned long long)(hsh & 0xfffffffull));
        hsh = hsh * 6364136223846793005ull + 1442695040888963407ull;
    } while (dir_has(name));
    for (k = 0; name[k]; k++)
        if (name[k] >= 'a' && name[k] <= 'z')
            name[k] = (char)(name[k] - 32);
    memset(ent, 0, sizeof ent);
    memcpy(ent + 12, name, strlen(name));
    at = tail_append(o.p, o.n, NULL, 0, ent + 12);
    if (!at) {
        abuf_free(&o);
        free(hd_pending);
        return 0;
    }
    /* Its directory entry, after the game's last one: offset, size, no
     * references, the name, and the rest copied from one of the game's. */
    memcpy(ent + 0x18, s_dir + (size_t)s_tmpl_ent * R2_DIRENT_SIZE + 0x18,
           R2_DIRENT_SIZE - 0x18);
    {
        uint32_t v[3] = { (uint32_t)at, (uint32_t)(o.n - 4), 0 };
        memcpy(ent, v, 12);
    }
    abuf_free(&o);
    if (!(ov = (uint8_t *)malloc(R2_DIRENT_SIZE))) {
        free(hd_pending);
        return 0;
    }
    memcpy(ov, ent, R2_DIRENT_SIZE);
    if (!add_overlay((uint64_t)s_dir_off + (uint64_t)(s_count + s_nnew) * R2_DIRENT_SIZE,
                     R2_DIRENT_SIZE, ov)) {
        free(hd_pending);
        return 0;
    }
    if (s_nnew == s_newtex_cap) {
        unsigned nc = s_newtex_cap ? s_newtex_cap * 2 : 16;
        tm_newtex_t *g = (tm_newtex_t *)realloc(s_newtex, nc * sizeof *g);
        if (!g) {
            free(hd_pending);
            return 0;
        }
        s_newtex = g;
        s_newtex_cap = nc;
    }
    fits(s_newtex[s_nnew].path, MAX_PATH, "%s", image);
    snprintf(s_newtex[s_nnew].name, R2_NAME_LEN + 1, "%s", name);
    s_nnew++;
    LOGI("model mods: %s becomes new texture %s (%ux%u, format %u)", image,
         name, tw, th, fmt);
    if (hd_pending) {
        /* The texels the game will download: the object's largest level, in
         * the tail where it was just appended. */
        const uint8_t *obj_in_tail = s_tail + (size_t)(at - s_tail_at);
        register_hd(name, hd_ti.fmt, hd_ti.w, hd_ti.h, hd_ti.bpp,
                    obj_in_tail + hd_ti.texel_off, hd_pending, hd_w, hd_h);
        free(hd_pending);
    }
    snprintf(out, R2_NAME_LEN + 1, "%s", name);
    return 1;
}

/* "m3_TBBMISSPL13" and the like: a material the model already has. */
static int own_material(const char *n)
{
    const char *p = n + 1;
    if (n[0] != 'm' || *p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9')
        p++;
    return *p == '_' || *p == '\0' || *p == '.';
}

/* The rest of a line from p, trimmed, into out. */
static void line_rest(const char *p, char *out, size_t sz)
{
    size_t n;
    while (*p == ' ' || *p == '\t')
        p++;
    n = strcspn(p, "\r\n");
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t'))
        n--;
    if (n >= sz)
        n = sz - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

#define TM_EXTRA 32

/* The materials an edited OBJ uses that its model does not have, each with
 * the texture its MTL gives it. Returns how many, or -1 having said why. */
static int new_materials(const char *obj_path, const char *text, size_t tn,
                         const char *model, model_newmat_t *nm,
                         char (*names)[128])
{
    char dir[MAX_PATH], mtl_path[MAX_PATH], line[MAX_PATH + 16], *slash;
    const char *p = text, *end = text + tn;
    uint8_t *mtl = NULL;
    size_t mn = 0;
    int n = 0, i;

    snprintf(dir, sizeof dir, "%s", obj_path);
    slash = strrchr(dir, '\\');
    if (slash)
        *slash = '\0';
    else
        snprintf(dir, sizeof dir, ".");
    mtl_path[0] = '\0';
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);

        if (len > 7 && !strncmp(p, "mtllib ", 7) && !mtl_path[0]) {
            line_rest(p + 7, line, sizeof line);
            if (!(line[0] && line[1] == ':'
                      ? fits(mtl_path, sizeof mtl_path, "%s", line)
                      : fits(mtl_path, sizeof mtl_path, "%s\\%s", dir, line)))
                mtl_path[0] = '\0';
        } else if (len > 7 && !strncmp(p, "usemtl ", 7)) {
            line_rest(p + 7, line, sizeof line);
            if (!own_material(line)) {
                for (i = 0; i < n; i++)
                    if (!strcmp(names[i], line))
                        break;
                if (i == n) {
                    if (n == TM_EXTRA) {
                        LOGW("model mods: %s uses more than %d new materials",
                             obj_path, TM_EXTRA);
                        return -1;
                    }
                    if (!fits(names[n], 128, "%s", line)) {
                        LOGW("model mods: %s: a material name is too long",
                             obj_path);
                        return -1;
                    }
                    nm[n].mtl = names[n];
                    nm[n].tex[0] = '\0';
                    n++;
                }
            }
        }
        p += len + (nl ? 1 : 0);
    }
    if (!n)
        return 0;
    if (!mtl_path[0] || !(mtl = read_file(mtl_path, &mn))) {
        LOGW("model mods: %s uses new materials but its MTL (%s) cannot be "
             "read", obj_path, mtl_path[0] ? mtl_path : "no mtllib line");
        return -1;
    }
    {
        /* newmtl NAME ... map_Kd IMAGE, relative to the MTL. */
        char cur[128] = "", mdir[MAX_PATH];
        const char *q = (const char *)mtl, *qe = q + mn;

        snprintf(mdir, sizeof mdir, "%s", mtl_path);
        if ((slash = strrchr(mdir, '\\')) != NULL || (slash = strrchr(mdir, '/')) != NULL)
            *slash = '\0';
        while (q < qe) {
            const char *nl = memchr(q, '\n', (size_t)(qe - q));
            size_t len = nl ? (size_t)(nl - q) : (size_t)(qe - q);
            const char *t = q;

            while (t < q + len && (*t == ' ' || *t == '\t'))
                t++;
            if (!strncmp(t, "newmtl ", 7)) {
                line_rest(t + 7, cur, sizeof cur);
            } else if (!strncmp(t, "map_Kd ", 7)) {
                char img[MAX_PATH], full[MAX_PATH], *c;
                const char *v = t + 7;

                /* Options first (-s 1 1 1, -bm 1...): skip to the path. */
                line_rest(v, img, sizeof img);
                while (img[0] == '-') {
                    char *sp = strchr(img, ' ');
                    if (!sp)
                        break;
                    memmove(img, sp + 1, strlen(sp + 1) + 1);
                    while (img[0] && img[0] != '-' && (img[0] == '.' ||
                           (img[0] >= '0' && img[0] <= '9'))) {
                        sp = strchr(img, ' ');
                        if (!sp)
                            break;
                        memmove(img, sp + 1, strlen(sp + 1) + 1);
                    }
                }
                for (c = img; *c; c++)
                    if (*c == '/')
                        *c = '\\';
                if (!(img[0] && img[1] == ':'
                          ? fits(full, sizeof full, "%s", img)
                          : fits(full, sizeof full, "%s\\%s", mdir, img)))
                    full[0] = '\0';
                for (i = 0; i < n; i++)
                    if (!strcmp(nm[i].mtl, cur) && !nm[i].tex[0] &&
                        !texture_for(full, model, nm[i].tex)) {
                        free(mtl);
                        return -1;
                    }
            }
            q += len + (nl ? 1 : 0);
        }
    }
    free(mtl);
    for (i = 0; i < n; i++)
        if (!nm[i].tex[0]) {
            LOGW("model mods: %s: material '%s' has no map_Kd image in %s",
                 obj_path, nm[i].mtl, mtl_path);
            return -1;
        }
    return n;
}

/* One edited model: rebuilt, appended to the tail, and its directory entry
 * pointed there. */
static int build_model(HANDLE h, const tm_png_t *src)
{
    r2_entry_t e;
    uint32_t i;
    uint8_t *obj = NULL, *text = NULL;
    size_t tn = 0, on;
    model_built_t mb;
    model_newmat_t nm[TM_EXTRA];
    static char nm_names[TM_EXTRA][128];
    char why[160] = "";
    int ok = 0, nnew;
    uint64_t at;

    for (i = 0; i < s_count; i++) {
        r2_entry(s_dir + (size_t)i * R2_DIRENT_SIZE, &e);
        if (!_stricmp(e.name, src->name) && e.name[0] == 'G')
            break;
    }
    if (i == s_count) {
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
    nnew = new_materials(src->path, (const char *)text, tn, e.name, nm, nm_names);
    if (nnew < 0) {
        LOGW("model mods: %s skipped", src->path);
        goto out;
    }
    if (!model_from_obj(obj, on, obj + on + 4, e.nref, (const char *)text, tn,
                        nm, (unsigned)nnew, &mb, why, sizeof why)) {
        LOGW("model mods: %s: %s; skipped", src->path, why);
        goto out;
    }
    at = tail_append(mb.obj, mb.obj_n, mb.refs, mb.nref,
                     s_dir + (size_t)i * R2_DIRENT_SIZE + 12);
    if (!at) {
        LOGW("model mods: no room for %s; skipped", src->path);
        model_built_free(&mb);
        goto out;
    }
    {
        /* The entry: offset, size (less the object's own header) and
         * reference count; its name and the rest are untouched. */
        uint8_t *ent = (uint8_t *)malloc(12);
        uint32_t v[3];

        v[0] = (uint32_t)at;
        v[1] = (uint32_t)(mb.obj_n - 4);
        v[2] = mb.nref;
        if (!ent || (memcpy(ent, v, 12),
                     !add_overlay((uint64_t)s_dir_off + (uint64_t)i * R2_DIRENT_SIZE,
                                  12, ent))) {
            model_built_free(&mb);
            goto out;
        }
    }
    LOGI("model mods: %s replaces %s (%s)", src->path, e.name, why);
    model_built_free(&mb);
    ok = 1;
out:
    free(obj);
    free(text);
    return ok;
}

/* ---- the PC release's console tracks (bonus_tracks) -------------------- */
#define PC_R2 "H:\\ART\\HT.R2"

/* What comes from the PC: Catacomb's and Castle Von Dandy's own objects,
 * and the shared ones the arcade lacks (not its two stand-in tracks, E and
 * F, copies of arcade ones). */
static int pc_wanted(const char *name, int in_arcade)
{
    if (strlen(name) < 2)
        return 0;
    if (name[1] == 'D' || name[1] == 'M')
        return 1;
    return !in_arcade && name[1] != 'E' && name[1] != 'F';
}

static int arcade_index(const char *name)
{
    uint32_t i;

    for (i = 0; i < s_count; i++) {
        r2_entry_t e;
        r2_entry(s_dir + (size_t)i * R2_DIRENT_SIZE, &e);
        if (!strcmp(e.name, name))
            return (int)i;
    }
    return -1;
}

/* The PC's loading banners (B?W....LS1.) are 640 x 132; the arcade draws
 * its own, 512 x 110, at a fixed size, so the PC's come out larger and
 * cut off. Each is resampled to the arcade's size, its 16-bit 1555
 * pixels averaged over the area each new one covers. The object: a word of
 * flags and size, the format (2), width, height, a word, the texels. */
#define LS_HEAD 20u
static int fit_banner(const char *name, uint8_t **img, size_t *n,
                      uint32_t *size)
{
    const uint32_t sw = 640, sh = 132, dw = 512, dh = 110;
    uint32_t w[5], x, y, nw;
    const uint8_t *src;
    uint8_t *out;
    size_t obj_old = LS_HEAD + (size_t)sw * sh * 2, obj_new, tail;

    if (strlen(name) != 11 || name[0] != 'B' || name[2] != 'W' ||
        strncmp(name + 7, "LS1", 3) || *n < obj_old)
        return 1;
    memcpy(w, *img, sizeof w);
    if (w[1] != 2 || w[2] != sw || w[3] != sh)
        return 1;
    obj_new = LS_HEAD + (size_t)dw * dh * 2;
    tail = *n - obj_old;
    if (!(out = (uint8_t *)malloc(obj_new + tail)))
        return 0;
    src = *img + LS_HEAD;
    for (y = 0; y < dh; y++)
        for (x = 0; x < dw; x++) {
            /* The source area [x0, x1) x [y0, y1), in source pixels. */
            float x0 = (float)x * sw / dw, x1 = (float)(x + 1) * sw / dw;
            float y0 = (float)y * sh / dh, y1 = (float)(y + 1) * sh / dh;
            float acc[4] = { 0, 0, 0, 0 }, wt = 0;
            uint32_t sx, sy;
            uint16_t px;

            for (sy = (uint32_t)y0; (float)sy < y1 && sy < sh; sy++) {
                float fy = ((float)sy + 1 < y1 ? (float)sy + 1 : y1) -
                           ((float)sy > y0 ? (float)sy : y0);

                for (sx = (uint32_t)x0; (float)sx < x1 && sx < sw; sx++) {
                    float fx = ((float)sx + 1 < x1 ? (float)sx + 1 : x1) -
                               ((float)sx > x0 ? (float)sx : x0);
                    uint16_t v = (uint16_t)(src[((size_t)sy * sw + sx) * 2] |
                                 src[((size_t)sy * sw + sx) * 2 + 1] << 8);

                    acc[0] += fx * fy * (float)((v >> 10) & 31);
                    acc[1] += fx * fy * (float)((v >> 5) & 31);
                    acc[2] += fx * fy * (float)(v & 31);
                    acc[3] += fx * fy * (float)(v >> 15);
                    wt += fx * fy;
                }
            }
            px = (uint16_t)((acc[3] / wt >= 0.5f ? 0x8000u : 0u) |
                            (uint16_t)(acc[0] / wt + 0.5f) << 10 |
                            (uint16_t)(acc[1] / wt + 0.5f) << 5 |
                            (uint16_t)(acc[2] / wt + 0.5f));
            out[LS_HEAD + ((size_t)y * dw + x) * 2] = (uint8_t)px;
            out[LS_HEAD + ((size_t)y * dw + x) * 2 + 1] = (uint8_t)(px >> 8);
        }
    nw = (uint32_t)(obj_new - 4);
    w[0] = (w[0] & 0xff000000u) | nw;
    w[2] = dw;
    w[3] = dh;
    memcpy(out, w, sizeof w);
    memcpy(out + obj_new, *img + obj_old, tail);
    free(*img);
    *img = out;
    *n = obj_new + tail;
    *size = nw;
    return 1;
}

/* A whole on-disk image appended: its offset in the file the game sees. */
static uint64_t tail_raw(const uint8_t *img, size_t n)
{
    size_t at = (s_tail_n + 3) & ~(size_t)3;
    uint8_t *g;

    if (s_tail_at + at + n >= (512ull << 20) ||
        !(g = (uint8_t *)realloc(s_tail, at + n)))
        return 0;
    s_tail = g;
    memset(s_tail + s_tail_n, 0, at - s_tail_n);
    memcpy(s_tail + at, img, n);
    s_tail_n = at + n;
    return s_tail_at + at;
}

static void merge_pc(void)
{
    uint8_t hdr[R2_HEADER_SIZE], *dir = NULL, *img = NULL;
    uint32_t dir_off, count, i, r2_size;
    unsigned added = 0, replaced = 0, failed = 0;
    size_t bytes = 0;

    if (!pc_fsd_size(PC_R2, &r2_size) ||
        !pc_fsd_read(PC_R2, 0, hdr, sizeof hdr) ||
        !r2_header(hdr, sizeof hdr, &dir_off, &count) ||
        (uint64_t)dir_off + (uint64_t)count * R2_DIRENT_SIZE > r2_size ||
        !(dir = (uint8_t *)malloc((size_t)count * R2_DIRENT_SIZE)) ||
        !pc_fsd_read(PC_R2, dir_off, dir, (size_t)count * R2_DIRENT_SIZE)) {
        LOGW("bonus_tracks: the Hydro.fsd's HT.R2 does not read; no bonus "
             "tracks");
        free(dir);
        return;
    }
    for (i = 0; i < count; i++) {
        const uint8_t *rec = dir + (size_t)i * R2_DIRENT_SIZE;
        r2_entry_t e;
        int k;
        size_t n;
        uint64_t at;
        uint8_t *ent;

        r2_entry(rec, &e);
        k = arcade_index(e.name);
        if (!pc_wanted(e.name, k >= 0))
            continue;
        /* The object, its reference count again, the references, its
         * name again: as it lies in the file. */
        n = (size_t)e.size + 8 + (size_t)e.nref * R2_REF_SIZE + R2_NAME_LEN;
        if (e.nref > 0x10000 || (uint64_t)e.off + n > r2_size ||
            !(img = (uint8_t *)malloc(n)) ||
            !pc_fsd_read(PC_R2, e.off, img, n) ||
            !fit_banner(e.name, &img, &n, &e.size) ||
            !(at = tail_raw(img, n)) ||
            !(ent = (uint8_t *)malloc(R2_DIRENT_SIZE))) {
            free(img);
            img = NULL;
            failed++;
            continue;
        }
        free(img);
        img = NULL;
        memcpy(ent, rec, R2_DIRENT_SIZE);
        {
            uint32_t a = (uint32_t)at;
            memcpy(ent, &a, 4);
            memcpy(ent + 4, &e.size, 4);
        }
        if (k >= 0) {
            if (add_overlay((uint64_t)s_dir_off + (uint64_t)k * R2_DIRENT_SIZE,
                            R2_DIRENT_SIZE, ent))
                replaced++;
        } else if (add_overlay((uint64_t)s_dir_off +
                               (uint64_t)(s_count + s_nnew + s_npc) *
                               R2_DIRENT_SIZE, R2_DIRENT_SIZE, ent)) {
            s_npc++;
            added++;
        }
        bytes += n;
    }
    free(dir);
    s_pc_done = !failed && added + replaced > 0;
    LOGI("bonus_tracks: %u object(s) added and %u replaced from the PC "
         "release's HT.R2 (%u KB)%s", added, replaced, (unsigned)(bytes >> 10),
         failed ? "; some did not read" : "");
    if (failed)
        LOGW("bonus_tracks: %u object(s) of the PC's HT.R2 did not read",
             failed);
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
    s_dir = dir;
    s_dir_off = dir_off;
    s_count = count;
    for (i = 0; i < count && s_tmpl_ent < 0; i++)
        if (dir[(size_t)i * R2_DIRENT_SIZE + 12] == 'M')
            s_tmpl_ent = (int)i;
    for (p = 0; p < s_npng; p++) {
        r2_entry_t e;
        uint8_t *obj = NULL, *png = NULL, *rgba = NULL, *texels = NULL;
        uint8_t *hd = NULL;
        size_t pn = 0;
        uint32_t pw, ph, hd_k = 0;
        tex_info_t t;
        char why[96] = "";

        if (s_png[p].model) {
            done += (unsigned)build_model(h, &s_png[p]);
            continue;
        }

        for (i = 0; i < count; i++) {
            r2_entry(dir + (size_t)i * R2_DIRENT_SIZE, &e);
            if (!_stricmp(e.name, s_png[p].name) &&
                (e.name[0] == 'T' || e.name[0] == 'M'))
                break;
        }
        if (i == count) {
            /* Not a texture's name: an image for a model's new material,
             * which the model's MTL brings in. */
            LOGI("texture mods: %s is not a game texture; only a model's MTL "
                 "can use it",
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
        } else if ((hd_k = hd_factor(pw, ph, t.w, t.h)) != 0 &&
                   !(hd = (uint8_t *)malloc((size_t)pw * ph * 4))) {
            LOGW("texture mods: no memory for %s's HD picture", e.name);
        } else if (/* keep the full-size picture before fit() shrinks it */
                   (hd && (memcpy(hd, rgba, (size_t)pw * ph * 4), 0)) ||
                   !fit(&rgba, pw, ph, t.w, t.h)) {
            LOGW("texture mods: %s is %ux%u; %s is %ux%u (or a whole multiple "
                 "of it); skipped", s_png[p].path, pw, ph, e.name, t.w, t.h);
        } else if (!(texels = (uint8_t *)malloc(t.texel_bytes)) ||
                   !tex_encode(&t, obj, (size_t)e.size + 4, rgba, texels)) {
            LOGW("texture mods: %s could not be converted; skipped", e.name);
        } else {
            if (hd)
                register_hd(e.name, t.fmt, t.w, t.h, t.bpp, texels, hd, pw, ph);
            materials_replaced(e.name, t.fmt, t.w, t.h, t.bpp, texels);
            if (add_overlay((uint64_t)e.off + t.texel_off,
                            (uint32_t)t.texel_bytes, texels))
                done++;
            texels = NULL;
            LOGI("texture mods: %s replaces %s (%ux%u, format %u, %u level(s))",
                 s_png[p].path, e.name, t.w, t.h, t.fmt, t.levels);
        }
        free(obj);
        free(png);
        free(rgba);
        free(texels);
        free(hd);
    }
    if (s_pc)
        merge_pc();
    if (s_nnew || s_npc) {
        /* The header's entry count, so the game reads the new entries. */
        uint8_t *cnt = (uint8_t *)malloc(4);
        uint32_t c = count + s_nnew + s_npc;
        if (cnt) {
            memcpy(cnt, &c, 4);
            add_overlay(0x2c, 4, cnt);
        }
    }
    s_dir = NULL;
    if (s_nov > 1)
        qsort(s_ov, s_nov, sizeof *s_ov, ov_cmp);
    free(dir);
    CloseHandle(h);
    LOGI("texture mods: %u of %u edited texture(s) and model(s) in use; %u KB "
         "of models appended", done, s_npng, (unsigned)(s_tail_n >> 10));
}

int tex_mods_pc_merged(void)
{
    return s_pc_done;
}

/* ---- the game's file calls ---------------------------------------------- */
static int is_r2(const char *path)
{
    size_t n = strlen(path), k = s_r2_name ? strlen(s_r2_name) : 0;
    return k && n >= k && !_stricmp(path + n - k, s_r2_name) &&
           (n == k || path[n - k - 1] == '\\' || path[n - k - 1] == '/');
}

void tex_mods_opened(const char *path, HANDLE h, DWORD access)
{
    int i;

    if (!s_ready || (!s_npng && !s_pc) || h == INVALID_HANDLE_VALUE ||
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
