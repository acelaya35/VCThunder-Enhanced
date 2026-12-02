/* materials.c -- what each of Hydro's track textures is a picture of.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The renderer's material effects treat water, waterfalls, grass, sand and
 * rock each their own way, and a texture says none of that about itself. So
 * the first time the game opens HT.R2, every track texture in it (the boats
 * left out: a green hull is not grass) is sorted by its name's group
 * (WAT1 and WATR water, WATR_W the waterfalls' sheets, GRAS, SAND, CLIF,
 * MOUN... the ground, which of grass, sand or rock by its colour:
 * hydro_material_class), and anything the player's
 * <mods_dir>\hydro\materials.txt names is taken from there instead. Each is
 * handed to the renderer by the key of the texels the game will download
 * (vglSetMaterialClass), as the HD pictures are: its largest level, and its
 * second too, as a chain split across both units holds its odd levels on
 * one of them.
 *
 * What was decided, and why, goes to <mods_dir>\hydro\materials_auto.txt
 * every run: the list to copy lines from into materials.txt.
 */
#include "vcthunder.h"
#include "asset_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    char name[R2_NAME_LEN + 1];
    int  cls;
} mat_override_t;

static int s_done;
static mat_override_t *s_over;
static unsigned s_nover;

/* Texture names whose class the replaced texels must carry too (tex_mods.c):
 * filled as the archive is sorted. */
typedef struct {
    char name[R2_NAME_LEN + 1];
    int  cls;
} mat_sorted_t;

static mat_sorted_t *s_sorted;
static unsigned s_nsorted;

/* Every track texture's name and the keys of its two largest levels, for
 * the user props' `textures =` (user_props.c), and handed to the renderer
 * too, which reads the course from the names' second letter. */
typedef struct {
    char name[R2_NAME_LEN + 1];
    uint64_t key[2];
} mat_named_t;

static mat_named_t *s_named;
static unsigned s_nnamed, s_named_cap;

static int wild_match(const char *pat, const char *s)
{
    if (!*pat)
        return !*s;
    if (*pat == '*')
        return wild_match(pat + 1, s) || (*s && wild_match(pat, s + 1));
    if (!*s)
        return 0;
    if (*pat != '?' && toupper((unsigned char)*pat) != toupper((unsigned char)*s))
        return 0;
    return wild_match(pat + 1, s + 1);
}

unsigned materials_find_textures(const char *pattern,
                                 void (*found)(uint64_t key, void *ctx),
                                 void *ctx)
{
    unsigned i, n = 0, k;

    for (i = 0; i < s_nnamed; i++)
        if (wild_match(pattern, s_named[i].name)) {
            for (k = 0; k < 2; k++)
                if (s_named[i].key[k])
                    found(s_named[i].key[k], ctx);
            n++;
        }
    return n;
}

static int is_ht_r2(const char *path)
{
    size_t n = strlen(path);

    return n >= 5 && !_stricmp(path + n - 5, "HT.R2") &&
           (n == 5 || path[n - 6] == '\\' || path[n - 6] == '/');
}

/* materials.txt: "NAME class" per line, # for a comment. */
static void load_overrides(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    unsigned cap = 0, lineno = 0;

    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        char name[64], word[64];
        int cls;

        lineno++;
        if (line[0] == '#' || sscanf(line, "%63s %63s", name, word) != 2 ||
            name[0] == '#')
            continue;
        if ((cls = tex_material_parse(word)) < 0) {
            LOGW("materials: %s line %u: \"%s\" is not a class (none, water, "
                 "waterfall, grass, sand, rock)", path, lineno, word);
            continue;
        }
        if (strlen(name) > R2_NAME_LEN)
            continue;
        if (s_nover == cap) {
            unsigned nc = cap ? cap * 2u : 64u;
            mat_override_t *g = (mat_override_t *)realloc(s_over, nc * sizeof *g);
            if (!g)
                break;
            s_over = g;
            cap = nc;
        }
        memcpy(s_over[s_nover].name, name, strlen(name) + 1);
        s_over[s_nover].cls = cls;
        s_nover++;
    }
    fclose(f);
    LOGI("materials: %u texture(s) set by %s", s_nover, path);
}

