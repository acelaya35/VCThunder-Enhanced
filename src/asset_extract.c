/* asset_extract.c -- `VCThunder.exe extract`: the game's assets as files.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Reads the imported game (its HT.R2 and CSH sound banks, never the running
 * process) and writes every texture as a PNG, every model as an OBJ with its
 * MTL, and every sound as a WAV at the rate the game plays it, into
 *
 *   <mods_dir>\hydro\<category>\<group>\{textures,models,sounds}\
 *
 * where the category is tracks, boats, shared, menus, hud, attract or other
 * and the group is a track's or a boat's name as the game shows it. A model's
 * MTL points at its textures wherever they were filed, so an OBJ opens
 * textured in Blender as it is.
 *
 * Nothing written here may be committed: it is the user's own copy of the
 * game, under mods\, which .gitignore keeps out.
 *
 * An existing file is never overwritten, because it may be an edit; --force
 * writes everything again. manifest.txt records each file as written (size
 * and time), which is how the loader tells an edited file from one that is
 * still the game's own and skips the latter.
 */
#include "vcthunder.h"
#include "asset_codec.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MANIFEST     "manifest.txt"
#define MANIFEST_TAG "# VCThunder asset export 1"

typedef struct {
    char   rel[MAX_PATH];
    char   line[MAX_PATH + 96];
} man_line_t;

/* The titles this exports: Hydro Thunder's HT.R2 and CSH banks, and
 * Offroad Thunder's GD3.R2, whose sounds are S objects with their rates in
 * its D objects' sample records. */
typedef struct {
    const char *id, *name, *r2;         /* r2: the archive, or for Arctic's
                                         * loose files one that says it is
                                         * imported                         */
    void      (*place)(const char *name, asset_place_t *out);
    int         csh, loose;
} xt_title_t;

static void place_none(const char *name, asset_place_t *out)
{
    (void)name;
    out->category = "other";
    out->group = "Unsorted";
}

static const xt_title_t k_titles[] = {
    { "hydro",   "Hydro Thunder",   "HT.R2",    asset_place_r2,      1, 0 },
    { "offroad", "Offroad Thunder", "GD3.R2",   asset_place_offroad, 0, 0 },
    { "arctic",  "Arctic Thunder",  "snow.exe", place_none,          0, 1 },
};

#define XT_SAMPLES 4096
#define ARCTIC_SND_RATE 15625u

typedef struct {
    const xt_title_t *t;
    sample_info_t *samples;              /* Offroad's sample records        */
    int         nsamples;
    unsigned    guessed;                 /* sounds no record gave a rate    */
    char        root[MAX_PATH];          /* <mods_dir>\<title>              */
    int         force;
    man_line_t *old;                     /* the previous manifest           */
    size_t      nold;
    abuf_t      man;                     /* the new one                     */
    unsigned    wrote[3], kept[3], failed;
    volatile LONG *percent;              /* for the launcher, or NULL       */
} xt_t;

enum { K_TEX, K_MODEL, K_SND };
static const char *const k_kind[3] = { "tex", "model", "snd" };

/* A path, or 0 when it would not fit: every caller treats that as a
 * failure rather than use a cut-off name. */
static int pathf(char *out, size_t sz, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static int pathf(char *out, size_t sz, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(out, sz, fmt, ap);
    va_end(ap);
    return n >= 0 && (size_t)n < sz;
}

/* ---- files -------------------------------------------------------------- */
static void make_dirs(const char *path)
{
    char buf[MAX_PATH];
    size_t i;

    pathf(buf, sizeof buf, "%s", path);
    for (i = 1; buf[i]; i++)
        if (buf[i] == '\\' || buf[i] == '/') {
            char c = buf[i];
            buf[i] = '\0';
            if (!(i == 2 && buf[1] == ':'))
                CreateDirectoryA(buf, NULL);
            buf[i] = c;
        }
    CreateDirectoryA(buf, NULL);
}

static int stat_file(const char *path, uint64_t *size, uint64_t *mtime)
{
    WIN32_FILE_ATTRIBUTE_DATA a;

    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a) ||
        (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return 0;
    *size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    *mtime = (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 |
             a.ftLastWriteTime.dwLowDateTime;
    return 1;
}

static int write_file(const char *path, const void *p, size_t n)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD done = 0;
    int ok;

    if (h == INVALID_HANDLE_VALUE)
        return 0;
    ok = WriteFile(h, p, (DWORD)n, &done, NULL) && done == n;
    CloseHandle(h);
    if (!ok)
        DeleteFileA(path);
    return ok;
}

/* The whole file, or NULL. */
static uint8_t *read_file(const char *path, size_t *n)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    LARGE_INTEGER sz;
    uint8_t *p = NULL;
    size_t got = 0;

    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 &&
        sz.QuadPart < 1024LL * 1024 * 1024 &&
        (p = (uint8_t *)malloc((size_t)sz.QuadPart)) != NULL) {
        while (got < (size_t)sz.QuadPart) {
            DWORD want = (DWORD)((size_t)sz.QuadPart - got > (1u << 24)
                                     ? (1u << 24) : (size_t)sz.QuadPart - got);
            DWORD did = 0;
            if (!ReadFile(h, p + got, want, &did, NULL) || !did)
                break;
            got += did;
        }
        if (got != (size_t)sz.QuadPart) {
            free(p);
            p = NULL;
        }
    }
    CloseHandle(h);
    *n = got;
    return p;
}

