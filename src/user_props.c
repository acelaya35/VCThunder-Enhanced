/* user_props.c -- the player's own props: props\<name>\prop.txt.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Each folder under props\ beside VCThunder.exe that holds a prop.txt is one
 * prop: a model (Wavefront .obj), a texture (.png) and where it grows --
 * on which ground, on which courses, on which of the course's textures, how
 * thick, how big. They are read once Hydro's HT.R2 has been sorted
 * (materials.c), as `textures =` names its textures, and handed to the
 * renderer (vglAddUserProp), which places and draws them as it does its own
 * props, under [graphics] prop_density. docs/props.md is the format.
 *
 * Nothing here reads the game's files: a prop is only what the player put
 * in its folder.
 */
#include "vcthunder.h"
#include "asset_codec.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What vglAddUserProp takes, in this order (renderer/win32/gpu.c). */
enum {
    UP_CLASSES, UP_TRACKS, UP_NOT_TRACKS, UP_DENSITY, UP_SPACING, UP_HEIGHT,
    UP_VARIATION, UP_SWAY, UP_MIN_UP, UP_MAX_UP, UP_REACH, UP_FLAGS,
    UP_WIDTH, UP_THIN, UP_COUNT
};
enum {
    UPF_CLEAR_WATER = 1, UPF_NO_SHADOW = 2, UPF_TEXTURES = 4, UPF_CUTOUT = 8,
    UPF_HANG = 16
};

/* A vertex as the renderer takes it: position, facing, u v, colour. */
#define UV_FLOATS 11

#define UP_MAX_VERTS (3u * 65536u)

typedef struct {
    float *v;                           /* x y z r g b, as read              */
    float *t;                           /* u v                               */
    float *n;                           /* x y z                             */
    unsigned nv, nt, nn, cv, ct, cn;
    float *out;                         /* UV_FLOATS a vertex                */
    unsigned nout, cout;
} obj_t;

static int grow(float **a, unsigned *cap, unsigned need, unsigned per)
{
    float *g;
    unsigned nc;

    if (need <= *cap)
        return 1;
    nc = *cap ? *cap * 2u : 1024u;
    while (nc < need)
        nc *= 2u;
    g = (float *)realloc(*a, (size_t)nc * per * sizeof **a);
    if (!g)
        return 0;
    *a = g;
    *cap = nc;
    return 1;
}

/* An index as the face line has it: 1-based, or negative from the end. */
static int obj_index(long i, unsigned n)
{
    if (i > 0 && (unsigned long)i <= n)
        return (int)(i - 1);
    if (i < 0 && (unsigned long)-i <= n)
        return (int)((long)n + i);
    return -1;
}

static int obj_corner(obj_t *o, const char *tok, float out[UV_FLOATS])
{
    long vi = 0, ti = 0, ni = 0;
    const char *s = tok;
    char *end;
    int v, t, n;

    vi = strtol(s, &end, 10);
    s = end;
    if (*s == '/') {
        s++;
        if (*s != '/') {
            ti = strtol(s, &end, 10);
            s = end;
        }
        if (*s == '/') {
            s++;
            ni = strtol(s, &end, 10);
        }
    }
    v = obj_index(vi, o->nv);
    if (v < 0)
        return 0;
    t = ti ? obj_index(ti, o->nt) : -1;
    n = ni ? obj_index(ni, o->nn) : -1;
    memcpy(out, o->v + v * 6, 12);
    memcpy(out + 8, o->v + v * 6 + 3, 12);
    if (n >= 0)
        memcpy(out + 3, o->n + n * 3, 12);
    else
        out[3] = out[4] = out[5] = 0.0f;
    if (t >= 0) {
        out[6] = o->t[t * 2];
        out[7] = 1.0f - o->t[t * 2 + 1];    /* .obj's v runs up */
    } else {
        out[6] = out[7] = 0.0f;
    }
    return 1;
}

static int obj_emit(obj_t *o, const float c[UV_FLOATS])
{
    if (o->nout >= UP_MAX_VERTS ||
        !grow(&o->out, &o->cout, o->nout + 1, UV_FLOATS))
        return 0;
    memcpy(o->out + (size_t)o->nout * UV_FLOATS, c, UV_FLOATS * 4);
    o->nout++;
    return 1;
}

