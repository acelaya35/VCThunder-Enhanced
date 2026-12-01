/* asset_codec.c -- Hydro Thunder's R2 assets, decoded without the game.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * See asset_codec.h for every layout this file reads. Nothing here knows
 * about Windows, files or the game process: bytes in, bytes out.
 */
#include "asset_codec.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}
static const uint8_t *memmem_(const uint8_t *h, size_t hn, const char *nd,
                              size_t nn)
{
    size_t i;
    if (nn > hn)
        return NULL;
    for (i = 0; i + nn <= hn; i++)
        if (h[i] == (uint8_t)nd[0] && !memcmp(h + i, nd, nn))
            return h + i;
    return NULL;
}

static float rdf(const uint8_t *p)
{
    uint32_t u = rd32(p);
    float f;

    memcpy(&f, &u, sizeof f);
    return isfinite(f) ? f : 0.0f;
}
static void wr32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

/* ---- abuf --------------------------------------------------------------- */
void abuf_free(abuf_t *b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

static int abuf_grow(abuf_t *b, size_t more)
{
    size_t cap;
    uint8_t *np;

    if (b->oom)
        return 0;
    if (b->n + more <= b->cap)
        return 1;
    cap = b->cap ? b->cap : 4096;
    while (cap < b->n + more)
        cap *= 2;
    np = (uint8_t *)realloc(b->p, cap);
    if (!np) {
        b->oom = 1;
        return 0;
    }
    b->p = np;
    b->cap = cap;
    return 1;
}

void abuf_put(abuf_t *b, const void *p, size_t n)
{
    if (!n || !abuf_grow(b, n))
        return;
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

void abuf_printf(abuf_t *b, const char *fmt, ...)
{
    va_list ap;
    int need;

    va_start(ap, fmt);
    need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0 || !abuf_grow(b, (size_t)need + 1))
        return;
    va_start(ap, fmt);
    vsnprintf((char *)b->p + b->n, (size_t)need + 1, fmt, ap);
    va_end(ap);
    b->n += (size_t)need;
}

/* ---- archive ------------------------------------------------------------ */
int r2_header(const uint8_t *hdr, size_t n, uint32_t *dir_off,
              uint32_t *count)
{
    if (n < R2_HEADER_SIZE || rd32(hdr + 0x14) != R2_HEADER_SIZE)
        return 0;
    *dir_off = rd32(hdr + 0x20);
    *count = rd32(hdr + 0x2c);
    return *count > 0 && *count < 1000000u;
}

void r2_entry(const uint8_t rec[R2_DIRENT_SIZE], r2_entry_t *e)
{
    size_t i;

    e->off = rd32(rec);
    e->size = rd32(rec + 4);
    e->nref = rd32(rec + 8);
    for (i = 0; i < R2_NAME_LEN && rec[12 + i]; i++) {
        uint8_t c = rec[12 + i];
        /* A name becomes a file name: nothing a path could trip on. */
        e->name[i] = (char)((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                            (c >= 'a' && c <= 'z') || c == '_' ? c : '-');
    }
    e->name[i] = '\0';
}

typedef struct { const char *code, *name; } code_name_t;

static const code_name_t k_tracks[] = {
    { "LOO1", "Thunder Park" },     { "LOO2", "Hydro Speedway" },
    { "LOO3", "Loop 3" },           { "LOSA", "Test Track" },
    { "CHIN", "Far East" },         { "GREE", "Greek Isles" },
    { "NEWY", "New York Disaster" },{ "NILE", "Nile Adventure" },
    { "ARCT", "Arctic Circle" },    { "PWEL", "Lake Powell" },
    { "VENI", "Venice Canals" },    { "AMAZ", "Lost Island" },
    { "GRAV", "Ship Graveyard" },
};

/* The second letter of an R2 name. */
static const struct { char letter; const char *name; } k_track_letters[] = {
    { 'A', "Arctic Circle" }, { 'C', "Far East" },     { 'G', "Ship Graveyard" },
    { 'J', "Lost Island" },   { 'L', "Test Track" },   { 'M', "Loop 3" },
    { 'N', "Nile Adventure" },{ 'P', "Lake Powell" },  { 'R', "Greek Isles" },
    { 'V', "Venice Canals" }, { 'X', "Thunder Park" }, { 'Y', "New York Disaster" },
    { 'Z', "Hydro Speedway" },
};

/* Boat codes, with the damage (D...) and size (TINH/TINL) variants filed
 * under the boat they belong to. */
static const code_name_t k_boats[] = {
    { "BANS", "Banshee" },        { "DBAN", "Banshee" },
    { "TIDA", "Tidal Blade" },    { "DTID", "Tidal Blade" },
    { "RADH", "Rad Hazard" },
    { "MISS", "Miss Behave" },    { "DMIS", "Miss Behave" },
    { "DAMN", "Damn The Torpedoes" }, { "DDAM", "Damn The Torpedoes" },
    { "CUTT", "Cut Throat" },     { "DCUT", "Cut Throat" },
    { "RAZR", "Razorback" },      { "DRAZ", "Razorback" },
    { "THRE", "Thresher" },       { "DTHR", "Thresher" },
    { "MIDW", "Midway" },         { "DMID", "Midway" },
    { "SEAD", "Chumdinger" },
    { "COPB", "Armed Response" },
    { "HOVR", "Blowfish" },
    { "TINY", "Tinytanic" },      { "TINH", "Tinytanic" }, { "TINL", "Tinytanic" },
    { "SEC1", "Secret 1" },       { "SEC2", "Secret 2" },
    { "SEC3", "Secret 3" },       { "SEC4", "Secret 4" },
};

static const char *lookup(const code_name_t *t, size_t n, const char *code)
{
    size_t i;

    for (i = 0; i < n; i++)
        if (!strncmp(t[i].code, code, 4))
            return t[i].name;
    return NULL;
}

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

void asset_place_r2(const char *name, asset_place_t *out)
{
    size_t i, len = strlen(name);
    char c = len > 1 ? name[1] : '\0';

    out->category = "other";
    out->group = "Unsorted";
    /* S_S<boat><LO|ME|HI>A0: an engine, filed with its boat. */
    if (len >= 7 && name[0] == 'S' && name[2] == 'S') {
        const char *b = lookup(k_boats, COUNT(k_boats), name + 3);
        out->category = "boats";
        out->group = b ? b : "Common";
        return;
    }
    if (c == 'B') {
        const char *b = len >= 7 ? lookup(k_boats, COUNT(k_boats), name + 3)
                                 : NULL;
        out->category = "boats";
        out->group = b ? b : "Common";
        return;
    }
    for (i = 0; i < COUNT(k_track_letters); i++)
        if (k_track_letters[i].letter == c) {
            out->category = "tracks";
            out->group = k_track_letters[i].name;
            return;
        }
    switch (c) {
    case '_': out->category = "shared";  out->group = "Common"; break;
    case 'W': out->category = "menus";   out->group = "Menus";  break;
    case 'H': out->category = "hud";     out->group = "HUD";    break;
    case '1': case '2': case '3':
        out->category = "attract"; out->group = "Attract"; break;
    default: break;
    }
}

void asset_place_csh(const char *file, asset_place_t *out)
{
    const char *n;

    out->category = "other";
    out->group = "Unsorted";
    if (strlen(file) < 5)
        return;
    if ((n = lookup(k_tracks, COUNT(k_tracks), file + 1)) != NULL) {
        out->category = "tracks";
        out->group = n;
    } else if ((n = lookup(k_boats, COUNT(k_boats), file + 1)) != NULL) {
        out->category = "boats";
        out->group = n;
    } else if (!strncmp(file + 1, "COMM", 4) || !strncmp(file + 1, "GAME", 4)) {
        out->category = "shared";
        out->group = "Common";
    } else if (!strncmp(file + 1, "WRAP", 4)) {
        out->category = "menus";
        out->group = "Menus";
    } else if (!strncmp(file + 1, "DIAG", 4)) {
        out->group = "Diagnostics";
    }
}

/* Offroad's tracks, by the second letter of a name: their own names, read
 * from the game's track table (the track model each title names). */
static const struct { char letter; const char *name; } k_or_tracks[] = {
    { 'A', "Cliffhanger" },     { 'D', "High Octane" },
    { 'E', "Double Barrel" },   { 'F', "Carnie o' Chaos" },
    { 'I', "Airtime" },         { 'J', "Alpine Air" },
    { 'L', "Eight Bowl" },      { 'M', "Tunnel Vision" },
    { 'O', "Over 'N' Under" },  { 'T', "Track T" },
};

/* Offroad's trucks, by the code in a name (4 letters, or 3 after '_'): the
 * twelve a player drives, each also raced by the computer under a
 * three-letter code. Kodiak, Patriot and Brigadier are not among them and
 * keep their model codes' names. */
static const code_name_t k_or_trucks[] = {
    { "NEWR", "Hyena" },        { "RAV", "Hyena" },
    { "OUTL", "Outlaw" },       { "OUT", "Outlaw" },
    { "F150", "General" },      { "150S", "General" },  { "GEN", "General" },
    { "HUMM", "Thrasher" },     { "HUMS", "Thrasher" }, { "HUM", "Thrasher" },
    { "SPT", "Silver Streak" }, { "SIL", "Silver Streak" },
    { "SUB", "Snake Eyes" },
    { "BIG1", "Chieftain" },    { "BG15", "Chieftain" }, { "CHF", "Chieftain" },
    { "BAD", "Bad Omen" },      { "BADS", "Bad Omen" },
    { "NIN", "Nitro Ninja" },
    { "IMPR", "Wildcat" },      { "PRZZ", "Wildcat" },  { "CAT", "Wildcat" },
    { "BUGC", "Dust Devil" },   { "BUGS", "Dust Devil" }, { "BUG", "Dust Devil" },
    { "RALL", "Stinger" },      { "RAL", "Stinger" },
    { "KODI", "Kodiak (unlisted)" },    { "KODS", "Kodiak (unlisted)" },
    { "PATR", "Patriot (unlisted)" },   { "PATS", "Patriot (unlisted)" },
    { "BRIG", "Brigadier (unlisted)" }, { "BIRG", "Brigadier (unlisted)" },
    { "BRGS", "Brigadier (unlisted)" },
};

static const char *or_truck(const char *code4)
{
    char c[5];
    size_t i, j = 0;

    for (i = 0; i < 4 && code4[i]; i++)
        if (code4[i] != '_')
            c[j++] = code4[i];
    c[j] = '\0';
    for (i = 0; i < sizeof k_or_trucks / sizeof k_or_trucks[0]; i++)
        if (!strncmp(k_or_trucks[i].code, c, strlen(k_or_trucks[i].code)) &&
            strlen(k_or_trucks[i].code) <= j)
            return k_or_trucks[i].name;
    return NULL;
}

void asset_place_offroad(const char *name, asset_place_t *out)
{
    size_t i, len = strlen(name);
    char c = len > 1 ? name[1] : '\0';

    out->category = "other";
    out->group = "Unsorted";
    if (c == 'V') {
        const char *t = len >= 7 ? or_truck(name + 3) : NULL;
        out->category = "trucks";
        out->group = t ? t : "Common";
        return;
    }
    for (i = 0; i < sizeof k_or_tracks / sizeof k_or_tracks[0]; i++)
        if (k_or_tracks[i].letter == c) {
            out->category = "tracks";
            out->group = k_or_tracks[i].name;
            return;
        }
    switch (c) {
    case '_': out->category = "shared";  out->group = "Common";       break;
    case 'G': out->category = "shared";  out->group = "Battle modes"; break;
    case 'W': out->category = "menus";   out->group = "Menus";        break;
    case 'H': out->category = "hud";     out->group = "HUD";          break;
    case 'S': out->category = "shared";  out->group = "Stadium";      break;
    case '0': out->category = "attract"; out->group = "Attract";      break;
    default: break;
    }
}

int tagrec_samples(const uint8_t *p, size_t n, sample_info_t *out, int max)
{
    static const char begin[] = "BEGIN_RECORD";
    size_t at = 0;
    int count = 0;

    while (at + sizeof begin <= n && count < max) {
        const uint8_t *rec = memmem_(p + at, n - at, begin, sizeof begin);
        const uint8_t *end;
        sample_info_t si;
        int have_rate = 0;
        size_t k;

        if (!rec)
            break;
        end = memmem_(rec + 1, n - (size_t)(rec + 1 - p), begin, sizeof begin);
        if (!end)
            end = p + n;
        memset(&si, 0, sizeof si);
        for (k = 0; rec + k < end; k++) {
            static const char *const tags[] = { "SAMPLE_FULL_PATH",
                                                "SAMPLE_SIZE", "SAMPLE_RATE" };
            int t;
            for (t = 0; t < 3; t++) {
                size_t tl = strlen(tags[t]) + 1;
                const uint8_t *v = rec + k + tl + 1;
                if (rec + k + tl + 1 > end ||
                    memcmp(rec + k, tags[t], tl))
                    continue;
                if (t == 0 && rec[k + tl] == 0) {
                    const uint8_t *z = memchr(v, 0, (size_t)(end - v));
                    const uint8_t *b = v, *dot = NULL, *q;
                    size_t m = 0;
                    if (!z)
                        continue;
                    for (q = v; q < z; q++)
                        if (*q == '\\' || *q == '/')
                            b = q + 1;
                    for (q = b; q < z; q++)
                        if (*q == '.')
                            dot = q;
                    for (q = b; q < (dot ? dot : z) && m < R2_NAME_LEN - 1; q++)
                        si.stem[m++] = (char)(*q >= 'a' && *q <= 'z' ? *q - 32 : *q);
                    si.stem[m] = '\0';
                } else if (t > 0 && rec[k + tl] == 2 && v + 4 <= end) {
                    if (t == 1) si.size = rd32(v);
                    else { si.rate = rd32(v); have_rate = 1; }
                }
            }
        }
        if (have_rate && si.rate)
            out[count++] = si;
        at = (size_t)(end - p);
    }
    return count;
}

/* ---- textures ----------------------------------------------------------- */
static uint32_t fmt_bpp(uint32_t fmt)
{
    switch (fmt) {
    case TEX_RGB_332: case TEX_A_8: case TEX_I_8: case TEX_AI_44:
    case TEX_P_8: case TEX_YIQ_422:
        return 1;
    case TEX_ARGB_8332: case TEX_AYIQ_8422: case TEX_RGB_565: case TEX_ARGB_1555:
    case TEX_ARGB_4444: case TEX_AI_88: case TEX_AP_88:
        return 2;
    default:
        return 0;
    }
}

static int fmt_paletted(uint32_t fmt) { return fmt == TEX_P_8 || fmt == TEX_AP_88; }
static int fmt_yiq(uint32_t fmt) { return fmt == TEX_YIQ_422 || fmt == TEX_AYIQ_8422; }

/* The colour of YIQ texel v (Y 7:4, I 3:2, Q 1:0) under a packed NCC table:
 * words 0-3 the sixteen Y bytes, 4-7 and 8-11 I and Q, each
 * {r[26:18], g[17:9], b[8:0]} nine-bit signed; each channel is Y + I + Q,
 * clamped (Glide 3.0 Programming Guide, Table 10.1). */
static int s9_(uint32_t v) { return (v & 0x100u) ? (int)v - 512 : (int)v; }

static void ncc_rgb(const uint8_t *tab, uint32_t v, uint8_t *px)
{
    int y = tab[(v >> 4) & 15], c;
    uint32_t iw = rd32(tab + 16 + 4 * ((v >> 2) & 3));
    uint32_t qw = rd32(tab + 32 + 4 * (v & 3));

    for (c = 0; c < 3; c++) {
        int x = y + s9_((iw >> (18 - 9 * c)) & 0x1ffu) +
                s9_((qw >> (18 - 9 * c)) & 0x1ffu);
        px[c] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
    }
}

/* The table's nearest of its 256 colours to px. */
static uint32_t near_ncc(const uint8_t *tab, const uint8_t *px)
{
    uint32_t v, best = 0, bestd = 0xffffffffu;

    for (v = 0; v < 256; v++) {
        uint8_t c[3];
        int dr, dg, db;
        uint32_t d;

        ncc_rgb(tab, v, c);
        dr = (int)c[0] - px[0]; dg = (int)c[1] - px[1]; db = (int)c[2] - px[2];
        d = (uint32_t)(2 * dr * dr + 4 * dg * dg + 3 * db * db);
        if (d < bestd) {
            bestd = d;
            best = v;
            if (!d)
                break;
        }
    }
    return best;
}

void tex_level_dims(const tex_info_t *t, uint32_t level, uint32_t *w,
                    uint32_t *h)
{
    uint32_t s = 256u >> (t->lod_large + level);

    *w = *h = s;
    if (t->aspect < 3)
        *h = s >> (3 - t->aspect);
    else if (t->aspect > 3)
        *w = s >> (t->aspect - 3);
    if (!*w) *w = 1;
    if (!*h) *h = 1;
}

int tex_parse(const uint8_t *obj, size_t n, tex_info_t *t)
{
    uint32_t l, w, h;

    memset(t, 0, sizeof *t);
    if (n < 0x28)
        return 0;
    t->fmt = rd32(obj + 0x10);
    t->w = rd32(obj + 0x14);
    t->h = rd32(obj + 0x18);
    t->lod_large = rd32(obj + 0x1c);
    t->lod_small = rd32(obj + 0x20);
    t->aspect = rd32(obj + 0x24);
    t->bpp = fmt_bpp(t->fmt);
    /* YIQ needs an NCC table, which an R2 texture has nowhere to keep. */
    if (!t->bpp || fmt_yiq(t->fmt) || t->lod_large > 8 || t->lod_small > 8 ||
        t->lod_small < t->lod_large || t->aspect > 6)
        return 0;
    t->levels = t->lod_small - t->lod_large + 1;
    tex_level_dims(t, 0, &w, &h);
    if (w != t->w || h != t->h)
        return 0;
    for (l = 0; l < t->levels; l++) {
        tex_level_dims(t, l, &w, &h);
        t->texel_bytes += (size_t)w * h * t->bpp;
    }
    t->pal_off = 0x28;
    t->texel_off = 0x28 + (fmt_paletted(t->fmt) ? 1024u : 0u);
    return t->texel_off + t->texel_bytes <= n;
}

int wms_parse(const uint8_t *f, size_t n, tex_info_t *t)
{
    uint32_t l, w, h;

    memset(t, 0, sizeof *t);
    if (n < 40)
        return 0;
    t->w = rd32(f + 0x10);
    t->h = rd32(f + 0x14);
    t->lod_small = rd32(f + 0x18);
    t->lod_large = rd32(f + 0x1c);
    t->aspect = rd32(f + 0x20);
    t->fmt = rd32(f + 0x24);
    t->bpp = fmt_bpp(t->fmt);
    if (!t->bpp || fmt_paletted(t->fmt) || t->lod_large > 8 ||
        t->lod_small > 8 || t->lod_small < t->lod_large || t->aspect > 6)
        return 0;
    t->levels = t->lod_small - t->lod_large + 1;
    tex_level_dims(t, 0, &w, &h);
    if (w != t->w || h != t->h)
        return 0;
    for (l = 0; l < t->levels; l++) {
        tex_level_dims(t, l, &w, &h);
        t->texel_bytes += (size_t)w * h * t->bpp;
    }
    t->pal_off = 40;
    t->texel_off = 40 + (fmt_yiq(t->fmt) ? 48u : 0u);
    return t->texel_off + t->texel_bytes <= n;
}

static uint8_t x5(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static uint8_t x6(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static uint8_t x4(uint32_t v) { return (uint8_t)(v * 17u); }
static uint8_t x3(uint32_t v) { return (uint8_t)((v << 5) | (v << 2) | (v >> 1)); }
static uint8_t x2(uint32_t v) { return (uint8_t)(v * 85u); }

static void pal_rgb(const uint8_t *pal, uint32_t i, uint8_t *px)
{
    uint32_t v = rd32(pal + 4u * i);

    px[0] = (uint8_t)(v >> 16);
    px[1] = (uint8_t)(v >> 8);
    px[2] = (uint8_t)v;
}

int tex_decode(const tex_info_t *t, const uint8_t *obj, size_t n,
               uint8_t *rgba)
{
    const uint8_t *src = obj + t->texel_off, *pal = obj + t->pal_off;
    size_t i, count = (size_t)t->w * t->h;

    if (t->texel_off + t->texel_bytes > n)
        return 0;
    for (i = 0; i < count; i++) {
        uint8_t *px = rgba + 4 * i;
        uint32_t v = t->bpp == 1 ? src[i] : rd16(src + 2 * i);

        px[3] = 255;
        switch (t->fmt) {
        case TEX_RGB_332:
            px[0] = x3(v >> 5 & 7); px[1] = x3(v >> 2 & 7); px[2] = x2(v & 3);
            break;
        case TEX_A_8:
            px[0] = px[1] = px[2] = 255; px[3] = (uint8_t)v;
            break;
        case TEX_I_8:
            px[0] = px[1] = px[2] = (uint8_t)v;
            break;
        case TEX_AI_44:
            px[0] = px[1] = px[2] = x4(v & 15); px[3] = x4(v >> 4);
            break;
        case TEX_P_8:
            pal_rgb(pal, v, px);
            break;
        case TEX_ARGB_8332:
            px[0] = x3(v >> 5 & 7); px[1] = x3(v >> 2 & 7); px[2] = x2(v & 3);
            px[3] = (uint8_t)(v >> 8);
            break;
        case TEX_RGB_565:
            px[0] = x5(v >> 11); px[1] = x6(v >> 5 & 63); px[2] = x5(v & 31);
            break;
        case TEX_ARGB_1555:
            px[0] = x5(v >> 10 & 31); px[1] = x5(v >> 5 & 31); px[2] = x5(v & 31);
            px[3] = v & 0x8000 ? 255 : 0;
            break;
        case TEX_ARGB_4444:
            px[0] = x4(v >> 8 & 15); px[1] = x4(v >> 4 & 15); px[2] = x4(v & 15);
            px[3] = x4(v >> 12);
            break;
        case TEX_AI_88:
            px[0] = px[1] = px[2] = (uint8_t)v; px[3] = (uint8_t)(v >> 8);
            break;
        case TEX_AP_88:
            pal_rgb(pal, v & 255, px); px[3] = (uint8_t)(v >> 8);
            break;
        case TEX_YIQ_422:
            ncc_rgb(pal, v, px);
            break;
        case TEX_AYIQ_8422:
            ncc_rgb(pal, v & 255, px); px[3] = (uint8_t)(v >> 8);
            break;
        default:
            return 0;
        }
    }
    return 1;
}

static uint32_t near_pal(const uint8_t *pal, const uint8_t *px)
{
    uint32_t i, best = 0, bestd = 0xffffffffu;

    for (i = 0; i < 256; i++) {
        uint8_t c[3];
        int dr, dg, db;
        uint32_t d;

        pal_rgb(pal, i, c);
        dr = (int)c[0] - px[0]; dg = (int)c[1] - px[1]; db = (int)c[2] - px[2];
        d = (uint32_t)(2 * dr * dr + 4 * dg * dg + 3 * db * db);
        if (d < bestd) {
            bestd = d;
            best = i;
            if (!d)
                break;
        }
    }
    return best;
}

static uint32_t q(uint32_t v, uint32_t bits)
{
    uint32_t max = (1u << bits) - 1u;

    return (v * max + 127u) / 255u;
}

static uint32_t grey(const uint8_t *px)
{
    return (px[0] * 77u + px[1] * 150u + px[2] * 29u + 128u) >> 8;
}

/* One texel of px in the object's format; c is a one-entry palette cache. */
static uint32_t pack(uint32_t fmt, const uint8_t *pal, const uint8_t *px,
                     uint32_t *c_rgb, uint32_t *c_idx)
{
    uint32_t rgb = (uint32_t)px[0] << 16 | (uint32_t)px[1] << 8 | px[2];
    uint32_t idx;

    switch (fmt) {
    case TEX_RGB_332:
        return q(px[0], 3) << 5 | q(px[1], 3) << 2 | q(px[2], 2);
    case TEX_A_8:      return px[3];
    case TEX_I_8:      return grey(px);
    case TEX_AI_44:    return q(px[3], 4) << 4 | q(grey(px), 4);
    case TEX_ARGB_8332:
        return (uint32_t)px[3] << 8 | q(px[0], 3) << 5 | q(px[1], 3) << 2 |
               q(px[2], 2);
    case TEX_RGB_565:  return q(px[0], 5) << 11 | q(px[1], 6) << 5 | q(px[2], 5);
    case TEX_ARGB_1555:
        return (px[3] >= 128 ? 0x8000u : 0u) | q(px[0], 5) << 10 |
               q(px[1], 5) << 5 | q(px[2], 5);
    case TEX_ARGB_4444:
        return q(px[3], 4) << 12 | q(px[0], 4) << 8 | q(px[1], 4) << 4 |
               q(px[2], 4);
    case TEX_AI_88:    return (uint32_t)px[3] << 8 | grey(px);
    case TEX_P_8:
    case TEX_AP_88:
        if (rgb == *c_rgb) {
            idx = *c_idx;
        } else {
            idx = near_pal(pal, px);
            *c_rgb = rgb;
            *c_idx = idx;
        }
        return fmt == TEX_AP_88 ? (uint32_t)px[3] << 8 | idx : idx;
    case TEX_YIQ_422:
    case TEX_AYIQ_8422:
        if (rgb == *c_rgb) {
            idx = *c_idx;
        } else {
            idx = near_ncc(pal, px);
            *c_rgb = rgb;
            *c_idx = idx;
        }
        return fmt == TEX_AYIQ_8422 ? (uint32_t)px[3] << 8 | idx : idx;
    default:
        return 0;
    }
}

int tex_encode(const tex_info_t *t, const uint8_t *obj, size_t n,
               const uint8_t *rgba, uint8_t *texels)
{
    const uint8_t *pal = obj + t->pal_off;
    uint8_t *cur, *next, *orig;
    uint32_t l, w, h, c_rgb = 0xffffffffu, c_idx = 0;
    size_t out = 0;

    if (t->texel_off + t->texel_bytes > n || !t->bpp)
        return 0;
    cur = (uint8_t *)malloc((size_t)t->w * t->h * 4);
    next = (uint8_t *)malloc((size_t)t->w * t->h * 4);
    if (!cur || !next) {
        free(cur);
        free(next);
        return 0;
    }
    memcpy(cur, rgba, (size_t)t->w * t->h * 4);
    orig = (uint8_t *)malloc((size_t)t->w * t->h * 4);
    if (orig && !tex_decode(t, obj, n, orig)) {
        free(orig);
        orig = NULL;
    }
    w = t->w;
    h = t->h;
    for (l = 0; l < t->levels; l++) {
        uint32_t lw, lh, x, y;
        size_t i;

        tex_level_dims(t, l, &lw, &lh);
        if (l) {
            /* 2x2 box from the previous level (1x2 or 2x1 at an edge). */
            for (y = 0; y < lh; y++)
                for (x = 0; x < lw; x++) {
                    uint32_t x0 = x * w / lw, y0 = y * h / lh, c;
                    uint32_t x1 = w > lw ? x0 + 1 : x0, y1 = h > lh ? y0 + 1 : y0;

                    for (c = 0; c < 4; c++)
                        next[4 * ((size_t)y * lw + x) + c] = (uint8_t)(
                            (cur[4 * ((size_t)y0 * w + x0) + c] +
                             cur[4 * ((size_t)y0 * w + x1) + c] +
                             cur[4 * ((size_t)y1 * w + x0) + c] +
                             cur[4 * ((size_t)y1 * w + x1) + c] + 2u) / 4u);
                }
            memcpy(cur, next, (size_t)lw * lh * 4);
            w = lw;
            h = lh;
        }
        for (i = 0; i < (size_t)w * h; i++) {
            uint32_t v = pack(t->fmt, pal, cur + 4 * i, &c_rgb, &c_idx);

            /* A texel still showing what the game's own texel decodes to
             * keeps that texel, so an unedited area survives exactly (a
             * palette with two entries of one colour, a 1555 alpha). */
            if (!l && orig && !memcmp(cur + 4 * i, orig + 4 * i, 4))
                v = t->bpp == 1 ? obj[t->texel_off + i]
                                : rd16(obj + t->texel_off + 2 * i);

            texels[out++] = (uint8_t)v;
            if (t->bpp == 2)
                texels[out++] = (uint8_t)(v >> 8);
        }
    }
    free(cur);
    free(next);
    free(orig);
    return out == t->texel_bytes;
}

/* ---- checksums ---------------------------------------------------------- */
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    static int ready;
    size_t i;

    if (!ready) {
        uint32_t k, c;
        int j;

        for (k = 0; k < 256; k++) {
            c = k;
            for (j = 0; j < 8; j++)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[k] = c;
        }
        ready = 1;
    }
    crc = ~crc;
    for (i = 0; i < n; i++)
        crc = table[(crc ^ p[i]) & 255] ^ (crc >> 8);
    return ~crc;
}

static uint32_t adler32(const uint8_t *p, size_t n)
{
    uint32_t a = 1, b = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        a = (a + p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return b << 16 | a;
}

/* ---- deflate (fixed codes, greedy LZ77) --------------------------------- */
typedef struct {
    abuf_t  *out;
    uint32_t bits, nbits;
} bitw_t;

static void putbits(bitw_t *w, uint32_t v, uint32_t n)
{
    w->bits |= v << w->nbits;
    w->nbits += n;
    while (w->nbits >= 8) {
        uint8_t b = (uint8_t)w->bits;

        abuf_put(w->out, &b, 1);
        w->bits >>= 8;
        w->nbits -= 8;
    }
}

static void puthuff(bitw_t *w, uint32_t code, uint32_t len)
{
    uint32_t r = 0, i;

    for (i = 0; i < len; i++)
        r |= (code >> i & 1u) << (len - 1 - i);
    putbits(w, r, len);
}

static void putlit(bitw_t *w, uint32_t sym)
{
    if (sym < 144)      puthuff(w, 0x30 + sym, 8);
    else if (sym < 256) puthuff(w, 0x190 + sym - 144, 9);
    else if (sym < 280) puthuff(w, sym - 256, 7);
    else                puthuff(w, 0xc0 + sym - 280, 8);
}

static const uint16_t k_len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
    67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t k_len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
    5, 5, 5, 5, 0 };
static const uint16_t k_dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
    769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t k_dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13 };

#define DF_WIN   32768u
#define DF_HASH  (1u << 15)
#define DF_CHAIN 48

static void put_match(bitw_t *w, uint32_t len, uint32_t dist)
{
    uint32_t i;

    for (i = 28; k_len_base[i] > len; i--) ;
    putlit(w, 257 + i);
    putbits(w, len - k_len_base[i], k_len_extra[i]);
    for (i = 29; k_dist_base[i] > dist; i--) ;
    puthuff(w, i, 5);
    putbits(w, dist - k_dist_base[i], k_dist_extra[i]);
}

static int zdeflate(abuf_t *out, const uint8_t *p, size_t n)
{
    int32_t *head = (int32_t *)malloc(DF_HASH * sizeof *head);
    int32_t *prev = (int32_t *)malloc(DF_WIN * sizeof *prev);
    bitw_t w = { out, 0, 0 };
    uint8_t hdr[2] = { 0x78, 0x01 }, tail[4];
    size_t i = 0;

    if (!head || !prev) {
        free(head);
        free(prev);
        return 0;
    }
    memset(head, 0xff, DF_HASH * sizeof *head);
    abuf_put(out, hdr, 2);
    putbits(&w, 1, 1);                  /* final block                      */
    putbits(&w, 1, 2);                  /* fixed codes                      */
    while (i < n) {
        uint32_t best = 0, bestd = 0;

        if (i + 3 <= n) {
            uint32_t hsh = ((uint32_t)p[i] << 10 ^ (uint32_t)p[i + 1] << 5 ^
                            p[i + 2]) & (DF_HASH - 1);
            int32_t cand = head[hsh];
            int chain = DF_CHAIN;
            size_t maxl = n - i < 258 ? n - i : 258;

            while (cand >= 0 && i - (size_t)cand <= DF_WIN - 1 && chain--) {
                size_t l = 0;

                while (l < maxl && p[cand + l] == p[i + l])
                    l++;
                if (l > best) {
                    best = (uint32_t)l;
                    bestd = (uint32_t)(i - (size_t)cand);
                    if (l == maxl)
                        break;
                }
                cand = prev[cand & (DF_WIN - 1)];
            }
            prev[i & (DF_WIN - 1)] = head[hsh];
            head[hsh] = (int32_t)i;
        }
        if (best >= 3) {
            size_t k;

            put_match(&w, best, bestd);
            /* The skipped positions still enter the dictionary. */
            for (k = 1; k < best; k++) {
                size_t j = i + k;

                if (j + 3 <= n) {
                    uint32_t hsh = ((uint32_t)p[j] << 10 ^
                                    (uint32_t)p[j + 1] << 5 ^ p[j + 2]) &
                                   (DF_HASH - 1);
                    prev[j & (DF_WIN - 1)] = head[hsh];
                    head[hsh] = (int32_t)j;
                }
            }
            i += best;
        } else {
            putlit(&w, p[i++]);
        }
    }
    putlit(&w, 256);
    if (w.nbits)
        putbits(&w, 0, 8 - w.nbits);
    wr32be(tail, adler32(p, n));
    abuf_put(out, tail, 4);
    free(head);
    free(prev);
    return !out->oom;
}

/* ---- inflate ------------------------------------------------------------ */
typedef struct {
    const uint8_t *in;
    size_t   n, pos;
    uint32_t bits, nbits;
    abuf_t   out;
    int      err;
} inf_t;

typedef struct {
    uint16_t count[16];
    uint16_t sym[320];
} huff_t;

static uint32_t getbits(inf_t *s, uint32_t need)
{
    uint32_t v;

    while (s->nbits < need) {
        if (s->pos >= s->n) {
            s->err = 1;
            return 0;
        }
        s->bits |= (uint32_t)s->in[s->pos++] << s->nbits;
        s->nbits += 8;
    }
    v = s->bits & ((1u << need) - 1u);
    s->bits >>= need;
    s->nbits -= need;
    return v;
}

static int huff_build(huff_t *h, const uint8_t *len, int n)
{
    uint16_t offs[16];
    int i, left = 1;

    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++)
        h->count[len[i]]++;
    if (h->count[0] == n)
        return 0;
    for (i = 1; i < 16; i++) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0)
            return -1;
    }
    offs[1] = 0;
    for (i = 1; i < 15; i++)
        offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (i = 0; i < n; i++)
        if (len[i])
            h->sym[offs[len[i]]++] = (uint16_t)i;
    return left;
}