/* ---- manifest ----------------------------------------------------------- */
static void manifest_load(xt_t *x)
{
    char path[MAX_PATH];
    size_t n, cap = 0;
    char *text, *line, *next;

    pathf(path, sizeof path, "%s\\" MANIFEST, x->root);
    text = (char *)read_file(path, &n);
    if (!text)
        return;
    text = (char *)realloc(text, n + 1);
    if (!text)
        return;
    text[n] = '\0';
    for (line = text; line && *line; line = next) {
        char *tab;
        int fields = 0;

        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        if (line[0] == '#' || !line[0])
            continue;
        /* kind key size mtime rel */
        for (tab = line; (tab = strchr(tab, '\t')) != NULL; tab++)
            fields++;
        if (fields != 4)
            continue;
        if (x->nold == cap) {
            man_line_t *g;
            cap = cap ? cap * 2 : 1024;
            g = (man_line_t *)realloc(x->old, cap * sizeof *g);
            if (!g)
                break;
            x->old = g;
        }
        tab = strrchr(line, '\t');
        pathf(x->old[x->nold].rel, MAX_PATH, "%s", tab + 1);
        pathf(x->old[x->nold].line, sizeof x->old[0].line, "%s", line);
        x->nold++;
    }
    free(text);
}

static const man_line_t *manifest_old(const xt_t *x, const char *rel)
{
    size_t i;

    for (i = 0; i < x->nold; i++)
        if (!_stricmp(x->old[i].rel, rel))
            return &x->old[i];
    return NULL;
}

/* rel is under the root, with backslashes. Writes the file unless it is
 * there already (and not forced), and records it. */
static void emit(xt_t *x, int kind, const char *key, const char *rel,
                 const void *p, size_t n)
{
    char path[MAX_PATH];
    uint64_t size, mtime;
    if (!pathf(path, sizeof path, "%s\\%s", x->root, rel)) {
        x->failed++;
        return;
    }
    if (!x->force && stat_file(path, &size, &mtime)) {
        const man_line_t *m = manifest_old(x, rel);

        /* Kept, edited or not; its old line still says what was written. */
        if (m)
            abuf_printf(&x->man, "%s\n", m->line);
        x->kept[kind]++;
        return;
    }
    {
        char dir[MAX_PATH];
        char *slash;

        pathf(dir, sizeof dir, "%s", path);
        slash = strrchr(dir, '\\');
        if (slash) {
            *slash = '\0';
            make_dirs(dir);
        }
    }
    if (!write_file(path, p, n) || !stat_file(path, &size, &mtime)) {
        x->failed++;
        return;
    }
    abuf_printf(&x->man, "%s\t%s\t%llu\t%llu\t%s\n", k_kind[kind], key,
                (unsigned long long)size, (unsigned long long)mtime, rel);
    x->wrote[kind]++;
}

static void place_dir(char *out, size_t sz, const asset_place_t *pl,
                      const char *kind)
{
    pathf(out, sz, "%s\\%s\\%s", pl->category, pl->group, kind);
}

/* ---- the archive -------------------------------------------------------- */
static const char *mtl_tex_path(void *ctx, const char *name)
{
    static char buf[MAX_PATH];
    const xt_t *x = (const xt_t *)ctx;
    asset_place_t pl;

    x->t->place(name, &pl);
    /* Every model sits three folders down, as every texture does. */
    pathf(buf, sizeof buf, "../../../%s/%s/textures/%s.png", pl.category,
             pl.group, name);
    return buf;
}

static void do_texture(xt_t *x, const r2_entry_t *e, const uint8_t *obj,
                       size_t n, const char *dir)
{
    tex_info_t t;
    uint8_t *rgba;
    abuf_t png = { 0 };
    char rel[MAX_PATH];

    if (!tex_parse(obj, n, &t)) {
        printf("  skipped %s: texture format %u is not one this reads\n",
               e->name, t.fmt);
        x->failed++;
        return;
    }
    rgba = (uint8_t *)malloc((size_t)t.w * t.h * 4);
    if (rgba && tex_decode(&t, obj, n, rgba) &&
        png_write(&png, rgba, t.w, t.h)) {
        if (pathf(rel, sizeof rel, "%s\\%s.png", dir, e->name))
            emit(x, K_TEX, e->name, rel, png.p, png.n);
        else
            x->failed++;
    } else {
        x->failed++;
    }
    abuf_free(&png);
    free(rgba);
}