/* A face's own facing, for corners the file gave none. */
static void face_normal(float *a, float *b, float *c)
{
    float e1[3], e2[3], n[3], l;
    int k;

    for (k = 0; k < 3; k++) {
        e1[k] = b[k] - a[k];
        e2[k] = c[k] - a[k];
    }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(l > 0.0f))
        return;
    for (k = 0; k < 3; k++) {
        float *p[3] = { a, b, c };
        int q;

        for (q = 0; q < 3; q++)
            if (p[q][3] == 0.0f && p[q][4] == 0.0f && p[q][5] == 0.0f) {
                p[q][3] = n[0] / l; p[q][4] = n[1] / l; p[q][5] = n[2] / l;
            }
        break;
    }
}

static int obj_load(const char *path, obj_t *o, char *why, size_t whysz)
{
    FILE *f = fopen(path, "r");
    char line[1024];

    memset(o, 0, sizeof *o);
    if (!f) {
        if (snprintf(why, whysz, "%s could not be opened", path) < 0)
            why[0] = 0;
        return 0;
    }
    while (fgets(line, sizeof line, f)) {
        char *s = line;

        while (*s == ' ' || *s == '\t')
            s++;
        if (s[0] == 'v' && (s[1] == ' ' || s[1] == '\t')) {
            float *p;

            if (!grow(&o->v, &o->cv, o->nv + 1, 6))
                break;
            p = o->v + o->nv * 6;
            p[0] = p[1] = p[2] = 0.0f;
            p[3] = p[4] = p[5] = 1.0f;
            /* x y z, and the common extension's r g b (0..1) after them. */
            sscanf(s + 2, "%f %f %f %f %f %f", &p[0], &p[1], &p[2], &p[3],
                   &p[4], &p[5]);
            o->nv++;
        } else if (s[0] == 'v' && s[1] == 't') {
            if (!grow(&o->t, &o->ct, o->nt + 1, 2))
                break;
            o->t[o->nt * 2] = o->t[o->nt * 2 + 1] = 0.0f;
            sscanf(s + 3, "%f %f", &o->t[o->nt * 2], &o->t[o->nt * 2 + 1]);
            o->nt++;
        } else if (s[0] == 'v' && s[1] == 'n') {
            if (!grow(&o->n, &o->cn, o->nn + 1, 3))
                break;
            o->n[o->nn * 3] = o->n[o->nn * 3 + 1] = o->n[o->nn * 3 + 2] = 0.0f;
            sscanf(s + 3, "%f %f %f", &o->n[o->nn * 3], &o->n[o->nn * 3 + 1],
                   &o->n[o->nn * 3 + 2]);
            o->nn++;
        } else if (s[0] == 'f' && (s[1] == ' ' || s[1] == '\t')) {
            /* A polygon, as a fan from its first corner. */
            float c[64][UV_FLOATS];
            int nc = 0, k;
            char *tok = strtok(s + 2, " \t\r\n");

            while (tok && nc < 64) {
                if (obj_corner(o, tok, c[nc]))
                    nc++;
                tok = strtok(NULL, " \t\r\n");
            }
            for (k = 1; k + 1 < nc; k++) {
                float a[UV_FLOATS], b[UV_FLOATS], d[UV_FLOATS];

                memcpy(a, c[0], sizeof a);
                memcpy(b, c[k], sizeof b);
                memcpy(d, c[k + 1], sizeof d);
                face_normal(a, b, d);
                if (!obj_emit(o, a) || !obj_emit(o, b) || !obj_emit(o, d))
                    break;
            }
        }
    }
    fclose(f);
    if (o->nout < 3) {
        if (snprintf(why, whysz, "%s has no faces", path) < 0)
            why[0] = 0;
        return 0;
    }
    return 1;
}

static void obj_free(obj_t *o)
{
    free(o->v);
    free(o->t);
    free(o->n);
    free(o->out);
    memset(o, 0, sizeof *o);
}

/* Stood on its base: the lowest point at 0, centred across, a height of 1.
 * Its half-width at that height for the shadow it casts. */
static float obj_normalise(obj_t *o, float *width, int hang)
{
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    float h, cx, cz, wx, wz;
    unsigned i;
    int k;

    for (i = 0; i < o->nout; i++)
        for (k = 0; k < 3; k++) {
            float x = o->out[i * UV_FLOATS + k];

            if (x < lo[k]) lo[k] = x;
            if (x > hi[k]) hi[k] = x;
        }
    h = hi[1] - lo[1];
    if (!(h > 1e-6f))
        h = fmaxf(hi[0] - lo[0], fmaxf(hi[2] - lo[2], 1.0f));
    cx = (lo[0] + hi[0]) * 0.5f;
    cz = (lo[2] + hi[2]) * 0.5f;
    for (i = 0; i < o->nout; i++) {
        float *p = o->out + (size_t)i * UV_FLOATS;
        float l;

        p[0] = (p[0] - cx) / h;
        /* Stood on its lowest point, or hung from its highest. */
        p[1] = hang ? (p[1] - hi[1]) / h : (p[1] - lo[1]) / h;
        p[2] = (p[2] - cz) / h;
        l = sqrtf(p[3] * p[3] + p[4] * p[4] + p[5] * p[5]);
        if (l > 0.0f) {
            p[3] /= l; p[4] /= l; p[5] /= l;
        } else {
            p[4] = 1.0f;
        }
    }
    wx = (hi[0] - lo[0]) * 0.5f / h;
    wz = (hi[2] - lo[2]) * 0.5f / h;
    *width = fmaxf(wx, wz);
    return h;
}