static int huff_decode(inf_t *s, const huff_t *h)
{
    int code = 0, first = 0, index = 0, len;

    for (len = 1; len < 16; len++) {
        int count = h->count[len];

        code |= (int)getbits(s, 1);
        if (s->err)
            return -1;
        if (code - count < first)
            return h->sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static int inf_codes(inf_t *s, const huff_t *lit, const huff_t *dist)
{
    for (;;) {
        int sym = huff_decode(s, lit);

        if (sym < 0 || s->err)
            return 0;
        if (sym < 256) {
            uint8_t b = (uint8_t)sym;
            abuf_put(&s->out, &b, 1);
        } else if (sym == 256) {
            return !s->out.oom;
        } else {
            uint32_t len, d;
            size_t k;

            sym -= 257;
            if (sym >= 29)
                return 0;
            len = k_len_base[sym] + getbits(s, k_len_extra[sym]);
            sym = huff_decode(s, dist);
            if (sym < 0 || sym >= 30)
                return 0;
            d = k_dist_base[sym] + getbits(s, k_dist_extra[sym]);
            if (s->err || d > s->out.n)
                return 0;
            if (!abuf_grow(&s->out, len))
                return 0;
            for (k = 0; k < len; k++) {
                s->out.p[s->out.n] = s->out.p[s->out.n - d];
                s->out.n++;
            }
        }
    }
}

static int inf_fixed(inf_t *s)
{
    static huff_t lit, dist;
    static int ready;

    if (!ready) {
        uint8_t l[288];
        int i;

        for (i = 0; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        huff_build(&lit, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        huff_build(&dist, l, 30);
        ready = 1;
    }
    return inf_codes(s, &lit, &dist);
}

static int inf_dynamic(inf_t *s)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11,
                                       4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t len[320];
    huff_t lencode, lit, dist;
    int nlen, ndist, ncode, i = 0, r;

    nlen = (int)getbits(s, 5) + 257;
    ndist = (int)getbits(s, 5) + 1;
    ncode = (int)getbits(s, 4) + 4;
    if (s->err || nlen > 286 || ndist > 30)
        return 0;
    memset(len, 0, sizeof len);
    for (i = 0; i < ncode; i++)
        len[order[i]] = (uint8_t)getbits(s, 3);
    if (huff_build(&lencode, len, 19) != 0)
        return 0;
    i = 0;
    while (i < nlen + ndist) {
        int sym = huff_decode(s, &lencode), rep = 0;
        uint8_t v = 0;

        if (sym < 0)
            return 0;
        if (sym < 16) {
            len[i++] = (uint8_t)sym;
            continue;
        }
        if (sym == 16) {
            if (!i)
                return 0;
            v = len[i - 1];
            rep = 3 + (int)getbits(s, 2);
        } else if (sym == 17) {
            rep = 3 + (int)getbits(s, 3);
        } else {
            rep = 11 + (int)getbits(s, 7);
        }
        if (s->err || i + rep > nlen + ndist)
            return 0;
        while (rep--)
            len[i++] = v;
    }
    if (!len[256])
        return 0;
    r = huff_build(&lit, len, nlen);
    if (r < 0 || (r > 0 && nlen - lit.count[0] != 1))
        return 0;
    r = huff_build(&dist, len + nlen, ndist);
    if (r < 0 || (r > 0 && ndist - dist.count[0] != 1))
        return 0;
    return inf_codes(s, &lit, &dist);
}

int zinflate(const uint8_t *z, size_t n, uint8_t **out, size_t *outn)
{
    inf_t s;
    int last;

    *out = NULL;
    *outn = 0;
    if (n < 6 || (z[0] & 15) != 8 || ((uint32_t)z[0] << 8 | z[1]) % 31u ||
        (z[1] & 0x20))
        return 0;
    memset(&s, 0, sizeof s);
    s.in = z + 2;
    s.n = n - 2;
    do {
        uint32_t type;

        last = (int)getbits(&s, 1);
        type = getbits(&s, 2);
        if (s.err)
            break;
        if (type == 0) {
            uint32_t len, nlen;

            s.bits = 0;
            s.nbits = 0;
            if (s.pos + 4 > s.n) { s.err = 1; break; }
            len = rd16(s.in + s.pos);
            nlen = rd16(s.in + s.pos + 2);
            s.pos += 4;
            if ((len ^ 0xffffu) != nlen || s.pos + len > s.n) { s.err = 1; break; }
            abuf_put(&s.out, s.in + s.pos, len);
            s.pos += len;
        } else if (type == 1) {
            if (!inf_fixed(&s)) s.err = 1;
        } else if (type == 2) {
            if (!inf_dynamic(&s)) s.err = 1;
        } else {
            s.err = 1;
        }
    } while (!last && !s.err);
    if (s.err || s.out.oom) {
        abuf_free(&s.out);
        return 0;
    }
    *out = s.out.p;
    *outn = s.out.n;
    return 1;
}

/* ---- PNG ---------------------------------------------------------------- */
static const uint8_t k_png_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };

static void png_chunk(abuf_t *out, const char *type, const uint8_t *p,
                      size_t n)
{
    uint8_t hdr[8], crc[4];
    uint32_t c;

    wr32be(hdr, (uint32_t)n);
    memcpy(hdr + 4, type, 4);
    abuf_put(out, hdr, 8);
    abuf_put(out, p, n);
    c = crc32_update(0, hdr + 4, 4);
    c = crc32_update(c, p, n);
    wr32be(crc, c);
    abuf_put(out, crc, 4);
}

static uint8_t paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

    return (uint8_t)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

int png_write(abuf_t *out, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    size_t stride = (size_t)w * 4, y;
    uint8_t ihdr[13], *raw, *trial;
    abuf_t z = { 0 };
    int ok;

    if (!w || !h)
        return 0;
    raw = (uint8_t *)malloc((stride + 1) * h);
    trial = (uint8_t *)malloc(stride);
    if (!raw || !trial) {
        free(raw);
        free(trial);
        return 0;
    }
    /* Each row takes whichever filter leaves the smallest residuals. */
    for (y = 0; y < h; y++) {
        const uint8_t *row = rgba + y * stride, *up = y ? row - stride : NULL;
        uint8_t *dst = raw + y * (stride + 1);
        unsigned long best = ~0ul;
        int f;

        for (f = 0; f < 5; f++) {
            unsigned long sum = 0;
            size_t x;

            for (x = 0; x < stride; x++) {
                int a = x >= 4 ? row[x - 4] : 0, b = up ? up[x] : 0;
                int c = x >= 4 && up ? up[x - 4] : 0, pr = 0;

                switch (f) {
                case 1: pr = a; break;
                case 2: pr = b; break;
                case 3: pr = (a + b) / 2; break;
                case 4: pr = paeth(a, b, c); break;
                default: break;
                }
                trial[x] = (uint8_t)(row[x] - pr);
                sum += trial[x] < 128 ? trial[x] : 256u - trial[x];
            }
            if (sum < best) {
                best = sum;
                dst[0] = (uint8_t)f;
                memcpy(dst + 1, trial, stride);
            }
        }
    }
    abuf_put(out, k_png_sig, 8);
    wr32be(ihdr, w);
    wr32be(ihdr + 4, h);
    ihdr[8] = 8;                        /* bit depth                        */
    ihdr[9] = 6;                        /* RGBA                             */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    png_chunk(out, "IHDR", ihdr, 13);
    ok = zdeflate(&z, raw, (stride + 1) * h);
    if (ok)
        png_chunk(out, "IDAT", z.p, z.n);
    png_chunk(out, "IEND", NULL, 0);
    abuf_free(&z);
    free(raw);
    free(trial);
    return ok && !out->oom;
}

static uint32_t rd32be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
           p[3];
}

static int why(char *buf, size_t sz, const char *msg)
{
    if (buf && sz)
        snprintf(buf, sz, "%s", msg);
    return 0;
}

int png_read(const uint8_t *png, size_t n, uint8_t **rgba, uint32_t *w,
             uint32_t *h, char *whybuf, size_t whysz)
{
    uint32_t width = 0, height = 0, depth = 0, ctype = 0, chans, y, x;
    uint8_t pal[256][4];
    abuf_t idat = { 0 };
    uint8_t *raw = NULL, *img;
    size_t rawn = 0, pos = 8, stride, bpp;
    int have_hdr = 0, ok = 0, interlace = 0;

    *rgba = NULL;
    memset(pal, 255, sizeof pal);
    if (n < 8 || memcmp(png, k_png_sig, 8))
        return why(whybuf, whysz, "not a PNG");
    while (pos + 12 <= n) {
        uint32_t len = rd32be(png + pos);
        const uint8_t *type = png + pos + 4, *data = png + pos + 8;

        if (len > n - pos - 12)
            return abuf_free(&idat), why(whybuf, whysz, "truncated PNG");
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            width = rd32be(data);
            height = rd32be(data + 4);
            depth = data[8];
            ctype = data[9];
            interlace = data[12];
            have_hdr = 1;
        } else if (!memcmp(type, "PLTE", 4)) {
            uint32_t i;
            for (i = 0; i < len / 3 && i < 256; i++) {
                pal[i][0] = data[3 * i];
                pal[i][1] = data[3 * i + 1];
                pal[i][2] = data[3 * i + 2];
            }
        } else if (!memcmp(type, "tRNS", 4) && ctype == 3) {
            uint32_t i;
            for (i = 0; i < len && i < 256; i++)
                pal[i][3] = data[i];
        } else if (!memcmp(type, "IDAT", 4)) {
            abuf_put(&idat, data, len);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        pos += 12 + (size_t)len;
    }
    if (!have_hdr || !width || !height || width > 16384 || height > 16384) {
        abuf_free(&idat);
        return why(whybuf, whysz, "PNG has no usable header");
    }
    if (interlace) {
        abuf_free(&idat);
        return why(whybuf, whysz, "interlaced PNG: save it without interlacing");
    }
    switch (ctype) {
    case 0: chans = 1; break;
    case 2: chans = 3; break;
    case 3: chans = 1; break;
    case 4: chans = 2; break;
    case 6: chans = 4; break;
    default:
        abuf_free(&idat);
        return why(whybuf, whysz, "unknown PNG colour type");
    }
    if (!((depth == 8) || (depth == 16 && ctype != 3) ||
          (depth < 8 && (ctype == 0 || ctype == 3) &&
           (depth == 1 || depth == 2 || depth == 4)))) {
        abuf_free(&idat);
        return why(whybuf, whysz, "unsupported PNG bit depth");
    }
    if (!zinflate(idat.p, idat.n, &raw, &rawn)) {
        abuf_free(&idat);
        return why(whybuf, whysz, "PNG data does not decompress");
    }
    abuf_free(&idat);
    stride = ((size_t)width * chans * depth + 7) / 8;
    bpp = depth >= 8 ? chans * depth / 8 : 1;
    if (rawn < (stride + 1) * height) {
        free(raw);
        return why(whybuf, whysz, "PNG data is short");
    }
    /* Unfilter in place. */
    for (y = 0; y < height; y++) {
        uint8_t *row = raw + (size_t)y * (stride + 1), f = row[0];
        uint8_t *cur = row + 1, *up = y ? cur - (stride + 1) : NULL;
        size_t i;

        if (f > 4) {
            free(raw);
            return why(whybuf, whysz, "bad PNG filter");
        }
        for (i = 0; i < stride; i++) {
            int a = i >= bpp ? cur[i - bpp] : 0, b = up ? up[i] : 0;
            int c = i >= bpp && up ? up[i - bpp] : 0;

            switch (f) {
            case 1: cur[i] = (uint8_t)(cur[i] + a); break;
            case 2: cur[i] = (uint8_t)(cur[i] + b); break;
            case 3: cur[i] = (uint8_t)(cur[i] + (a + b) / 2); break;
            case 4: cur[i] = (uint8_t)(cur[i] + paeth(a, b, c)); break;
            default: break;
            }
        }
    }
    img = (uint8_t *)malloc((size_t)width * height * 4);
    if (!img) {
        free(raw);
        return why(whybuf, whysz, "out of memory");
    }
    for (y = 0; y < height; y++) {
        const uint8_t *row = raw + (size_t)y * (stride + 1) + 1;

        for (x = 0; x < width; x++) {
            uint8_t *px = img + 4 * ((size_t)y * width + x);
            uint32_t s[4] = { 0, 0, 0, 255 }, c;

            for (c = 0; c < chans; c++) {
                if (depth == 16) {
                    s[c] = row[(x * chans + c) * 2];
                } else if (depth == 8) {
                    s[c] = row[x * chans + c];
                } else {
                    uint32_t bit = x * depth, v;
                    v = row[bit / 8] >> (8 - depth - bit % 8) & ((1u << depth) - 1u);
                    s[c] = ctype == 3 ? v : v * 255u / ((1u << depth) - 1u);
                }
            }
            switch (ctype) {
            case 0: px[0] = px[1] = px[2] = (uint8_t)s[0]; px[3] = 255; break;
            case 4: px[0] = px[1] = px[2] = (uint8_t)s[0]; px[3] = (uint8_t)s[1]; break;
            case 2: px[0] = (uint8_t)s[0]; px[1] = (uint8_t)s[1]; px[2] = (uint8_t)s[2]; px[3] = 255; break;
            case 3: memcpy(px, pal[s[0] & 255], 4); break;
            default: px[0] = (uint8_t)s[0]; px[1] = (uint8_t)s[1]; px[2] = (uint8_t)s[2]; px[3] = (uint8_t)s[3]; break;
            }
        }
    }
    free(raw);
    *rgba = img;
    *w = width;
    *h = height;
    ok = 1;
    return ok;
}

/* ---- models ------------------------------------------------------------- */
#define G_HDR_WORDS   17u
#define G_NBATCH      2                 /* header words: batches,           */
#define G_NMAT        4                 /* and materials                    */
#define G_GROUP_SIZE  196u
#define G_BATCH_SIZE  12u
#define G_POLY_SIZE   48u
#define G_VERT_SIZE   24u
#define G_UV_SIZE     8u
#define G_MAT_SIZE    44u
#define G_MAT_TEX     20u

typedef struct {
    const uint8_t *b;                   /* base                             */
    size_t   n;
    uint32_t w[G_HDR_WORDS];
} gmodel_t;

static int g_open(const uint8_t *obj, size_t n, gmodel_t *m)
{
    uint32_t i;

    if (n < 4 + G_HDR_WORDS * 4u)
        return 0;
    m->b = obj + 4;
    m->n = n - 4;
    for (i = 0; i < G_HDR_WORDS; i++)
        m->w[i] = rd32(m->b + 4u * i);
    /* Every table inside the object. */
    return m->w[G_NMAT] < 4096u &&
           (uint64_t)m->w[13] + (uint64_t)m->w[G_NMAT] * G_MAT_SIZE <= m->n &&
           (uint64_t)m->w[14] + (uint64_t)m->w[5] * G_VERT_SIZE <= m->n &&
           /* A model with no UVs leaves the table's offset unset. */
           (!m->w[6] ||
            (uint64_t)m->w[15] + (uint64_t)m->w[6] * G_UV_SIZE <= m->n) &&
           (uint64_t)m->w[10] + (uint64_t)m->w[1] * G_GROUP_SIZE <= m->n;
}

int model_materials(const uint8_t *obj, size_t n, const uint8_t *refs,
                    uint32_t nref, char (*names)[R2_NAME_LEN + 1],
                    int max_names)
{
    gmodel_t m;
    uint32_t r, k;

    if (!g_open(obj, n, &m) || (int)m.w[G_NMAT] > max_names)
        return -1;
    for (k = 0; k < m.w[G_NMAT]; k++)
        names[k][0] = '\0';
    for (r = 0; r < nref; r++) {
        const uint8_t *ref = refs + (size_t)r * R2_REF_SIZE;
        uint32_t at = rd32(ref + 12), i;

        if (!ref[0] || at < m.w[13] + G_MAT_TEX)
            continue;
        k = (at - m.w[13] - G_MAT_TEX) / G_MAT_SIZE;
        if (k >= m.w[G_NMAT] || m.w[13] + k * G_MAT_SIZE + G_MAT_TEX != at)
            continue;
        for (i = 0; i < R2_NAME_LEN && ref[i]; i++) {
            uint8_t c = ref[i];
            names[k][i] = (char)((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                                 (c >= 'a' && c <= 'z') || c == '_' ? c : '-');
        }
        names[k][i] = '\0';
    }
    return (int)m.w[G_NMAT];
}

int model_to_obj(const uint8_t *obj, size_t n, const uint8_t *refs,
                 uint32_t nref, const char *model_name, const char *mtl_name,
                 const char *(*tex_path)(void *ctx, const char *name),
                 void *ctx, abuf_t *o, abuf_t *mtl)
{
    static char names[4096][R2_NAME_LEN + 1];
    gmodel_t m;
    uint32_t i, g, nvn = 0;
    int nmat = model_materials(obj, n, refs, nref, names, 4096);

    if (nmat < 0 || !g_open(obj, n, &m))
        return 0;
    abuf_printf(o, "# %s, exported by VCThunder from the game's own data.\n"
                   "# Right-handed, +Y up; one unit is one game unit.\n"
                   "mtllib %s\no %s\n", model_name, mtl_name, model_name);
    for (i = 0; i < m.w[5]; i++) {
        const uint8_t *v = m.b + m.w[14] + (size_t)i * G_VERT_SIZE;
        abuf_printf(o, "v %.6g %.6g %.6g\n", rdf(v), rdf(v + 4), -rdf(v + 8));
    }
    for (i = 0; i < m.w[6]; i++) {
        const uint8_t *t = m.b + m.w[15] + (size_t)i * G_UV_SIZE;
        abuf_printf(o, "vt %.6g %.6g\n", rdf(t), 1.0f - rdf(t + 4));
    }
    abuf_printf(mtl, "# Materials of %s.\n", model_name);
    for (i = 0; i < (uint32_t)nmat; i++) {
        const char *p = names[i][0] && tex_path ? tex_path(ctx, names[i]) : NULL;

        abuf_printf(mtl, "\nnewmtl m%u_%s\nKa 1 1 1\nKd 1 1 1\nKs 0 0 0\nd 1\nillum 1\n",
                    i, names[i][0] ? names[i] : "untextured");
        if (p)
            abuf_printf(mtl, "map_Kd %s\n", p);
    }
    for (g = 0; g < m.w[1]; g++) {
        const uint8_t *gr = m.b + m.w[10] + (size_t)g * G_GROUP_SIZE;
        uint32_t nb = rd32(gr + 4), bt = rd32(gr + 8), bi;

        if ((uint64_t)bt + (uint64_t)nb * G_BATCH_SIZE > m.n)
            return 0;
        abuf_printf(o, "g group%u\n", rd32(gr));
        for (bi = 0; bi < nb; bi++) {
            const uint8_t *ba = m.b + bt + (size_t)bi * G_BATCH_SIZE;
            uint32_t np = rd32(ba), pp = rd32(ba + 4), mp = rd32(ba + 8), mk, j;
            uint32_t uvs = 0, uvc = 0;

            if ((uint64_t)pp + (uint64_t)np * G_POLY_SIZE > m.n || mp < m.w[13])
                return 0;
            mk = (mp - m.w[13]) / G_MAT_SIZE;
            if (mk >= (uint32_t)nmat)
                return 0;
            uvs = rd16(m.b + mp + 2);
            uvc = rd32(m.b + mp + 4);
            abuf_printf(o, "usemtl m%u_%s\n", mk, names[mk][0] ? names[mk] : "untextured");
            for (j = 0; j < np; j++) {
                const uint8_t *p = m.b + pp + (size_t)j * G_POLY_SIZE;
                uint32_t vi[3], ti[3], c;
                float P[3][3], N[3], a[3], b[3], cr[3], dot;
                int has_uv = uvc != 0;

                for (c = 0; c < 3; c++) {
                    const uint8_t *v;
                    vi[c] = rd16(p + 28 + 6 * c);
                    ti[c] = rd16(p + 32 + 6 * c);
                    if (vi[c] >= m.w[5])
                        return 0;
                    if (ti[c] >= m.w[6] || ti[c] < uvs || ti[c] >= uvs + uvc)
                        has_uv = 0;
                    v = m.b + m.w[14] + (size_t)vi[c] * G_VERT_SIZE;
                    P[c][0] = rdf(v); P[c][1] = rdf(v + 4); P[c][2] = -rdf(v + 8);
                }
                N[0] = rdf(p + 16); N[1] = rdf(p + 20); N[2] = -rdf(p + 24);
                for (c = 0; c < 3; c++) {
                    a[c] = P[1][c] - P[0][c];
                    b[c] = P[2][c] - P[0][c];
                }
                cr[0] = a[1] * b[2] - a[2] * b[1];
                cr[1] = a[2] * b[0] - a[0] * b[2];
                cr[2] = a[0] * b[1] - a[1] * b[0];
                dot = cr[0] * N[0] + cr[1] * N[1] + cr[2] * N[2];
                /* The stored normal says which side is the front. */
                if (dot < 0.0f) {
                    uint32_t t = vi[1]; vi[1] = vi[2]; vi[2] = t;
                    t = ti[1]; ti[1] = ti[2]; ti[2] = t;
                }
                abuf_printf(o, "vn %.5g %.5g %.5g\n", N[0], N[1], N[2]);
                nvn++;
                if (has_uv)
                    abuf_printf(o, "f %u/%u/%u %u/%u/%u %u/%u/%u\n",
                                vi[0] + 1, ti[0] + 1, nvn, vi[1] + 1, ti[1] + 1, nvn,
                                vi[2] + 1, ti[2] + 1, nvn);
                else
                    abuf_printf(o, "f %u//%u %u//%u %u//%u\n", vi[0] + 1, nvn,
                                vi[1] + 1, nvn, vi[2] + 1, nvn);
            }
        }
    }
    return !o->oom && !mtl->oom;
}

/* ---- sounds ------------------------------------------------------------- */
uint64_t snd_key(const void *pcm, size_t n)
{
    const uint8_t *b = (const uint8_t *)pcm;
    uint64_t h = 14695981039346656037ULL;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

void wav_write(abuf_t *out, const int16_t *pcm, uint32_t frames,
               uint32_t rate)
{
    uint8_t h[44];
    uint32_t data = frames * 2u;
    uint32_t i;

    memcpy(h, "RIFF", 4);
    wr32le(h + 4, 36u + data);
    memcpy(h + 8, "WAVEfmt ", 8);
    wr32le(h + 16, 16);
    h[20] = 1; h[21] = 0;               /* PCM                              */
    h[22] = 1; h[23] = 0;               /* mono                             */
    wr32le(h + 24, rate);
    wr32le(h + 28, rate * 2u);
    h[32] = 2; h[33] = 0;
    h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4);
    wr32le(h + 40, data);
    abuf_put(out, h, 44);
    /* Little-endian on disk whatever the host; the samples were read that way. */
    for (i = 0; i < frames; i++) {
        uint8_t s[2];
        s[0] = (uint8_t)((uint16_t)pcm[i]);
        s[1] = (uint8_t)((uint16_t)pcm[i] >> 8);
        abuf_put(out, s, 2);
    }
}

int csh_parse(const uint8_t *f, size_t n, csh_info_t *c)
{
    uint64_t sum = 0;
    uint32_t i;

    if (n < 16 || memcmp(f, "CASH", 4))
        return 0;
    c->count = rd32(f + 12);
    if (!c->count || c->count > 4096 || 16u + 4u * (size_t)c->count > n)
        return 0;
    for (i = 0; i < c->count; i++)
        sum += rd32(f + 16 + 4 * i);
    if (sum > n - 16 - 4 * (size_t)c->count)
        return 0;
    c->data_off = n - (size_t)sum;
    return 1;
}

int csh_sound(const uint8_t *f, size_t n, const csh_info_t *c, uint32_t i,
              size_t *off, size_t *len)
{
    size_t o = c->data_off;
    uint32_t k;

    if (i >= c->count)
        return 0;
    for (k = 0; k < i; k++)
        o += rd32(f + 16 + 4 * k);
    *off = o;
    *len = rd32(f + 16 + 4 * i) & ~(size_t)1;
    return o + *len <= n;
}

int engine_pcm(const uint8_t *obj, size_t n, size_t *off, size_t *len)
{
    size_t l;

    if (n < 8)
        return 0;
    l = rd32(obj + 4);
    if (l > n - 8)
        l = n - 8;
    *off = 8;
    *len = l & ~(size_t)1;
    return *len > 0;
}

/* ---- models back from OBJ ----------------------------------------------- */
/*
 * The object keeps every byte it had, so every table this code does not
 * understand (the 12-byte records at word 17, per-corner shading at word 16,
 * collision data) stays valid where it is. The four tables an edit changes,
 * batches, polygons, vertices and UVs, are written again after the old end
 * of the object and the header pointed at them; the old copies are left
 * behind unread. Groups and materials are rewritten in place: a group's
 * batch count and table and its bounds, a material's UV range.
 *
 * A polygon whose three corners and material are those of an original one
 * keeps that polygon's record (its normal, its corner order, its shading);
 * anything else is new and takes its shading from the first polygon of its
 * material. Faces are matched by position, not index, because Blender
 * renumbers everything it exports.
 */
#define G_COLOR_SIZE  24u
#define Q(x) ((int32_t)lrintf((x) * 1000.0f))

typedef struct { float p[3]; } vec3_t;

typedef struct {
    int      v[3], t[3];                /* OBJ indices, 0-based; t -1: none */
    int      group, mat;                /* group INDEX, material number     */
} obj_tri_t;

typedef struct {
    vec3_t    *v;   size_t nv, cv;
    float     *t;   size_t nt, ct;      /* pairs                            */
    obj_tri_t *f;   size_t nf, cf;
} obj_t;

static int grow(void **p, size_t *cap, size_t n, size_t size)
{
    void *g;
    size_t c;

    if (n < *cap)
        return 1;
    c = *cap ? *cap * 2 : 256;
    g = realloc(*p, c * size);
    if (!g)
        return 0;
    *p = g;
    *cap = c;
    return 1;
}

/* "group7", "GBBMISSHUP2_group7.001": the id after "group", or -1. */
static long name_group(const char *s)
{
    const char *g = strstr(s, "group");

    if (!g || g[5] < '0' || g[5] > '9')
        return -1;
    return strtol(g + 5, NULL, 10);
}

/* "m3_TBBMISSPL13", "m3_TBBMISSPL13.001": 3, or -1. */
static int name_material(const char *s)
{
    char *end;
    long k;

    if (s[0] != 'm' || s[1] < '0' || s[1] > '9')
        return -1;
    k = strtol(s + 1, &end, 10);
    return *end == '_' || *end == '\0' || *end == '.' ? (int)k : -1;
}

static int obj_index(const char *tok, size_t count, int *out)
{
    char *end;
    long i = strtol(tok, &end, 10);

    if (end == tok)
        return 0;
    if (i < 0)
        i += (long)count;
    else
        i -= 1;
    if (i < 0 || (size_t)i >= count)
        return 0;
    *out = (int)i;
    return 1;
}

static int obj_parse(const char *text, size_t n, const gmodel_t *m, obj_t *o,
                     const model_newmat_t *extra, unsigned nextra,
                     int *extra_at, unsigned *nused, char *whyb, size_t whysz)
{
    const char *p = text, *end = text + n;
    int group = 0, mat = -1, line_no = 0;
    char line[1024];

    memset(o, 0, sizeof *o);
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        char *s;

        line_no++;
        if (len >= sizeof line) {
            snprintf(whyb, whysz, "line %d is too long", line_no);
            return 0;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        p += len + (nl ? 1 : 0);
        for (s = line; *s; s++)
            if (*s == '\r' || *s == '\t')
                *s = ' ';
        s = line;
        while (*s == ' ')
            s++;
        if (s[0] == 'v' && s[1] == ' ') {
            vec3_t v;
            if (sscanf(s + 2, "%f %f %f", &v.p[0], &v.p[1], &v.p[2]) != 3 ||
                !grow((void **)&o->v, &o->cv, o->nv, sizeof *o->v))
                goto bad;
            o->v[o->nv++] = v;
        } else if (s[0] == 'v' && s[1] == 't' && s[2] == ' ') {
            float u = 0, w = 0;
            if (sscanf(s + 3, "%f %f", &u, &w) < 1 ||
                !grow((void **)&o->t, &o->ct, o->nt, 2 * sizeof *o->t))
                goto bad;
            o->t[2 * o->nt] = u;
            o->t[2 * o->nt + 1] = w;
            o->nt++;
        } else if ((s[0] == 'g' || s[0] == 'o') && s[1] == ' ') {
            long id = name_group(s + 2);
            uint32_t gi;

            if (id >= 0)
                for (gi = 0; gi < m->w[1]; gi++)
                    if (rd32(m->b + m->w[10] + gi * G_GROUP_SIZE) == (uint32_t)id) {
                        group = (int)gi;
                        break;
                    }
            /* Anything that is not one of the model's groups (a part
             * added by hand) joins the first. */
            if (id < 0 && s[0] == 'g')
                group = 0;
        } else if (!strncmp(s, "usemtl ", 7)) {
            char *nm = s + 7;
            unsigned j;

            while (*nm == ' ')
                nm++;
            nm[strcspn(nm, " ")] = '\0';
            mat = name_material(nm);
            if (mat >= 0 && (uint32_t)mat < m->w[G_NMAT])
                continue;
            /* A material of the editor's: one the caller found a texture
             * for, numbered after the model's own as first used. */
            for (j = 0; j < nextra; j++)
                if (!strcmp(extra[j].mtl, nm))
                    break;
            if (j == nextra) {
                snprintf(whyb, whysz, "line %d: material '%.40s' is neither one "
                         "of this model's m0_..m%u_ nor one with a texture",
                         line_no, nm, m->w[G_NMAT] - 1);
                return 0;
            }
            if (extra_at[j] < 0)
                extra_at[j] = (int)(*nused)++;
            mat = (int)m->w[G_NMAT] + extra_at[j];
        } else if (s[0] == 'f' && s[1] == ' ') {
            int cv[64], ct[64], k = 0, i;
            char *tok = strtok(s + 2, " ");

            while (tok && k < 64) {
                char *slash = strchr(tok, '/');
                ct[k] = -1;
                if (!obj_index(tok, o->nv, &cv[k]))
                    goto bad;
                if (slash && slash[1] && slash[1] != '/' &&
                    !obj_index(slash + 1, o->nt, &ct[k]))
                    goto bad;
                k++;
                tok = strtok(NULL, " ");
            }
            if (k < 3)
                goto bad;
            if (mat < 0) {
                snprintf(whyb, whysz, "line %d: a face before any usemtl",
                         line_no);
                return 0;
            }
            for (i = 1; i + 1 < k; i++) {       /* a fan, for any n-gon */
                obj_tri_t *t;
                if (!grow((void **)&o->f, &o->cf, o->nf, sizeof *o->f))
                    goto bad;
                t = &o->f[o->nf++];
                t->v[0] = cv[0]; t->v[1] = cv[i]; t->v[2] = cv[i + 1];
                t->t[0] = ct[0]; t->t[1] = ct[i]; t->t[2] = ct[i + 1];
                t->group = group;
                t->mat = mat;
            }
        }
        continue;
bad:
        snprintf(whyb, whysz, "line %d cannot be read", line_no);
        return 0;
    }
    if (!o->nf) {
        snprintf(whyb, whysz, "it has no faces");
        return 0;
    }
    return 1;
}

static void obj_free(obj_t *o)
{
    free(o->v);
    free(o->t);
    free(o->f);
}

/* An original polygon, for matching. */
typedef struct {
    int32_t  key[9];                    /* corner positions, sorted         */
    int      mat, batch, used;
    uint32_t rec;                       /* its offset in the object         */
} opoly_t;

static int key_cmp(const int32_t *a, const int32_t *b)
{
    int i;
    for (i = 0; i < 9; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static int opoly_cmp(const void *a, const void *b)
{
    const opoly_t *x = (const opoly_t *)a, *y = (const opoly_t *)b;
    int c = key_cmp(x->key, y->key);
    return c ? c : x->mat - y->mat;
}

static int corner_cmp(const int32_t *a, const int32_t *b)
{
    int i;
    for (i = 0; i < 3; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static void make_key(const float P[3][3], int32_t key[9])
{
    int32_t c[3][3];
    int i, j, k;

    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            c[i][j] = Q(P[i][j]);
    /* Sort the three corners. */
    for (i = 0; i < 2; i++)
        for (k = i + 1; k < 3; k++)
            if (corner_cmp(c[k], c[i]) < 0) {
                int32_t t[3];
                memcpy(t, c[i], sizeof t);
                memcpy(c[i], c[k], sizeof t);
                memcpy(c[k], t, sizeof t);
            }
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            key[3 * i + j] = c[i][j];
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wrf(uint8_t *p, float f) { uint32_t u; memcpy(&u, &f, 4); wr32(p, u); }

typedef struct { float lo[3], hi[3]; int any; } box_t;

static void box_add(box_t *b, const float *p)
{
    int i;
    for (i = 0; i < 3; i++) {
        if (!b->any || p[i] < b->lo[i]) b->lo[i] = p[i];
        if (!b->any || p[i] > b->hi[i]) b->hi[i] = p[i];
    }
    b->any = 1;
}

/* Bounds as the game stores them: centre, radius, then (when the record
 * says 8) the box's corners, x fastest. The old bounds are kept inside the
 * new, in case they were drawn larger on purpose. */
static void write_bounds(uint8_t *at, box_t *b)
{
    float c[3], r = 0;
    uint32_t ncorner = rd32(at + 16);
    int i;

    if (ncorner == 8) {
        for (i = 0; i < 8; i++)
            box_add(b, (const float[3]){ rdf(at + 20 + 12 * i),
                                         rdf(at + 24 + 12 * i),
                                         rdf(at + 28 + 12 * i) });
    } else {
        float oc[3] = { rdf(at), rdf(at + 4), rdf(at + 8) }, orr = rdf(at + 12);
        float lo[3] = { oc[0] - orr, oc[1] - orr, oc[2] - orr };
        float hi[3] = { oc[0] + orr, oc[1] + orr, oc[2] + orr };
        box_add(b, lo);
        box_add(b, hi);
    }
    for (i = 0; i < 3; i++) {
        float h = (b->hi[i] - b->lo[i]) / 2;
        c[i] = (b->hi[i] + b->lo[i]) / 2;
        r += h * h;
    }
    r = sqrtf(r) * 1.001f;
    for (i = 0; i < 3; i++)
        wrf(at + 4 * i, c[i]);
    wrf(at + 12, r);
    if (ncorner == 8)
        for (i = 0; i < 8; i++) {
            wrf(at + 20 + 12 * i, (i & 1) ? b->hi[0] : b->lo[0]);
            wrf(at + 24 + 12 * i, (i & 2) ? b->hi[1] : b->lo[1]);
            wrf(at + 28 + 12 * i, (i & 4) ? b->hi[2] : b->lo[2]);
        }
}

typedef struct {
    int      group, mat;
    uint32_t orig;                      /* its original index, or ~0u       */
    size_t   first, count;              /* into the sorted face order       */
} nbatch_t;

void model_built_free(model_built_t *b)
{
    free(b->obj);
    free(b->refs);
    memset(b, 0, sizeof *b);
}

int model_from_obj(const uint8_t *obj, size_t n, const uint8_t *refs,
                   uint32_t nref, const char *text, size_t text_n,
                   const model_newmat_t *extra, unsigned nextra,
                   model_built_t *out, char *whyb, size_t whysz)
{
    int extra_at[64];
    unsigned nused = 0, nmat, tmpl_mat = 0;
    gmodel_t m;
    obj_t o;
    opoly_t *op = NULL;
    size_t nop = 0, op_cap = 0, nb_cap = 0, i, j;
    nbatch_t *nb = NULL;
    size_t nnb = 0;
    uint32_t *tri_batch = NULL, *order = NULL, *tri_src = NULL;
    int32_t *uvmap = NULL;              /* per (tri corner): new uv index   */
    uint32_t *mat_first = NULL, *mat_count = NULL;
    uint32_t g, nbatch_orig = 0, uv_total = 0, k;
    size_t base_old, at_mat, at_batch, at_poly, at_vert, at_uv, base_new;
    uint8_t *nb_obj = NULL, *b;
    int ok = 0;

    memset(out, 0, sizeof *out);
    if (!g_open(obj, n, &m)) {
        snprintf(whyb, whysz, "the original model does not read");
        return 0;
    }
    if (m.n < 48 * 4 || m.w[10] < 48 * 4) {
        snprintf(whyb, whysz, "the original model's header is short");
        return 0;
    }
    if (nextra > 64) {
        snprintf(whyb, whysz, "more than 64 new materials");
        return 0;
    }
    for (i = 0; i < nextra; i++)
        extra_at[i] = -1;
    if (!obj_parse(text, text_n, &m, &o, extra, nextra, extra_at, &nused,
                   whyb, whysz)) {
        obj_free(&o);
        return 0;
    }
    nmat = m.w[G_NMAT] + nused;
    /* A new material copies the model's first textured one. */
    for (k = 0; k < m.w[G_NMAT]; k++)
        if (rd32(m.b + m.w[13] + k * G_MAT_SIZE + 4)) {
            tmpl_mat = k;
            break;
        }
    if (o.nv > 65535 || o.nt > 65535) {
        snprintf(whyb, whysz, "more than 65535 vertices or UVs");
        goto done;
    }

    /* The original polygons, keyed by where their corners are. */
    for (g = 0; g < m.w[1]; g++) {
        const uint8_t *gr = m.b + m.w[10] + g * G_GROUP_SIZE;
        uint32_t cnt = rd32(gr + 4), bt = rd32(gr + 8), bi;

        if ((uint64_t)bt + (uint64_t)cnt * G_BATCH_SIZE > m.n)
            goto broken;
        for (bi = 0; bi < cnt; bi++) {
            const uint8_t *ba = m.b + bt + bi * G_BATCH_SIZE;
            uint32_t np = rd32(ba), pp = rd32(ba + 4), mp = rd32(ba + 8), q;

            if ((uint64_t)pp + (uint64_t)np * G_POLY_SIZE > m.n || mp < m.w[13] ||
                (mp - m.w[13]) / G_MAT_SIZE >= m.w[G_NMAT])
                goto broken;
            for (q = 0; q < np; q++) {
                const uint8_t *pr = m.b + pp + q * G_POLY_SIZE;
                float P[3][3];
                int c;

                for (c = 0; c < 3; c++) {
                    uint32_t vi = rd16(pr + 28 + 6 * c);
                    const uint8_t *v;
                    if (vi >= m.w[5])
                        goto broken;
                    v = m.b + m.w[14] + vi * G_VERT_SIZE;
                    P[c][0] = rdf(v); P[c][1] = rdf(v + 4); P[c][2] = rdf(v + 8);
                }
                if (!grow((void **)&op, &op_cap, nop, sizeof *op))
                    goto oom;
                make_key(P, op[nop].key);
                op[nop].mat = (int)((mp - m.w[13]) / G_MAT_SIZE);
                op[nop].batch = (int)(nbatch_orig + bi);
                op[nop].rec = pp + q * G_POLY_SIZE;
                op[nop].used = 0;
                nop++;
            }
        }
        nbatch_orig += cnt;
    }
    if (nop > 1)
        qsort(op, nop, sizeof *op, opoly_cmp);

    /* Each face: its original polygon, if any, and so its batch. */
    tri_src = (uint32_t *)malloc(o.nf * sizeof *tri_src);
    tri_batch = (uint32_t *)malloc(o.nf * sizeof *tri_batch);
    order = (uint32_t *)malloc(o.nf * sizeof *order);
    if (!tri_src || !tri_batch || !order)
        goto oom;
    /* The batches: the original ones in order, a group's new ones after. */
    for (g = 0; g < m.w[1]; g++) {
        const uint8_t *gr = m.b + m.w[10] + g * G_GROUP_SIZE;
        uint32_t cnt = rd32(gr + 4), bt = rd32(gr + 8), bi;

        for (bi = 0; bi < cnt; bi++) {
            if (!grow((void **)&nb, &nb_cap, nnb, sizeof *nb))
                goto oom;
            nb[nnb].group = (int)g;
            nb[nnb].mat = (int)((rd32(m.b + bt + bi * G_BATCH_SIZE + 8) - m.w[13]) /
                                G_MAT_SIZE);
            nb[nnb].orig = (uint32_t)nnb;
            nb[nnb].first = nb[nnb].count = 0;
            nnb++;
        }
    }
    for (i = 0; i < o.nf; i++) {
        obj_tri_t *t = &o.f[i];
        float P[3][3];
        opoly_t probe, *hit;
        int c;

        memset(&probe, 0, sizeof probe);
        for (c = 0; c < 3; c++) {
            const vec3_t *v = &o.v[t->v[c]];
            P[c][0] = v->p[0]; P[c][1] = v->p[1]; P[c][2] = -v->p[2];
        }
        make_key(P, probe.key);
        probe.mat = t->mat;
        hit = nop ? (opoly_t *)bsearch(&probe, op, nop, sizeof *op, opoly_cmp) : NULL;
        if (hit) {
            /* A two-sided face is two polygons on the same corners, facing
             * apart: take the unused one that faces the way this face
             * does. */
            float A[3], D[3], No[3];
            opoly_t *lo = hit, *hi_ = hit, *best = NULL, *q;
            float bestdot = -2.0f;

            for (c = 0; c < 3; c++) {
                A[c] = P[1][c] - P[0][c];
                D[c] = P[2][c] - P[0][c];
            }
            /* P is in game coordinates, where the export mirrored z, so the
             * front of this OBJ face is the other side of this cross. */
            No[0] = -(A[1] * D[2] - A[2] * D[1]);
            No[1] = -(A[2] * D[0] - A[0] * D[2]);
            No[2] = -(A[0] * D[1] - A[1] * D[0]);
            while (lo > op && !opoly_cmp(lo - 1, &probe))
                lo--;
            while (hi_ + 1 < op + nop && !opoly_cmp(hi_ + 1, &probe))
                hi_++;
            for (q = lo; q <= hi_; q++) {
                const uint8_t *r = m.b + q->rec;
                float dot = No[0] * rdf(r + 16) + No[1] * rdf(r + 20) +
                            No[2] * rdf(r + 24);
                float len = sqrtf(No[0] * No[0] + No[1] * No[1] + No[2] * No[2]);
                dot = len > 0 ? dot / len : 0;
                if (q->used)
                    dot -= 4.0f;        /* only if nothing else is left     */
                if (dot > bestdot) {
                    bestdot = dot;
                    best = q;
                }
            }
            hit = best;
            hit->used = 1;
        }
        tri_src[i] = hit ? hit->rec : ~0u;
        if (hit && nb[hit->batch].group == t->group) {
            tri_batch[i] = (uint32_t)hit->batch;
        } else {
            size_t q;
            for (q = 0; q < nnb; q++)
                if (nb[q].group == t->group && nb[q].mat == t->mat)
                    break;
            if (q == nnb) {
                if (!grow((void **)&nb, &nb_cap, nnb, sizeof *nb))
                    goto oom;
                nb[nnb].group = t->group;
                nb[nnb].mat = t->mat;
                nb[nnb].orig = ~0u;
                nb[nnb].first = nb[nnb].count = 0;
                nnb++;
            }
            tri_batch[i] = (uint32_t)q;
        }
        nb[tri_batch[i]].count++;
    }
    /* Faces in batch order: by group, then the batch's place. */
    {
        size_t at = 0;
        for (g = 0; g < m.w[1]; g++)
            for (j = 0; j < nnb; j++)
                if (nb[j].group == (int)g) {
                    nb[j].first = at;
                    at += nb[j].count;
                    nb[j].count = 0;
                }
        for (i = 0; i < o.nf; i++) {
            nbatch_t *q = &nb[tri_batch[i]];
            order[q->first + q->count++] = (uint32_t)i;
        }
    }

    /* UVs: one block per material, as the game scales each material's
     * range by its texture's size once, at load. */
    uvmap = (int32_t *)malloc(o.nf * 3 * sizeof *uvmap);
    mat_first = (uint32_t *)calloc(nmat, sizeof *mat_first);
    mat_count = (uint32_t *)calloc(nmat, sizeof *mat_count);
    if (!uvmap || !mat_first || !mat_count)
        goto oom;
    {
        int32_t *seen = (int32_t *)malloc((o.nt + 1) * sizeof *seen);
        if (!seen)
            goto oom;
        for (k = 0; k < nmat; k++) {
            uint32_t had = k < m.w[G_NMAT] ? rd32(m.b + m.w[13] + k * G_MAT_SIZE + 4)
                                          : 1;
            mat_first[k] = uv_total;
            for (i = 0; i <= o.nt; i++)
                seen[i] = -1;
            for (i = 0; i < o.nf; i++) {
                obj_tri_t *t = &o.f[order[i]];
                int c;
                if (t->mat != (int)k)
                    continue;
                for (c = 0; c < 3; c++) {
                    size_t slot = t->t[c] < 0 ? o.nt : (size_t)t->t[c];
                    if (!had) {         /* untextured: no UVs at all        */
                        uvmap[3 * order[i] + c] = -1;
                        continue;
                    }
                    if (seen[slot] < 0)
                        seen[slot] = (int32_t)(uv_total++);
                    uvmap[3 * order[i] + c] = seen[slot];
                }
            }
            mat_count[k] = uv_total - mat_first[k];
        }
        free(seen);
    }
    if (uv_total > 65535) {
        snprintf(whyb, whysz, "more than 65535 UVs");
        goto done;
    }

    /* The new object: the old one, then the four tables. */
    base_old = (m.n + 3) & ~(size_t)3;
    /* New materials need the table longer, so it moves to the end too. */
    at_mat = nused ? base_old : m.w[13];
    at_batch = nused ? base_old + (size_t)nmat * G_MAT_SIZE : base_old;
    at_poly = at_batch + nnb * G_BATCH_SIZE;
    at_vert = at_poly + o.nf * G_POLY_SIZE;
    at_uv = at_vert + o.nv * G_VERT_SIZE;
    base_new = at_uv + (size_t)uv_total * G_UV_SIZE;
    if (base_new >= (1u << 24)) {
        snprintf(whyb, whysz, "the model would be over 16 MB");
        goto done;
    }
    nb_obj = (uint8_t *)calloc(1, 4 + base_new);
    if (!nb_obj)
        goto oom;
    memcpy(nb_obj, obj, 4 + m.n);
    wr32(nb_obj, (uint32_t)base_new | (uint32_t)obj[3] << 24);
    b = nb_obj + 4;
    if (nused) {
        memcpy(b + at_mat, m.b + m.w[13], (size_t)m.w[G_NMAT] * G_MAT_SIZE);
        for (k = m.w[G_NMAT]; k < nmat; k++) {
            uint8_t *mr = b + at_mat + (size_t)k * G_MAT_SIZE;
            memcpy(mr, m.b + m.w[13] + tmpl_mat * G_MAT_SIZE, G_MAT_SIZE);
            wr32(mr + G_MAT_TEX, 0);    /* the reference fills it in        */
            if (!rd32(mr + 4))
                wr32(mr + 4, 1);        /* textured: has a UV range         */
        }
    }

    /* Vertices: game z, and the original's tail where one is there. */
    for (i = 0; i < o.nv; i++) {
        uint8_t *v = b + at_vert + i * G_VERT_SIZE;
        wrf(v, o.v[i].p[0]);
        wrf(v + 4, o.v[i].p[1]);
        wrf(v + 8, -o.v[i].p[2]);
        wrf(v + 20, 1.0f);              /* what nearly every vertex has     */
    }
    for (i = 0; i < o.nv && i < m.w[5]; i++) {
        /* The export kept the original order, and a model edited outside
         * Blender often still has it: a vertex where the original's was
         * keeps the rest of the original's record. */
        const uint8_t *ov = m.b + m.w[14] + i * G_VERT_SIZE;
        uint8_t *v = b + at_vert + i * G_VERT_SIZE;
        if (Q(rdf(ov)) == Q(rdf(v)) && Q(rdf(ov + 4)) == Q(rdf(v + 4)) &&
            Q(rdf(ov + 8)) == Q(rdf(v + 8)))
            memcpy(v + 12, ov + 12, 12);
    }
    /* UVs. */
    for (i = 0; i < o.nf; i++) {
        obj_tri_t *t = &o.f[i];
        int c;
        for (c = 0; c < 3; c++) {
            int32_t u = uvmap[3 * i + c];
            uint8_t *d;
            if (u < 0)
                continue;
            d = b + at_uv + (size_t)u * G_UV_SIZE;
            if (t->t[c] >= 0) {
                wrf(d, o.t[2 * t->t[c]]);
                wrf(d + 4, 1.0f - o.t[2 * t->t[c] + 1]);
            } else {
                wrf(d + 4, 1.0f);       /* the OBJ's (0, 0)                 */
            }
        }
    }
    for (k = 0; k < nmat; k++) {
        uint8_t *mr = b + at_mat + k * G_MAT_SIZE;
        if (rd32(mr + 4)) {
            wr16(mr + 2, mat_first[k]);
            wr32(mr + 4, mat_count[k]);
        }
    }
    /* Polygons. */
    for (i = 0; i < o.nf; i++) {
        uint32_t f = order[i];
        obj_tri_t *t = &o.f[f];
        uint8_t *pr = b + at_poly + i * G_POLY_SIZE;
        float P[3][3], N[3];
        int corner[3] = { 0, 1, 2 }, c;
        uint32_t color[3], tmpl = tri_src[f];
        box_t bx = { { 0 }, { 0 }, 0 };

        for (c = 0; c < 3; c++) {
            const vec3_t *v = &o.v[t->v[c]];
            P[c][0] = v->p[0]; P[c][1] = v->p[1]; P[c][2] = -v->p[2];
        }
        if (tmpl == ~0u) {
            /* A new face: shading from its material's first polygon. */
            size_t q;
            for (q = 0; q < nop; q++)
                if (op[q].mat == t->mat)
                    break;
            tmpl = q < nop ? op[q].rec : (nop ? op[0].rec : ~0u);
            for (c = 0; c < 3; c++)
                color[c] = tmpl == ~0u ? 0 : rd16(m.b + tmpl + 30);
            {
                /* The OBJ's front, in the game's coordinates. */
                float a[3], d[3], len;
                const vec3_t *v0 = &o.v[t->v[0]], *v1 = &o.v[t->v[1]],
                             *v2 = &o.v[t->v[2]];
                for (c = 0; c < 3; c++) {
                    a[c] = v1->p[c] - v0->p[c];
                    d[c] = v2->p[c] - v0->p[c];
                }
                N[0] = a[1] * d[2] - a[2] * d[1];
                N[1] = a[2] * d[0] - a[0] * d[2];
                N[2] = -(a[0] * d[1] - a[1] * d[0]);
                len = sqrtf(N[0] * N[0] + N[1] * N[1] + N[2] * N[2]);
                for (c = 0; c < 3; c++)
                    N[c] = len > 0 ? N[c] / len : (c == 1);
            }
        } else {
            /* The original record; its corners in its own order. */
            const uint8_t *src = m.b + tmpl;
            int s, taken = 0;
            memcpy(pr, src, G_POLY_SIZE);
            /* A permutation: a degenerate face has two corners in one
             * place, and each must still be used once. */
            for (s = 0; s < 3; s++) {
                const uint8_t *v = m.b + m.w[14] + rd16(src + 28 + 6 * s) * G_VERT_SIZE;
                color[s] = rd16(src + 30 + 6 * s);
                for (c = 0; c < 3; c++)
                    if (!(taken & 1 << c) &&
                        Q(P[c][0]) == Q(rdf(v)) && Q(P[c][1]) == Q(rdf(v + 4)) &&
                        Q(P[c][2]) == Q(rdf(v + 8))) {
                        corner[s] = c;
                        taken |= 1 << c;
                        break;
                    }
            }
            if (taken != 7)
                corner[0] = 0, corner[1] = 1, corner[2] = 2;
            for (c = 0; c < 3; c++)
                N[c] = rdf(src + 16 + 4 * c);
        }
        for (c = 0; c < 3; c++) {
            int src_c = corner[c];
            int32_t u = uvmap[3 * f + src_c];
            uint32_t uvi = u >= 0 ? (uint32_t)u :
                           (tmpl == ~0u ? 0 : rd16(m.b + tmpl + 32));
            wr16(pr + 28 + 6 * c, (uint32_t)t->v[src_c]);
            wr16(pr + 30 + 6 * c, color[c] < m.w[7] ? color[c] : 0);
            wr16(pr + 32 + 6 * c, uvi);
            box_add(&bx, P[src_c]);
        }
        wr16(pr + 46, 0);
        {
            float r = 0;
            for (c = 0; c < 3; c++) {
                float h = (bx.hi[c] - bx.lo[c]) / 2;
                wrf(pr + 4 * c, (bx.hi[c] + bx.lo[c]) / 2);
                r += h * h;
            }
            wrf(pr + 12, sqrtf(r));
            for (c = 0; c < 3; c++)
                wrf(pr + 16 + 4 * c, N[c]);
        }
    }
    /* Batches, and each group's count, table and bounds. */
    {
        box_t all = { { 0 }, { 0 }, 0 };
        size_t at = 0;

        for (g = 0; g < m.w[1]; g++) {
            uint8_t *gr = b + m.w[10] + g * G_GROUP_SIZE;
            uint32_t cnt = 0;
            box_t gb = { { 0 }, { 0 }, 0 };

            for (j = 0; j < nnb; j++) {
                uint8_t *ba;
                if (nb[j].group != (int)g)
                    continue;
                ba = b + at_batch + (at + cnt) * G_BATCH_SIZE;
                wr32(ba, (uint32_t)nb[j].count);
                wr32(ba + 4, (uint32_t)(at_poly + nb[j].first * G_POLY_SIZE));
                wr32(ba + 8, (uint32_t)(at_mat + (size_t)nb[j].mat * G_MAT_SIZE));
                for (i = nb[j].first; i < nb[j].first + nb[j].count; i++) {
                    int c;
                    for (c = 0; c < 3; c++) {
                        const vec3_t *v = &o.v[o.f[order[i]].v[c]];
                        float p[3] = { v->p[0], v->p[1], -v->p[2] };
                        box_add(&gb, p);
                        box_add(&all, p);
                    }
                }
                cnt++;
            }
            wr32(gr + 4, cnt);
            wr32(gr + 8, (uint32_t)(at_batch + at * G_BATCH_SIZE));
            if (gb.any)
                write_bounds(gr + 12, &gb);
            at += cnt;
        }
        if (all.any)
            write_bounds(b + 19 * 4, &all);
    }
    /* The header's counts and tables. */
    wr32(b + 3 * 4, (uint32_t)o.nf);
    wr32(b + G_NBATCH * 4, (uint32_t)nnb);
    wr32(b + 5 * 4, (uint32_t)o.nv);
    wr32(b + 6 * 4, uv_total);
    wr32(b + 11 * 4, (uint32_t)at_batch);
    wr32(b + 12 * 4, (uint32_t)at_poly);
    wr32(b + 14 * 4, (uint32_t)at_vert);
    wr32(b + 15 * 4, (uint32_t)at_uv);
    wr32(b + 13 * 4, (uint32_t)at_mat);
    wr32(b + G_NMAT * 4, nmat);

    /* References: the old batch table's fixups go, the new one's come. */
    out->refs = (uint8_t *)calloc(nref + 2 * nnb + nused + 1, R2_REF_SIZE);
    if (!out->refs)
        goto oom;
    {
        uint32_t r, w = 0;
        for (j = 0; j < nnb; j++) {
            uint32_t ba = (uint32_t)(at_batch + j * G_BATCH_SIZE);
            wr32(out->refs + (w++) * R2_REF_SIZE + 12, ba + 4);
            wr32(out->refs + (w++) * R2_REF_SIZE + 12, ba + 8);
        }
        for (r = 0; r < nref; r++) {
            const uint8_t *ref = refs + (size_t)r * R2_REF_SIZE;
            uint32_t pat = rd32(ref + 12);
            if (!ref[0] && pat >= m.w[11] &&
                pat < m.w[11] + nbatch_orig * G_BATCH_SIZE)
                continue;
            memcpy(out->refs + w * R2_REF_SIZE, ref, R2_REF_SIZE);
            /* Into a material table that moved: the same place in it. */
            if (pat >= m.w[13] && pat < m.w[13] + m.w[G_NMAT] * G_MAT_SIZE)
                wr32(out->refs + w * R2_REF_SIZE + 12,
                     (uint32_t)(pat - m.w[13] + at_mat));
            w++;
        }
        for (j = 0; j < nextra; j++) {
            uint8_t *ref;
            if (extra_at[j] < 0)
                continue;
            ref = out->refs + (w++) * R2_REF_SIZE;
            memcpy(ref, extra[j].tex, strnlen(extra[j].tex, R2_NAME_LEN));
            wr32(ref + 12, (uint32_t)(at_mat + (size_t)(m.w[G_NMAT] + (unsigned)extra_at[j]) *
                                      G_MAT_SIZE + G_MAT_TEX));
        }
        out->nref = w;
    }
    out->obj = nb_obj;
    out->obj_n = 4 + base_new;
    nb_obj = NULL;
    snprintf(whyb, whysz, "%u faces, %u vertices, %u UVs in %u batches, %u "
             "new material(s)", (unsigned)o.nf, (unsigned)o.nv, uv_total,
             (unsigned)nnb, nused);
    ok = 1;
    goto done;
broken:
    snprintf(whyb, whysz, "the original model's tables do not read");
    goto done;
oom:
    snprintf(whyb, whysz, "out of memory");
done:
    if (!ok)
        model_built_free(out);
    free(nb_obj);
    free(op);
    free(nb);
    free(tri_batch);
    free(tri_src);
    free(order);
    free(uvmap);
    free(mat_first);
    free(mat_count);
    obj_free(&o);
    return ok;
}

/* ---- a new texture ------------------------------------------------------ */
static uint32_t pow2_floor(uint32_t v)
{
    uint32_t p = 1;
    while (p * 2 <= v)
        p *= 2;
    return p;
}

void rgba_shrink(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst,
                 uint32_t tw, uint32_t th);

int tex_build(const uint8_t *rgba, uint32_t w, uint32_t h, abuf_t *out,
              uint32_t *ow, uint32_t *oh, uint32_t *ofmt)
{
    uint32_t tw, th, l, fmt, lod_large, aspect, ratio;
    int alpha = 0, partial = 0;
    uint8_t *img, hdr[0x28];
    size_t i;
    int ok;

    if (!w || !h)
        return 0;
    /* The picture's own proportions, its longer side at most 256. */
    tw = pow2_floor(w);
    th = pow2_floor(h);
    while (tw > 256 || th > 256) {
        tw = tw > 1 ? tw / 2 : 1;
        th = th > 1 ? th / 2 : 1;
    }
    if (tw > th * 8) tw = th * 8;
    if (th > tw * 8) th = tw * 8;
    /* Area average of the source into tw x th. */
    img = (uint8_t *)malloc((size_t)tw * th * 4);
    if (!img)
        return 0;
    rgba_shrink(rgba, w, h, img, tw, th);
    for (i = 0; i < (size_t)tw * th; i++) {
        uint8_t a = img[4 * i + 3];
        if (a != 255) alpha = 1;
        if (a != 0 && a != 255) partial = 1;
    }
    /* As the game's own mipmapped textures are, every one of them: ARGB
     * 1555, or 4444 for soft alpha. (It never uses 565.) */
    (void)alpha;
    fmt = partial ? TEX_ARGB_4444 : TEX_ARGB_1555;
    ratio = tw >= th ? tw / th : th / tw;
    for (l = 0; (1u << l) < ratio; l++) ;
    aspect = tw >= th ? 3 - l : 3 + l;
    for (l = 0; (256u >> l) > (tw > th ? tw : th); l++) ;
    lod_large = l;
    memset(hdr, 0, sizeof hdr);
    wr32(hdr + 0x0c, 2);                /* as every mipmapped texture has   */
    wr32(hdr + 0x10, fmt);
    wr32(hdr + 0x14, tw);
    wr32(hdr + 0x18, th);
    wr32(hdr + 0x1c, lod_large);
    /* Down to the level whose short side is 1, as the game's stop. */
    wr32(hdr + 0x20, 8 - (aspect < 3 ? 3 - aspect : aspect - 3));
    wr32(hdr + 0x24, aspect);
    {
        /* The object: header, then every level, sized by its own parse. */
        tex_info_t t;
        uint8_t big[0x28];
        size_t total;
        uint8_t *full;

        memcpy(big, hdr, sizeof big);
        if (!tex_parse(big, (size_t)-1, &t)) {
            free(img);
            return 0;
        }
        total = t.texel_off + t.texel_bytes;
        full = (uint8_t *)calloc(1, total);
        if (!full) {
            free(img);
            return 0;
        }
        memcpy(full, hdr, sizeof hdr);
        wr32(full, (uint32_t)(total - 4) | (uint32_t)'M' << 24);
        ok = tex_encode(&t, full, total, img, full + t.texel_off);
        if (ok)
            abuf_put(out, full, total);
        free(full);
    }
    free(img);
    *ow = tw;
    *oh = th;
    *ofmt = fmt;
    return ok && !out->oom;
}

/* ---- HD ---------------------------------------------------------------- */
uint64_t tex_hd_key(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *texels,
                    size_t bytes)
{
    uint8_t head[12];
    uint64_t k = 14695981039346656037ULL;
    size_t i;

    wr32(head, fmt);
    wr32(head + 4, w);
    wr32(head + 8, h);
    for (i = 0; i < sizeof head; i++) {
        k ^= head[i];
        k *= 1099511628211ULL;
    }
    for (i = 0; i < bytes; i++) {
        k ^= texels[i];
        k *= 1099511628211ULL;
    }
    return k;
}

void rgba_shrink(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst,
                 uint32_t tw, uint32_t th)
{
    uint32_t x, y;

    for (y = 0; y < th; y++)
        for (x = 0; x < tw; x++) {
            uint32_t x0 = x * w / tw, x1 = (x + 1) * w / tw;
            uint32_t y0 = y * h / th, y1 = (y + 1) * h / th, c, sx, sy, n;
            uint32_t sum[4] = { 0, 0, 0, 0 };
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            n = (x1 - x0) * (y1 - y0);
            for (sy = y0; sy < y1; sy++)
                for (sx = x0; sx < x1; sx++)
                    for (c = 0; c < 4; c++)
                        sum[c] += src[4 * ((size_t)sy * w + sx) + c];
            for (c = 0; c < 4; c++)
                dst[4 * ((size_t)y * tw + x) + c] = (uint8_t)((sum[c] + n / 2) / n);
        }
}

/* ---- WAV ---------------------------------------------------------------- */
int wav_parse(const uint8_t *w, size_t n, uint32_t *rate, uint32_t *channels,
              uint32_t *bits, size_t *data_off, size_t *data_n)
{
    size_t at;
    uint32_t tag = 0;

    *rate = *channels = *bits = 0;
    *data_off = *data_n = 0;
    if (n < 12 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4))
        return 0;
    for (at = 12; at + 8 <= n; ) {
        uint32_t len = rd32(w + at + 4);

        if (len > n - at - 8)
            len = (uint32_t)(n - at - 8);   /* a short last chunk           */
        if (!memcmp(w + at, "fmt ", 4) && len >= 16) {
            tag = rd16(w + at + 8);
            *channels = rd16(w + at + 10);
            *rate = rd32(w + at + 12);
            *bits = rd16(w + at + 22);
        } else if (!memcmp(w + at, "data", 4)) {
            *data_off = at + 8;
            *data_n = len;
        }
        at += 8 + (size_t)len + (len & 1u);
    }
    return tag == 1 && *rate && *channels && *data_off;
}

int16_t *wav_to_mono16(const uint8_t *w, size_t n, uint32_t rate,
                       uint32_t *frames)
{
    uint32_t r, ch, bits, in_frames, out_n, i;
    size_t off, dn;
    int16_t *out;

    *frames = 0;
    if (!wav_parse(w, n, &r, &ch, &bits, &off, &dn) || bits != 16 ||
        (ch != 1 && ch != 2) || !rate)
        return NULL;
    in_frames = (uint32_t)(dn / (2u * ch));
    out_n = (uint32_t)((uint64_t)in_frames * rate / r);
    if (!in_frames || !out_n || !(out = (int16_t *)malloc((size_t)out_n * 2)))
        return NULL;
    for (i = 0; i < out_n; i++) {
        uint64_t pos = (uint64_t)i * r * 65536u / rate;
        uint32_t a = (uint32_t)(pos >> 16), b = a + 1 < in_frames ? a + 1 : a;
        int32_t fa, fb, fr = (int32_t)(pos & 0xffff);
        const uint8_t *pa = w + off + (size_t)a * 2u * ch;
        const uint8_t *pb = w + off + (size_t)b * 2u * ch;

        fa = (int16_t)rd16(pa);
        fb = (int16_t)rd16(pb);
        if (ch == 2) {
            fa = (fa + (int16_t)rd16(pa + 2)) / 2;
            fb = (fb + (int16_t)rd16(pb + 2)) / 2;
        }
        out[i] = (int16_t)(fa + (((fb - fa) * fr) >> 16));
    }
    *frames = out_n;
    return out;
}

int bnk_wavs(const uint8_t *f, size_t n, uint32_t *off, uint32_t *len, int max)
{
    size_t at = 0;
    int count = 0;

    while (at + 12 <= n && count < max) {
        const uint8_t *r = memmem_(f + at, n - at, "RIFF", 4);
        size_t pos, sz;

        if (!r)
            break;
        pos = (size_t)(r - f);
        if (pos + 12 > n || memcmp(r + 8, "WAVE", 4)) {
            at = pos + 4;
            continue;
        }
        sz = (size_t)rd32(r + 4) + 8;
        if (sz > n - pos)
            sz = n - pos;
        off[count] = (uint32_t)pos;
        len[count] = (uint32_t)sz;
        count++;
        at = pos + sz;
    }
    return count;
}