/* What the sorting gets wrong and a player has shown, before any
 * materials.txt: a dark rock with moss in it reads as green to it. */
static const struct { const char *name; int cls; } k_hydro_known[] = {
    { "MJTCLIFBL10", MAT_ROCK },        /* Lost Island's tunnel             */
    { "MJTCLIFBL12", MAT_ROCK },
};

static int override_for(const char *name)
{
    unsigned i;

    for (i = 0; i < s_nover; i++)
        if (!_stricmp(s_over[i].name, name))
            return s_over[i].cls;
    for (i = 0; i < sizeof k_hydro_known / sizeof k_hydro_known[0]; i++)
        if (!_stricmp(k_hydro_known[i].name, name))
            return k_hydro_known[i].cls;
    return -1;
}

/* The key of level `lvl` of t, as the game downloads it. */
static int level_key(const tex_info_t *t, const uint8_t *obj, size_t n,
                     uint32_t lvl, uint64_t *key)
{
    size_t off = t->texel_off;
    uint32_t l, w = 0, h = 0;

    if (lvl >= t->levels)
        return 0;
    for (l = 0; l <= lvl; l++) {
        tex_level_dims(t, l, &w, &h);
        if (l < lvl)
            off += (size_t)w * h * t->bpp;
    }
    if (off + (size_t)w * h * t->bpp > n)
        return 0;
    *key = tex_hd_key(t->fmt, w, h, obj + off, (size_t)w * h * t->bpp);
    return 1;
}

/* What gives off light, by name: the boats' boost flames, the boost
 * pickups, the ramps, the red, blue and orange turn signs, the checkpoint
 * buoys, and lava (its geysers, falls, rocks and the cracks in the walls).
 * A trailing '*' matches any rest. */
static const char *const k_hydro_emissive[] = {
    "TBFFIREBO*",                       /* boost flames                     */
    "M_XHYDRBO11",                      /* boost pickups, red and blue      */
    "M_XJUMPTP*",                       /* ramps                            */
    "M_XARROWC12", "M_XARROWC13", "M_XARROWC14",   /* orange, blue, red    */
    "M_XBYLGCP*",                       /* checkpoint buoys                 */
    "MJFLAVA*", "TJFLAVA*", "TJTLAVA*", "T3WLAVA*",    /* lava             */
    "TJFFIREFL*", "TPFFIREFL*",         /* the geysers' fire                */
};

static int emissive_name(const char *name)
{
    size_t i, n;

    for (i = 0; i < sizeof k_hydro_emissive / sizeof k_hydro_emissive[0]; i++) {
        n = strlen(k_hydro_emissive[i]);
        if (k_hydro_emissive[i][n - 1] == '*'
                ? !strncmp(name, k_hydro_emissive[i], n - 1)
                : !strcmp(name, k_hydro_emissive[i]))
            return 1;
    }
    return 0;
}

static void send_class(const tex_info_t *t, const uint8_t *obj, size_t n, int cls);

/* An emissive texture: its class, and its texels, so the renderer can tell
 * the colour of the light where a surface is drawn from it. */
static void send_emissive(const tex_info_t *t, const uint8_t *obj, size_t n,
                          const uint8_t *rgba)
{
    uint64_t key;
    uint32_t lvl;

    send_class(t, obj, n, MAT_EMISSIVE);
    for (lvl = 0; lvl < 2; lvl++)
        if (level_key(t, obj, n, lvl, &key))
            glide_set_emissive(key, (int)t->w, (int)t->h, rgba);
}

static void send_class(const tex_info_t *t, const uint8_t *obj, size_t n, int cls)
{
    uint64_t key;
    uint32_t lvl;

    for (lvl = 0; lvl < 2; lvl++)
        if (level_key(t, obj, n, lvl, &key))
            glide_set_material_class(key, cls);
}