/* ---- prop.txt ----------------------------------------------------------- */

typedef struct {
    char model[MAX_PATH], texture[MAX_PATH];
    char textures[1024];
    int params[UP_COUNT];
    float color[3];
} prop_def_t;

static char *trim(char *s)
{
    char *e;

    while (*s == ' ' || *s == '\t')
        s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' ||
                     e[-1] == '\n'))
        *--e = 0;
    return s;
}

static int yes(const char *v)
{
    return !_stricmp(v, "yes") || !_stricmp(v, "true") || !_stricmp(v, "on") ||
           !strcmp(v, "1");
}

/* A list of courses: their letters' bits. */
static int track_bits(const char *list, const char *dir, const char *key)
{
    char buf[512], *tok, *ctx = NULL;
    int bits = 0;

    snprintf(buf, sizeof buf, "%s", list);
    for (tok = strtok_s(buf, ",;", &ctx); tok; tok = strtok_s(NULL, ",;", &ctx)) {
        char *t = trim(tok);
        char c;

        if (!*t)
            continue;
        if (!(c = asset_track_letter(t)))
            LOGW("props: %s: %s names \"%s\", which is not a Hydro course; "
                 "it is left out", dir, key, t);
        else
            bits |= 1 << (c - 'A');
    }
    return bits;
}

static int ground_bits(const char *list, const char *dir)
{
    char buf[256], *tok, *ctx = NULL;
    int bits = 0;

    snprintf(buf, sizeof buf, "%s", list);
    for (tok = strtok_s(buf, ",;", &ctx); tok; tok = strtok_s(NULL, ",;", &ctx)) {
        char *t = trim(tok);

        if (!_stricmp(t, "grass")) bits |= 1 << 3;
        else if (!_stricmp(t, "sand")) bits |= 1 << 4;
        else if (!_stricmp(t, "rock")) bits |= 1 << 5;
        else if (*t)
            LOGW("props: %s: grows_on \"%s\" is not grass, sand or rock", dir, t);
    }
    return bits;
}