static void do_model(xt_t *x, const r2_entry_t *e, const uint8_t *obj,
                     size_t n, const uint8_t *refs, const char *dir)
{
    abuf_t o = { 0 }, m = { 0 };
    char rel[MAX_PATH], mtl[64];

    pathf(mtl, sizeof mtl, "%s.mtl", e->name);
    if (model_to_obj(obj, n, refs, e->nref, e->name, mtl, mtl_tex_path, x,
                     &o, &m)) {
        if (pathf(rel, sizeof rel, "%s\\%s.obj", dir, e->name))
            emit(x, K_MODEL, e->name, rel, o.p, o.n);
        if (pathf(rel, sizeof rel, "%s\\%s", dir, mtl))
            emit(x, K_MODEL, e->name, rel, m.p, m.n);
    } else {
        printf("  skipped model %s: its tables do not fit in it\n", e->name);
        x->failed++;
    }
    abuf_free(&o);
    abuf_free(&m);
}

static void do_sound(xt_t *x, const char *stem, const uint8_t *pcm,
                     size_t bytes, uint32_t rate, const char *dir)
{
    abuf_t w = { 0 };
    char rel[MAX_PATH], key[17];
    int16_t *s = (int16_t *)malloc(bytes ? bytes : 2);
    size_t i;

    if (!s) {
        x->failed++;
        return;
    }
    for (i = 0; i < bytes / 2; i++)
        s[i] = (int16_t)(pcm[2 * i] | pcm[2 * i + 1] << 8);
    pathf(key, sizeof key, "%016llx",
             (unsigned long long)snd_key(pcm, bytes));
    wav_write(&w, s, (uint32_t)(bytes / 2), rate);
    if (!w.oom && pathf(rel, sizeof rel, "%s\\%s_%s.wav", dir, stem, key))
        emit(x, K_SND, key, rel, w.p, w.n);
    else
        x->failed++;
    abuf_free(&w);
    free(s);
}

/* An Offroad sample's rate: the record whose source file the S object is
 * named after, else the one record of its size, else a guess that the file
 * name says is one (sound_mods.c then plays it at the game's own rate). */
static uint32_t offroad_rate(const xt_t *x, const char *name, size_t bytes,
                             int *guessed)
{
    int i, found = -1;
    uint32_t rate = 0;

    *guessed = 0;
    for (i = 0; i < x->nsamples; i++)
        if (!strcmp(x->samples[i].stem, name))
            return x->samples[i].rate;
    for (i = 0; i < x->nsamples; i++) {
        uint32_t sz = x->samples[i].size;
        if (sz && (sz >= bytes ? sz - bytes : bytes - sz) <= 4) {
            if (found >= 0 && x->samples[i].rate != rate) {
                found = -2;
                break;
            }
            found = i;
            rate = x->samples[i].rate;
        }
    }
    if (found >= 0)
        return rate;
    *guessed = 1;
    return OFFROAD_GUESS_RATE;
}

static int do_r2(xt_t *x, const char *game_dir)
{
    char path[MAX_PATH], dir[MAX_PATH];
    uint8_t *f;
    size_t n;
    uint32_t dir_off, count, i, last = 101;

    pathf(path, sizeof path, "%s\\%s", game_dir, x->t->r2);
    f = read_file(path, &n);
    if (!f) {
        printf("Cannot read %s. Import the game first (VCThunder.exe import).\n",
               path);
        return 0;
    }
    if (!r2_header(f, n, &dir_off, &count) ||
        (uint64_t)dir_off + (uint64_t)count * R2_DIRENT_SIZE > n) {
        printf("%s is not an archive this reads.\n", path);
        free(f);
        return 0;
    }
    printf("Reading %u assets from %s\n", count, path);
    if (!x->t->csh) {
        /* Offroad: every sample record first, for the rates. */
        x->samples = (sample_info_t *)calloc(XT_SAMPLES, sizeof *x->samples);
        for (i = 0; x->samples && i < count; i++) {
            r2_entry_t e;
            r2_entry(f + dir_off + (size_t)i * R2_DIRENT_SIZE, &e);
            if (e.name[0] != 'D' || (uint64_t)e.off + e.size + 4 > n)
                continue;
            x->nsamples += tagrec_samples(f + e.off, (size_t)e.size + 4,
                                          x->samples + x->nsamples,
                                          XT_SAMPLES - x->nsamples);
        }
    }
    for (i = 0; i < count; i++) {
        r2_entry_t e;
        const uint8_t *obj;
        size_t on;
        asset_place_t pl;
        unsigned pct = (unsigned)((uint64_t)i * 100 / count);

        if (pct != last) {
            last = pct;
            printf("\r  %u%%", pct);
            fflush(stdout);
            /* The sound banks are the last few percent. */
            if (x->percent)
                InterlockedExchange(x->percent, (LONG)(pct * 95u / 100u));
        }
        r2_entry(f + dir_off + (size_t)i * R2_DIRENT_SIZE, &e);
        on = (size_t)e.size + 4;
        if ((uint64_t)e.off + on + 4 + (uint64_t)e.nref * R2_REF_SIZE > n ||
            !e.name[0])
            continue;
        obj = f + e.off;
        x->t->place(e.name, &pl);
        switch (e.name[0]) {
        case 'T': case 'M':
            place_dir(dir, sizeof dir, &pl, "textures");
            do_texture(x, &e, obj, on, dir);
            break;
        case 'G':
            place_dir(dir, sizeof dir, &pl, "models");
            do_model(x, &e, obj, on, f + e.off + e.size + 8, dir);
            break;
        case 'S': {
            size_t po, pn;
            place_dir(dir, sizeof dir, &pl, "sounds");
            if (engine_pcm(obj, on, &po, &pn)) {
                int guessed = 0;
                uint32_t rate = x->t->csh ? ENGINE_RATE
                                          : offroad_rate(x, e.name, pn, &guessed);
                char stem[64];

                pathf(stem, sizeof stem, "%s%s", e.name,
                      guessed ? "_unknownrate" : "");
                x->guessed += (unsigned)guessed;
                do_sound(x, stem, obj + po, pn, rate, dir);
            }
            break;
        }
        default:
            break;
        }
    }
    printf("\r  100%%\n");
    free(f);
    free(x->samples);
    x->samples = NULL;
    return 1;
}