static uint8_t *read_at(HANDLE h, uint64_t off, size_t n)
{
    LARGE_INTEGER li;
    uint8_t *p;
    DWORD got = 0;

    li.QuadPart = (LONGLONG)off;
    if (n > 0x4000000 || !(p = (uint8_t *)malloc(n ? n : 1)))
        return NULL;
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN) ||
        !ReadFile(h, p, (DWORD)n, &got, NULL) || got != n) {
        free(p);
        return NULL;
    }
    return p;
}

static void sort_archive(const char *r2_path)
{
    HANDLE h = CreateFileA(r2_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    uint8_t hdr[R2_HEADER_SIZE], *dir = NULL;
    uint32_t dir_off, count, i;
    DWORD got = 0;
    char root[MAX_PATH], path[MAX_PATH];
    FILE *report = NULL;
    unsigned tally[MAT_COUNT] = { 0 }, sent = 0, cap = 0, emissive = 0;

    if (h == INVALID_HANDLE_VALUE)
        return;
    if (!ReadFile(h, hdr, sizeof hdr, &got, NULL) || got != sizeof hdr ||
        !r2_header(hdr, sizeof hdr, &dir_off, &count) ||
        !(dir = read_at(h, dir_off, (size_t)count * R2_DIRENT_SIZE))) {
        CloseHandle(h);
        return;
    }
    if (snprintf(root, sizeof root, "%s\\hydro", g_cfg.mods_dir) < (int)sizeof root) {
        CreateDirectoryA(g_cfg.mods_dir, NULL);
        CreateDirectoryA(root, NULL);
        if (snprintf(path, sizeof path, "%s\\materials.txt", root) < (int)sizeof path)
            load_overrides(path);
        if (snprintf(path, sizeof path, "%s\\materials_auto.txt", root) <
            (int)sizeof path && (report = fopen(path, "w")) != NULL)
            fprintf(report,
                    "# Hydro Thunder's track textures, as VCThunder sorted them "
                    "this run.\n# Written every run; do not edit it. To change "
                    "a texture, copy its line\n# into materials.txt beside this "
                    "file and change the class there:\n# none, water, "
                    "waterfall, grass, sand or rock. F10 in a race shows the\n"
                    "# classes: water blue, waterfall cyan, grass green, sand "
                    "yellow, rock red.\n#\n# NAME       class      key of level 0 "
                    "and 1 (where it came from)\n");
    }
    for (i = 0; i < count; i++) {
        r2_entry_t e;
        asset_place_t pl;
        uint8_t *obj, *rgba;
        tex_info_t t;
        size_t on;
        int cls, over;

        r2_entry(dir + (size_t)i * R2_DIRENT_SIZE, &e);
        if ((e.name[0] != 'T' && e.name[0] != 'M') || !e.name[1])
            continue;
        /* Lights, from whatever part of the game they belong to. */
        if (emissive_name(e.name)) {
            on = (size_t)e.size + 4;
            if ((obj = read_at(h, e.off, on)) != NULL) {
                if (tex_parse(obj, on, &t) &&
                    (rgba = (uint8_t *)malloc((size_t)t.w * t.h * 4)) != NULL) {
                    if (tex_decode(&t, obj, on, rgba)) {
                        send_emissive(&t, obj, on, rgba);
                        emissive++;
                    }
                    free(rgba);
                }
                free(obj);
            }
            continue;
        }
        asset_place_r2(e.name, &pl);
        if (strcmp(pl.category, "tracks"))
            continue;
        on = (size_t)e.size + 4;
        if (!(obj = read_at(h, e.off, on)))
            continue;
        if (!tex_parse(obj, on, &t) ||
            !(rgba = (uint8_t *)malloc((size_t)t.w * t.h * 4))) {
            free(obj);
            continue;
        }
        if (s_nnamed == s_named_cap) {
            unsigned nc = s_named_cap ? s_named_cap * 2u : 1024u;
            mat_named_t *g = (mat_named_t *)realloc(s_named, nc * sizeof *g);

            if (g) {
                s_named = g;
                s_named_cap = nc;
            }
        }
        if (s_nnamed < s_named_cap) {
            mat_named_t *m = &s_named[s_nnamed++];
            uint32_t lvl;

            memcpy(m->name, e.name, strlen(e.name) + 1);
            for (lvl = 0; lvl < 2; lvl++) {
                m->key[lvl] = 0;
                if (level_key(&t, obj, on, lvl, &m->key[lvl]))
                    glide_texture_name(m->key[lvl], e.name);
            }
        }
        /* By the name's group where it says (water, ground); anything else
         * -- buildings, signs, boats on the course, the sky -- is none. */
        {
            int decoded = tex_decode(&t, obj, on, rgba);

            cls = hydro_material_class(e.name, decoded ? rgba : NULL, t.w,
                                       t.h);
        }
        if (cls < 0)
            cls = MAT_NONE;
        over = override_for(e.name);
        if (report) {
            uint64_t k0 = 0, k1 = 0;
            level_key(&t, obj, on, 0, &k0);
            level_key(&t, obj, on, 1, &k1);
            fprintf(report, "%-10s %-10s %016llx %016llx (%s%s)\n", e.name,
                    tex_material_name(over >= 0 ? over : cls),
                    (unsigned long long)k0, (unsigned long long)k1,
                    over >= 0 ? "set by name; it guessed " : "guessed",
                    over >= 0 ? tex_material_name(cls) : "");
        }
        if (over >= 0)
            cls = over;
        tally[cls]++;
        if (cls != MAT_NONE) {
            send_class(&t, obj, on, cls);
            sent++;
            if (s_nsorted == cap) {
                unsigned nc = cap ? cap * 2u : 256u;
                mat_sorted_t *g = (mat_sorted_t *)realloc(s_sorted, nc * sizeof *g);
                if (g) {
                    s_sorted = g;
                    cap = nc;
                }
            }
            if (s_nsorted < cap) {
                memcpy(s_sorted[s_nsorted].name, e.name, strlen(e.name) + 1);
                s_sorted[s_nsorted].cls = cls;
                s_nsorted++;
            }
        }
        free(rgba);
        free(obj);
    }
    if (report)
        fclose(report);
    free(dir);
    CloseHandle(h);
    LOGI("materials: Hydro's track textures sorted: %u water, %u waterfall, "
         "%u grass, %u sand, %u rock, %u none; %u sent to the renderer",
         tally[MAT_WATER], tally[MAT_WATERFALL], tally[MAT_GRASS],
         tally[MAT_SAND], tally[MAT_ROCK], tally[MAT_NONE], sent);
    LOGI("materials: %u textures give off light", emissive);
}

void materials_r2_opened(const char *path)
{
    if (s_done || !path || !G || strcmp(G->id, "hydro") || !is_ht_r2(path))
        return;
    s_done = 1;
    sort_archive(path);
    /* The player's props (props\\<name>\\prop.txt), now that the track
     * textures' names are known. */
    user_props_load();
    /* The water effects' riverbed is placed in the world, so the renderer
     * reads the camera (_Xfm_aStack's element 0) and the projection scale
     * (_Viewport_zscreen) as each frame's water is drawn. Hydro's w is
     * its camera distance times 1/0.183: measured from the water's corners,
     * which land on themselves frame to frame at that scale (to 0.3 of a
     * w unit, median, over 5262 corners) and drift at any other. */
    glide_camera_source(G->xfm_stack, G->viewport_zscreen, 0.183f);
}

void materials_replaced(const char *name, uint32_t fmt, uint32_t w, uint32_t h,
                        uint32_t bpp, const uint8_t *texels)
{
    unsigned i;

    for (i = 0; i < s_nsorted; i++)
        if (!_stricmp(s_sorted[i].name, name)) {
            glide_set_material_class(tex_hd_key(fmt, w, h, texels,
                                                (size_t)w * h * bpp),
                                     s_sorted[i].cls);
            return;
        }
}