static int parse_def(const char *dir, const char *file, prop_def_t *d)
{
    FILE *f = fopen(file, "r");
    char line[1200];
    float slope_min = 0.0f, slope_max = 35.0f;

    memset(d, 0, sizeof *d);
    d->params[UP_CLASSES] = 1 << 3;
    d->params[UP_DENSITY] = 300;
    d->params[UP_SPACING] = 3000;
    d->params[UP_HEIGHT] = 3000;
    d->params[UP_VARIATION] = 20;
    d->params[UP_SWAY] = 0;
    d->params[UP_REACH] = 4000;
    d->params[UP_THIN] = 1400;
    d->color[0] = d->color[1] = d->color[2] = 0.7f;
    if (!f)
        return 0;
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line), *eq, *k, *v, *hash;

        if ((hash = strchr(s, ';')) && hash > s && (hash[-1] == ' ' || hash[-1] == '\t'))
            *hash = 0;      /* a comment after a value */
        if (!*s || *s == '#' || *s == ';')
            continue;
        if (!(eq = strchr(s, '='))) {
            LOGW("props: %s: \"%s\" is not key = value", dir, s);
            continue;
        }
        *eq = 0;
        k = trim(s);
        v = trim(eq + 1);
        if (!_stricmp(k, "model")) {
            if (snprintf(d->model, sizeof d->model, "%s\\%s", dir, v) >=
                (int)sizeof d->model)
                d->model[0] = 0;
        } else if (!_stricmp(k, "texture")) {
            if (snprintf(d->texture, sizeof d->texture, "%s\\%s", dir, v) >=
                (int)sizeof d->texture)
                d->texture[0] = 0;
        } else if (!_stricmp(k, "grows_on"))
            d->params[UP_CLASSES] = ground_bits(v, dir);
        else if (!_stricmp(k, "tracks"))
            d->params[UP_TRACKS] = track_bits(v, dir, "tracks");
        else if (!_stricmp(k, "not_tracks"))
            d->params[UP_NOT_TRACKS] = track_bits(v, dir, "not_tracks");
        else if (!_stricmp(k, "textures"))
            snprintf(d->textures, sizeof d->textures, "%s", v);
        else if (!_stricmp(k, "density"))
            d->params[UP_DENSITY] = (int)(atof(v) * 10.0);
        else if (!_stricmp(k, "spacing"))
            d->params[UP_SPACING] = (int)(atof(v) * 100.0);
        else if (!_stricmp(k, "height"))
            d->params[UP_HEIGHT] = (int)(atof(v) * 100.0);
        else if (!_stricmp(k, "variation"))
            d->params[UP_VARIATION] = atoi(v);
        else if (!_stricmp(k, "sway"))
            d->params[UP_SWAY] = atoi(v);
        else if (!_stricmp(k, "slope_min"))
            slope_min = (float)atof(v);
        else if (!_stricmp(k, "slope_max"))
            slope_max = (float)atof(v);
        else if (!_stricmp(k, "reach"))
            d->params[UP_REACH] = atoi(v);
        else if (!_stricmp(k, "thin_from"))
            d->params[UP_THIN] = atoi(v);
        else if (!_stricmp(k, "clear_of_water"))
            d->params[UP_FLAGS] = yes(v) ? d->params[UP_FLAGS] | UPF_CLEAR_WATER
                                         : d->params[UP_FLAGS] & ~UPF_CLEAR_WATER;
        else if (!_stricmp(k, "shadow"))
            d->params[UP_FLAGS] = yes(v) ? d->params[UP_FLAGS] & ~UPF_NO_SHADOW
                                         : d->params[UP_FLAGS] | UPF_NO_SHADOW;
        else if (!_stricmp(k, "cutout"))
            d->params[UP_FLAGS] = yes(v) ? d->params[UP_FLAGS] | UPF_CUTOUT
                                         : d->params[UP_FLAGS] & ~UPF_CUTOUT;
        else if (!_stricmp(k, "hang"))
            d->params[UP_FLAGS] = yes(v) ? d->params[UP_FLAGS] | UPF_HANG
                                         : d->params[UP_FLAGS] & ~UPF_HANG;
        else if (!_stricmp(k, "color"))
            sscanf(v, "%f , %f , %f", &d->color[0], &d->color[1], &d->color[2]);
        else
            LOGW("props: %s: unknown key \"%s\"", dir, k);
    }
    fclose(f);
    if (d->params[UP_DENSITY] < 0) d->params[UP_DENSITY] = 0;
    if (d->params[UP_DENSITY] > 950) d->params[UP_DENSITY] = 950;
    if (d->params[UP_SPACING] < 200) d->params[UP_SPACING] = 200;
    if (d->params[UP_HEIGHT] < 10) d->params[UP_HEIGHT] = 10;
    if (d->params[UP_VARIATION] < 0) d->params[UP_VARIATION] = 0;
    if (d->params[UP_VARIATION] > 90) d->params[UP_VARIATION] = 90;
    if (d->params[UP_SWAY] < 0) d->params[UP_SWAY] = 0;
    if (d->params[UP_SWAY] > 300) d->params[UP_SWAY] = 300;
    if (d->params[UP_REACH] < 100) d->params[UP_REACH] = 100;
    if (d->params[UP_REACH] > 7500) d->params[UP_REACH] = 7500;
    if (slope_min < 0.0f) slope_min = 0.0f;
    if (slope_max > 180.0f) slope_max = 180.0f;
    /* The ground's tilt from level, as the facing's height. */
    d->params[UP_MAX_UP] = (int)(cosf(slope_min * 3.14159265f / 180.0f) * 1000.0f) + 10;
    d->params[UP_MIN_UP] = (int)(cosf(slope_max * 3.14159265f / 180.0f) * 1000.0f);
    return 1;
}

static void add_texture_key(uint64_t key, void *ctx)
{
    glide_user_prop_texture(*(int *)ctx, key);
}