/* ---- Arctic's loose files ------------------------------------------------ */
/* Arctic's tracks, by the level number its own track table orders them by
 * (lvl1.mif .. lvl8.mif, and the 1..8-prefixed props). */
static const char *const k_arctic_tracks[9] = {
    NULL, "Blizzard in DC", "Swiss Alps", "Logging Camp",
    "Chernobyl Meltdown", "Lost Himalayan City", "Abandoned Olympic Park",
    "Alaskan Pipeline", "Haunted Forest",
};

typedef struct {
    char     name[64];                  /* lower case, with .wms            */
    unsigned levels;                    /* bit n: a level n file names it;
                                         * bit 0: some other file does      */
} at_ref_t;

static void lower_(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s + 32);
}

/* Which level's files name each texture: every "x.wms" in the .mif and
 * .txt files, keyed by the file's level (its leading digit, or lvlN). */
static at_ref_t *arctic_refs(const char *game_dir, unsigned *count)
{
    static const char *const kinds[] = { "*.mif", "*.txt" };
    at_ref_t *r = NULL;
    unsigned n = 0, cap = 0, k;

    for (k = 0; k < 2; k++) {
        char pat[MAX_PATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;

        if (!pathf(pat, sizeof pat, "%s\\%s", game_dir, kinds[k]) ||
            (h = FindFirstFileA(pat, &fd)) == INVALID_HANDLE_VALUE)
            continue;
        do {
            char path[MAX_PATH], fname[MAX_PATH];
            uint8_t *f;
            size_t fn = 0, i;
            unsigned lvl = 0;

            pathf(fname, sizeof fname, "%s", fd.cFileName);
            lower_(fname);
            if (fname[0] >= '1' && fname[0] <= '8')
                lvl = (unsigned)(fname[0] - '0');
            else if (!strncmp(fname, "lvl", 3) && fname[3] >= '1' && fname[3] <= '8')
                lvl = (unsigned)(fname[3] - '0');
            if (!pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName) ||
                !(f = read_file(path, &fn)))
                continue;
            for (i = 4; i < fn; i++) {
                size_t b = i - 4, e2;
                char nm[64];
                unsigned j;

                if ((f[i - 4] | 0x20) != '.' || (f[i - 3] | 0x20) != 'w' ||
                    (f[i - 2] | 0x20) != 'm' || (f[i - 1] | 0x20) != 's')
                    continue;
                while (b > 0 && ((f[b - 1] >= 'a' && f[b - 1] <= 'z') ||
                                 (f[b - 1] >= 'A' && f[b - 1] <= 'Z') ||
                                 (f[b - 1] >= '0' && f[b - 1] <= '9') ||
                                 f[b - 1] == '_' || f[b - 1] == '-'))
                    b--;
                e2 = i;
                if (e2 - b < 5 || e2 - b >= sizeof nm)
                    continue;
                memcpy(nm, f + b, e2 - b);
                nm[e2 - b] = '\0';
                lower_(nm);
                for (j = 0; j < n; j++)
                    if (!strcmp(r[j].name, nm))
                        break;
                if (j == n) {
                    if (n == cap) {
                        at_ref_t *g;
                        cap = cap ? cap * 2 : 512;
                        g = (at_ref_t *)realloc(r, cap * sizeof *g);
                        if (!g)
                            break;
                        r = g;
                    }
                    memset(&r[n], 0, sizeof r[n]);
                    memcpy(r[n].name, nm, strlen(nm) + 1);
                    n++;
                }
                r[j].levels |= 1u << lvl;
            }
            free(f);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    *count = n;
    return r;
}

/* The level a texture's own name gives: a leading 1..8 (4bld_t0), t<n>h
 * (each track's high-score art) or lvl<n> (its map). 0 for none. */
static unsigned arctic_name_level(const char *nm)
{
    if (nm[0] >= '1' && nm[0] <= '8')
        return (unsigned)(nm[0] - '0');
    if (nm[0] == 't' && nm[1] >= '1' && nm[1] <= '8' && nm[2] == 'h')
        return (unsigned)(nm[1] - '0');
    if (!strncmp(nm, "lvl", 3) && nm[3] >= '1' && nm[3] <= '8')
        return (unsigned)(nm[3] - '0');
    return 0;
}

/* A sound bank: a track's music, the attract and start music, or shared. */
static void arctic_bank_place(const char *stem, asset_place_t *pl)
{
    static const struct { const char *stem; int level; } k[] = {
        { "dctunew", 1 }, { "switunew", 2 }, { "chetunew", 4 },
        { "himtunew", 5 }, { "olytunew", 6 }, { "alatunew", 7 },
        { "hautunew", 8 },
    };
    size_t i;

    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!strcmp(stem, k[i].stem)) {
            pl->category = "tracks";
            pl->group = k_arctic_tracks[k[i].level];
            return;
        }
    pl->category = "shared";
    pl->group = "Common";
    if (!strcmp(stem, "attractw")) {
        pl->category = "attract";
        pl->group = "Attract";
    } else if (!strcmp(stem, "strtunew")) {
        pl->category = "menus";
        pl->group = "Menus";
    } else if (!strcmp(stem, "ttestw")) {
        pl->category = "other";
        pl->group = "Test";
    }
}

/* A track when one level's files alone name it, or its own name says so;
 * shared when several do. */
static void arctic_place(const at_ref_t *r, unsigned n, const char *name,
                         asset_place_t *pl)
{
    char nm[64];
    unsigned i, l;

    pathf(nm, sizeof nm, "%s", name);
    lower_(nm);
    pl->category = "other";
    pl->group = "Unsorted";
    if ((l = arctic_name_level(nm)) != 0) {
        pl->category = "tracks";
        pl->group = k_arctic_tracks[l];
        return;
    }
    for (i = 0; i < n; i++)
        if (!strcmp(r[i].name, nm)) {
            for (l = 1; l <= 8; l++)
                if (r[i].levels == 1u << l) {
                    pl->category = "tracks";
                    pl->group = k_arctic_tracks[l];
                    return;
                }
            pl->category = "shared";
            pl->group = "Common";
            return;
        }
}

/* Each texture's size and folder, for the models' MTLs and u and v. */
typedef struct {
    char name[64], stem[64];            /* name: lower case, with .wms      */
    uint32_t w, h;
    asset_place_t pl;
} at_tex_t;
typedef struct { const at_tex_t *t; size_t n; } at_mdl_t;

static const at_tex_t *at_find(const at_mdl_t *m, const char *tex)
{
    size_t i;

    for (i = 0; i < m->n; i++)
        if (!_stricmp(m->t[i].name, tex))
            return &m->t[i];
    return NULL;
}

static int at_dims(void *ctx, const char *tex, uint32_t *w, uint32_t *h)
{
    const at_tex_t *t = at_find((const at_mdl_t *)ctx, tex);

    if (!t)
        return 0;
    *w = t->w;
    *h = t->h;
    return 1;
}

static const char *at_path(void *ctx, const char *tex)
{
    static char buf[MAX_PATH];
    const at_tex_t *t = at_find((const at_mdl_t *)ctx, tex);

    /* Every model sits three folders down, as every texture does. */
    if (!t || !pathf(buf, sizeof buf, "../../../%s/%s/textures/%s.png",
                     t->pl.category, t->pl.group, t->stem))
        return NULL;
    return buf;
}

/* Where a model file goes: a track's (its level number in its name), a
 * sled's or rider's (their files: a prefix and L1..L5, for the levels of
 * detail; named here by that prefix, as the game's own names for them are
 * not in its files), the menus' or shared. */
static void arctic_model_place(const char *stem_in, asset_place_t *pl)
{
    static const char *const sleds[] = { "ape", "cat", "cis", "hog", "jam", "spy" };
    static const char *const riders[] = { "ag5", "can", "dir", "mai", "mrf", "pon",
                                          "qui" };
    static const char *const shadows[] = { "sape", "satk", "scat", "scis", "shog",
                                           "sice", "sjam", "sspy", "pshd",
                                           "plyrshdw" };
    char nm[64];
    const char *p;
    unsigned l;
    size_t i;

    pathf(nm, sizeof nm, "%s", stem_in);
    lower_(nm);
    pl->category = "shared";
    pl->group = "Common";
    for (i = 0; i < sizeof sleds / sizeof sleds[0]; i++)
        if (!strncmp(nm, sleds[i], 3) && nm[3] == 'l' && nm[4] >= '1' && nm[4] <= '9') {
            pl->category = "sleds";
            pl->group = sleds[i];
            return;
        }
    for (i = 0; i < sizeof riders / sizeof riders[0]; i++)
        if (!strncmp(nm, riders[i], 3) &&
            ((nm[3] == 'l' && nm[4] >= '1' && nm[4] <= '9') || !nm[3])) {
            pl->category = "riders";
            pl->group = riders[i];
            return;
        }
    if (!strcmp(nm, "dmai")) {
        pl->category = "riders";
        pl->group = "mai";
        return;
    }
    for (i = 0; i < sizeof shadows / sizeof shadows[0]; i++)
        if (!strcmp(nm, shadows[i])) {
            pl->category = "sleds";
            pl->group = "shadows";
            return;
        }
    if (!strncmp(nm, "l_", 2)) {
        pl->category = "menus";
        pl->group = "Menus";
        return;
    }
    l = arctic_name_level(nm);
    /* bg_lvl2, ai_lvl2, pup_lvl2, map_l2 */
    if (!l && ((p = strstr(nm, "_lvl")) != NULL || (p = strstr(nm, "_l")) != NULL)) {
        p += p[2] == 'v' ? 4 : 2;
        if (p[0] >= '1' && p[0] <= '8' && !p[1])
            l = (unsigned)(p[0] - '0');
    }
    if (l) {
        pl->category = "tracks";
        pl->group = k_arctic_tracks[l];
    }
}

static int do_arctic(xt_t *x, const char *game_dir)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    at_ref_t *refs;
    unsigned nrefs = 0, seen = 0;
    at_tex_t *td = NULL;
    size_t ntd = 0, ctd = 0;

    refs = arctic_refs(game_dir, &nrefs);
    if (!pathf(pat, sizeof pat, "%s\\*.wms", game_dir) ||
        (h = FindFirstFileA(pat, &fd)) == INVALID_HANDLE_VALUE) {
        free(refs);
        return 0;
    }
    printf("Reading %s's textures\n", game_dir);
    do {
        char path[MAX_PATH], dir[MAX_PATH], rel[MAX_PATH], stem[MAX_PATH], *dot;
        uint8_t *f, *rgba;
        size_t fn = 0;
        tex_info_t t;
        asset_place_t pl;
        abuf_t png = { 0 };

        if (!pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName) ||
            !(f = read_file(path, &fn)))
            continue;
        pathf(stem, sizeof stem, "%s", fd.cFileName);
        if ((dot = strrchr(stem, '.')) != NULL)
            *dot = '\0';
        if (!wms_parse(f, fn, &t)) {
            printf("  skipped %s: not a texture this reads\n", fd.cFileName);
            x->failed++;
            free(f);
            continue;
        }
        arctic_place(refs, nrefs, fd.cFileName, &pl);
        place_dir(dir, sizeof dir, &pl, "textures");
        if (ntd == ctd) {
            at_tex_t *g;
            ctd = ctd ? ctd * 2 : 1024;
            g = (at_tex_t *)realloc(td, ctd * sizeof *g);
            if (g)
                td = g;
            else
                ctd = ntd;
        }
        if (ntd < ctd && pathf(td[ntd].name, sizeof td[ntd].name, "%s", fd.cFileName) &&
            pathf(td[ntd].stem, sizeof td[ntd].stem, "%s", stem)) {
            lower_(td[ntd].name);
            td[ntd].w = t.w;
            td[ntd].h = t.h;
            td[ntd].pl = pl;
            ntd++;
        }
        rgba = (uint8_t *)malloc((size_t)t.w * t.h * 4);
        if (rgba && tex_decode(&t, f, fn, rgba) && png_write(&png, rgba, t.w, t.h) &&
            pathf(rel, sizeof rel, "%s\\%s.png", dir, stem))
            emit(x, K_TEX, fd.cFileName, rel, png.p, png.n);
        else
            x->failed++;
        abuf_free(&png);
        free(rgba);
        free(f);
        if (++seen % 50 == 0) {
            printf("\r  %u", seen);
            fflush(stdout);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    printf("\r  %u textures\n", seen);
    free(refs);
    /* The models: each .mif as one OBJ beside its MTL. */
    if (pathf(pat, sizeof pat, "%s\\*.mif", game_dir) &&
        (h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        at_mdl_t m = { td, ntd };
        unsigned files = 0;

        printf("Reading its models\n");
        do {
            char path[MAX_PATH], stem[MAX_PATH], rel[MAX_PATH], mtl[MAX_PATH],
                 *dot;
            uint8_t *f;
            size_t fn = 0;
            asset_place_t pl;
            abuf_t o = { 0 }, mt = { 0 };

            if (!pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName) ||
                !(f = read_file(path, &fn)))
                continue;
            pathf(stem, sizeof stem, "%s", fd.cFileName);
            if ((dot = strrchr(stem, '.')) != NULL)
                *dot = '\0';
            if (mif_models(f, fn) > 0 && pathf(mtl, sizeof mtl, "%s.mtl", stem)) {
                arctic_model_place(stem, &pl);
                if (mif_to_obj(f, fn, mtl, at_dims, at_path, &m, &o, &mt) &&
                    pathf(rel, sizeof rel, "%s\\%s\\models\\%s.obj", pl.category,
                          pl.group, stem)) {
                    emit(x, K_MODEL, fd.cFileName, rel, o.p, o.n);
                    pathf(rel, sizeof rel, "%s\\%s\\models\\%s", pl.category,
                          pl.group, mtl);
                    emit(x, K_MODEL, fd.cFileName, rel, mt.p, mt.n);
                    files++;
                } else {
                    printf("  skipped %s: its models could not be written\n",
                           fd.cFileName);
                    x->failed++;
                }
            }
            abuf_free(&o);
            abuf_free(&mt);
            free(f);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        printf("  %u model files\n", files);
    }
    free(td);
    /* The engine loops: 16-bit mono at 15625 Hz. The game opens the .wav
     * files (arctic_mods.c); their .snd twins hold the same samples and
     * are read here for them. */
    if (pathf(pat, sizeof pat, "%s\\*.snd", game_dir) &&
        (h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do {
            char path[MAX_PATH], stem[MAX_PATH], rel[MAX_PATH], *dot;
            uint8_t *f;
            size_t fn = 0, i;
            abuf_t w = { 0 };
            int16_t *pcm;

            if (!pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName) ||
                !(f = read_file(path, &fn)))
                continue;
            pathf(stem, sizeof stem, "%s", fd.cFileName);
            if ((dot = strrchr(stem, '.')) != NULL)
                *dot = '\0';
            pcm = (int16_t *)malloc(fn + 2);
            if (pcm) {
                for (i = 0; i + 1 < fn; i += 2)
                    pcm[i / 2] = (int16_t)(f[i] | f[i + 1] << 8);
                wav_write(&w, pcm, (uint32_t)(fn / 2), ARCTIC_SND_RATE);
                if (!w.oom && pathf(rel, sizeof rel, "shared\\Common\\sounds\\%s.wav",
                                    stem))
                    emit(x, K_SND, fd.cFileName, rel, w.p, w.n);
            }
            abuf_free(&w);
            free(pcm);
            free(f);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    /* The sound banks: whole WAVs back to back after a playlist header,
     * each written as it is, as <bank>_<index>.wav. */
    if (pathf(pat, sizeof pat, "%s\\*.bnk", game_dir) &&
        (h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        static uint32_t off[512], len[512];
        do {
            char path[MAX_PATH], stem[MAX_PATH], rel[MAX_PATH], key[MAX_PATH], *dot;
            uint8_t *f;
            size_t fn = 0;
            int n, k;
            asset_place_t pl;

            if (!pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName) ||
                !(f = read_file(path, &fn)))
                continue;
            pathf(stem, sizeof stem, "%s", fd.cFileName);
            if ((dot = strrchr(stem, '.')) != NULL)
                *dot = '\0';
            lower_(stem);
            arctic_bank_place(stem, &pl);
            n = bnk_wavs(f, fn, off, len, 512);
            for (k = 0; k < n; k++)
                if (pathf(rel, sizeof rel, "%s\\%s\\sounds\\%s_%03d.wav",
                          pl.category, pl.group, stem, k) &&
                    pathf(key, sizeof key, "%s#%d", fd.cFileName, k))
                    emit(x, K_SND, key, rel, f + off[k], len[k]);
            free(f);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return 1;
}

static void do_csh(xt_t *x, const char *game_dir)
{
    char pattern[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    pathf(pattern, sizeof pattern, "%s\\*.CSH", game_dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        char path[MAX_PATH], dir[MAX_PATH], stem[MAX_PATH], *dot;
        uint8_t *f;
        size_t n;
        csh_info_t c;
        asset_place_t pl;
        uint32_t i;

        pathf(path, sizeof path, "%s\\%s", game_dir, fd.cFileName);
        f = read_file(path, &n);
        if (!f)
            continue;
        if (!csh_parse(f, n, &c)) {
            printf("  skipped %s: not a sound bank this reads\n", fd.cFileName);
            free(f);
            continue;
        }
        asset_place_csh(fd.cFileName, &pl);
        place_dir(dir, sizeof dir, &pl, "sounds");
        pathf(stem, sizeof stem, "%s", fd.cFileName);
        if ((dot = strrchr(stem, '.')) != NULL)
            *dot = '\0';
        for (i = 0; i < c.count; i++) {
            size_t off, len;
            char name[MAX_PATH];

            if (!csh_sound(f, n, &c, i, &off, &len) || !len)
                continue;
            pathf(name, sizeof name, "%.40s_%02u", stem, i);
            do_sound(x, name, f + off, len, CSH_RATE, dir);
        }
        free(f);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static const char k_readme[] =
    "These are your own copy of this game's assets, exported by\r\n"
    "VCThunder from the game you imported. Do not share or commit them.\r\n"
    "\r\n"
    "  textures\\NAME.png   edit at the same size; it replaces NAME in game\r\n"
    "  models\\NAME.obj     for reference (models are not loaded back yet)\r\n"
    "  sounds\\..._KEY.wav  any rate, mono or stereo 16-bit; it replaces the\r\n"
    "                      sound whose key ends its name\r\n"
    "\r\n"
    "Only files changed since the export are loaded: manifest.txt records\r\n"
    "what was written. Run `VCThunder.exe extract` again to fill in anything\r\n"
    "missing; it never overwrites a file that is already here unless given\r\n"
    "--force.\r\n";

int asset_extract_is_command(int argc, char **argv)
{
    return argc >= 2 && !_stricmp(argv[1], "extract");
}

/* One title. 0 done, 1 some could not be exported, -1 not there. */
static int extract_title(const xt_title_t *t, const char *data_dir,
                         const char *mods_dir, int force,
                         volatile LONG *percent, char *line, size_t linesz)
{
    xt_t x;
    char game_dir[MAX_PATH], path[MAX_PATH];
    uint64_t sz, mt;

    memset(&x, 0, sizeof x);
    x.t = t;
    x.force = force;
    x.percent = percent;
    if (!pathf(game_dir, sizeof game_dir, "%s\\%s", data_dir, t->id) ||
        !pathf(x.root, sizeof x.root, "%s\\%s", mods_dir, t->id) ||
        !pathf(path, sizeof path, "%s\\%s", game_dir, t->r2) ||
        !stat_file(path, &sz, &mt))
        return -1;
    printf("== %s ==\n", t->name);
    make_dirs(x.root);
    manifest_load(&x);
    abuf_printf(&x.man, MANIFEST_TAG ", %s. kind, key, size, time, file.\n"
                        "# The loader skips a file whose size and time are "
                        "still these.\n", t->id);
    if (!(t->loose ? do_arctic(&x, game_dir) : do_r2(&x, game_dir))) {
        abuf_free(&x.man);
        free(x.old);
        return 1;
    }
    if (t->csh) {
        printf("Reading the sound banks\n");
        do_csh(&x, game_dir);
    }
    pathf(path, sizeof path, "%s\\" MANIFEST, x.root);
    if (!write_file(path, x.man.p, x.man.n))
        printf("Could not write %s.\n", path);
    pathf(path, sizeof path, "%s\\README.txt", x.root);
    if (!stat_file(path, &sz, &mt))
        write_file(path, k_readme, sizeof k_readme - 1);
    printf("Exported to %s\n"
           "  textures: %u written, %u already there\n"
           "  models:   %u files written, %u already there\n"
           "  sounds:   %u written, %u already there\n",
           x.root, x.wrote[K_TEX], x.kept[K_TEX], x.wrote[K_MODEL],
           x.kept[K_MODEL], x.wrote[K_SND], x.kept[K_SND]);
    if (x.guessed)
        printf("  %u sound(s) have no recorded rate: written at %u Hz and "
               "named _unknownrate_;\n  they play at the game's own pitch "
               "whatever their rate\n", x.guessed, OFFROAD_GUESS_RATE);
    if (x.failed)
        printf("  %u could not be exported (see above)\n", x.failed);
    printf("\n");
    pathf(line, linesz, "%s: %u textures, %u model files, %u sounds written, "
          "%u already there%s", t->name, x.wrote[K_TEX], x.wrote[K_MODEL],
          x.wrote[K_SND], x.kept[K_TEX] + x.kept[K_MODEL] + x.kept[K_SND],
          x.failed ? " (some could not be exported)" : "");
    abuf_free(&x.man);
    free(x.old);
    return x.failed ? 1 : 0;
}

/* Every title named in only (NULL: every one imported). */
int asset_extract_run(const char *data_dir, const char *mods_dir, int force,
                      const char *only, volatile LONG *percent, char *summary,
                      size_t summary_sz)
{
    size_t i;
    int rc = 0, any = 0;
    char line[256];

    if (summary && summary_sz)
        summary[0] = '\0';
    for (i = 0; i < sizeof k_titles / sizeof k_titles[0]; i++) {
        int r;
        if (only && _stricmp(only, k_titles[i].id))
            continue;
        r = extract_title(&k_titles[i], data_dir, mods_dir, force, percent,
                          line, sizeof line);
        if (r < 0)
            continue;
        any = 1;
        rc |= r;
        if (summary && summary_sz) {
            size_t used = strlen(summary);
            pathf(summary + used, summary_sz - used, "%s%s", used ? "; " : "",
                  line);
        }
    }
    if (!any) {
        printf("No imported game to export from under %s. Import Hydro "
               "Thunder or Offroad Thunder first\n(VCThunder.exe import).\n",
               data_dir);
        if (summary && summary_sz)
            pathf(summary, summary_sz, "Nothing exported: import Hydro "
                  "Thunder or Offroad Thunder first.");
        rc = 1;
    } else if (summary && summary_sz) {
        size_t used = strlen(summary);
        pathf(summary + used, summary_sz - used, ". Under %s.", mods_dir);
    }
    if (percent)
        InterlockedExchange(percent, 100);
    return rc;
}

int asset_extract_cli(int argc, char **argv, const char *data_dir,
                      const char *mods_dir)
{
    char data[MAX_PATH], mods[MAX_PATH];
    const char *only = NULL;
    int i, force = 0;

    pathf(data, sizeof data, "%s", data_dir);
    pathf(mods, sizeof mods, "%s", mods_dir);
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--force")) {
            force = 1;
        } else if (!strcmp(argv[i], "--data") && i + 1 < argc) {
            pathf(data, sizeof data, "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            pathf(mods, sizeof mods, "%s", argv[++i]);
        } else if (!_stricmp(argv[i], "hydro") || !_stricmp(argv[i], "offroad") ||
                   !_stricmp(argv[i], "arctic")) {
            only = argv[i];
        } else {
            printf("usage: VCThunder.exe extract [hydro|offroad|arctic] [--force] "
                   "[--data DIR] [--out DIR]\n"
                   "  Writes the textures (PNG), models (OBJ) and sounds "
                   "(WAV) of Hydro Thunder,\n  Offroad Thunder and Arctic "
                   "Thunder (textures, sounds and models, so far), as\n  imported, into the "
                   "mods folder, filed by track, boat and truck. One title,\n"
                   "  or every one imported.\n"
                   "  --force rewrites files that are already there.\n");
            return 2;
        }
    }
    return asset_extract_run(data, mods, force, only, NULL, NULL, 0);
}