static void load_one(const char *dir, const char *name)
{
    char file[MAX_PATH], why[200];
    prop_def_t d;
    obj_t o;
    uint8_t *rgba = NULL, solid[4];
    uint32_t w = 1, h = 1;
    float width = 0.3f;
    int id;

    if (snprintf(file, sizeof file, "%s\\prop.txt", dir) >= (int)sizeof file)
        return;
    if (!parse_def(dir, file, &d))
        return;
    if (!d.model[0]) {
        LOGW("props: %s: no model = in prop.txt; left out", name);
        return;
    }
    if (!d.params[UP_CLASSES]) {
        LOGW("props: %s: grows_on names no ground; left out", name);
        return;
    }
    why[0] = 0;
    if (!obj_load(d.model, &o, why, sizeof why)) {
        LOGW("props: %s: %s; left out", name, why);
        obj_free(&o);
        return;
    }
    obj_normalise(&o, &width, (d.params[UP_FLAGS] & UPF_HANG) != 0);
    d.params[UP_WIDTH] = (int)(width * 1000.0f);
    if (d.texture[0]) {
        FILE *f = fopen(d.texture, "rb");
        uint8_t *png = NULL;
        long n = 0;

        if (f && !fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 &&
            !fseek(f, 0, SEEK_SET) && (png = (uint8_t *)malloc((size_t)n)) &&
            fread(png, 1, (size_t)n, f) == (size_t)n) {
            if (!png_read(png, (size_t)n, &rgba, &w, &h, why, sizeof why)) {
                LOGW("props: %s: %s: %s; drawn in its color instead", name,
                     d.texture, why);
                rgba = NULL;
            }
        } else {
            LOGW("props: %s: %s could not be read; drawn in its color instead",
                 name, d.texture);
        }
        if (f)
            fclose(f);
        free(png);
        if (rgba && w * h <= 16u * 1024u * 1024u) {
            uint32_t i;

            for (i = 0; i < w * h && !(d.params[UP_FLAGS] & UPF_CUTOUT); i++)
                if (rgba[i * 4 + 3] < 128)
                    d.params[UP_FLAGS] |= UPF_CUTOUT;
        }
    }
    if (!rgba) {
        int k;

        for (k = 0; k < 3; k++) {
            float c = d.color[k] > 1.0f ? d.color[k] / 255.0f : d.color[k];

            solid[k] = (uint8_t)(c < 0.0f ? 0 : c > 1.0f ? 255 : c * 255.0f + 0.5f);
        }
        solid[3] = 255;
        w = h = 1;
    }
    if (d.textures[0])
        d.params[UP_FLAGS] |= UPF_TEXTURES;
    id = glide_user_prop(d.params, UP_COUNT, o.out, (int)o.nout,
                         rgba ? rgba : solid, (int)w, (int)h);
    if (id < 0) {
        LOGW("props: %s: the renderer took no more props (GPU renderer only, "
             "up to 32)", name);
    } else {
        unsigned matched = 0;

        if (d.textures[0]) {
            char buf[1024], *tok, *ctx = NULL;

            snprintf(buf, sizeof buf, "%s", d.textures);
            for (tok = strtok_s(buf, ",;", &ctx); tok;
                 tok = strtok_s(NULL, ",;", &ctx)) {
                char *t = trim(tok);
                unsigned m = *t ? materials_find_textures(t, add_texture_key, &id)
                                : 0;

                if (*t && !m)
                    LOGW("props: %s: textures = %s matches none of Hydro's "
                         "track textures", name, t);
                matched += m;
            }
        }
        LOGI("props: %s: %u triangles, %ux%u texture, on %s%s%s%s", name,
             o.nout / 3u, w, h,
             (d.params[UP_CLASSES] & (1 << 3)) ? "grass " : "",
             (d.params[UP_CLASSES] & (1 << 4)) ? "sand " : "",
             (d.params[UP_CLASSES] & (1 << 5)) ? "rock " : "",
             d.textures[0] ? "(named textures)" : "");
        if (d.textures[0])
            LOGI("props: %s: %u textures by name", name, matched);
    }
    free(rgba);
    obj_free(&o);
}

void user_props_load(void)
{
    WIN32_FIND_DATAA fd;
    HANDLE fh;
    char pat[MAX_PATH], dir[MAX_PATH];
    unsigned n = 0;

    fh = FindFirstFileA("props\\*", &fd);
    if (fh == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            fd.cFileName[0] == '.' || fd.cFileName[0] == '_')
            continue;
        if (snprintf(dir, sizeof dir, "props\\%s", fd.cFileName) >=
                (int)sizeof dir ||
            snprintf(pat, sizeof pat, "%s\\prop.txt", dir) >= (int)sizeof pat)
            continue;
        if (GetFileAttributesA(pat) == INVALID_FILE_ATTRIBUTES)
            continue;
        load_one(dir, fd.cFileName);
        n++;
    } while (FindNextFileA(fh, &fd));
    FindClose(fh);
    if (n)
        LOGI("props: %u of the player's props read from props\\", n);
}
