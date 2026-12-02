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

/* A course by its name as the player writes it ("Lost Island",
 * lost_island, lostisland), its four-letter code (AMAZ) or its letter (J):
 * the letter, upper case, or 0. */
static void squash(const char *s, char *out, size_t cap)
{
    size_t n = 0;

    for (; *s && n + 1 < cap; s++)
        if ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))
            out[n++] = *s;
        else if (*s >= 'A' && *s <= 'Z')
            out[n++] = (char)(*s - 'A' + 'a');
    out[n] = 0;
}

char asset_track_letter(const char *name)
{
    char want[48], have[48];
    size_t i, k;

    squash(name, want, sizeof want);
    if (!want[0])
        return 0;
    for (i = 0; i < sizeof k_track_letters / sizeof k_track_letters[0]; i++) {
        squash(k_track_letters[i].name, have, sizeof have);
        if (!strcmp(want, have) ||
            (!want[1] && want[0] == k_track_letters[i].letter - 'A' + 'a'))
            return k_track_letters[i].letter;
    }
    for (i = 0; i < sizeof k_tracks / sizeof k_tracks[0]; i++) {
        squash(k_tracks[i].code, have, sizeof have);
        if (!strcmp(want, have))
            for (k = 0; k < sizeof k_track_letters / sizeof k_track_letters[0]; k++)
                if (!strcmp(k_tracks[i].name, k_track_letters[k].name))
                    return k_track_letters[k].letter;
    }
    return 0;
}

const char *asset_track_name(char letter)
{
    size_t i;

    for (i = 0; i < sizeof k_track_letters / sizeof k_track_letters[0]; i++)
        if (k_track_letters[i].letter == letter)
            return k_track_letters[i].name;
    return NULL;
}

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

/* ---- Arctic's .mif models ----------------------------------------------- */
#define MIF_MODEL   0xccc1u
#define MIF_HEAD    96u
#define MIF_VERT    28u
#define MIF_FACE    24u
#define MIF_TEXNAME 36u

typedef struct {
    size_t   at, end;                   /* the chunk, its 8-byte head too   */
    uint32_t nv, nf, nt;
    size_t   vtx, word, face, tex, tail;
} mif_obj_t;

/* The chunk at at: 0 when it runs past the end or is not a chunk. */
static size_t mif_next(const uint8_t *f, size_t n, size_t at)
{
    uint32_t tag, size;

    if (at + 8 > n)
        return 0;
    tag = rd32(f + at);
    size = rd32(f + at + 4);
    if ((tag & 0xfff0u) != 0xccc0u || size > n - at - 8)
        return 0;
    return at + 8 + size;
}

static int mif_obj(const uint8_t *f, size_t n, size_t at, mif_obj_t *o)
{
    uint32_t w;
    uint64_t need;

    memset(o, 0, sizeof *o);
    o->at = at;
    o->end = mif_next(f, n, at);
    if (!o->end || rd32(f + at) != MIF_MODEL || o->end - at < MIF_HEAD + 4)
        return 0;
    w = rd32(f + at + 60);
    if (w % 7)
        return 0;
    o->nv = w / 7 + 1;
    o->nf = rd32(f + at + 80);
    o->nt = rd32(f + at + 88);
    need = (uint64_t)MIF_HEAD + (uint64_t)o->nv * MIF_VERT + 4 +
           (uint64_t)o->nf * MIF_FACE + (uint64_t)o->nt * MIF_TEXNAME;
    if (need > o->end - at)
        return 0;
    o->vtx = at + MIF_HEAD;
    o->word = o->vtx + (size_t)o->nv * MIF_VERT;
    o->face = o->word + 4;
    o->tex = o->face + (size_t)o->nf * MIF_FACE;
    o->tail = o->tex + (size_t)o->nt * MIF_TEXNAME;
    return 1;
}

static void mif_texname(const uint8_t *f, const mif_obj_t *o, uint32_t k,
                        char *out, size_t cap)
{
    const uint8_t *p = f + o->tex + (size_t)k * MIF_TEXNAME;
    size_t i;

    for (i = 0; i + 1 < cap && i < 32 && p[i]; i++)
        out[i] = (char)p[i];
    out[i] = '\0';
}

/* The model's name as an OBJ object name: printable, no spaces. */
static void mif_objname(const uint8_t *f, const mif_obj_t *o, char *out)
{
    size_t i;

    for (i = 0; i < 16 && f[o->at + 8 + i]; i++) {
        uint8_t c = f[o->at + 8 + i];
        out[i] = (char)(c > ' ' && c < 127 ? c : '_');
    }
    out[i] = '\0';
}

/* s and t per unit of u and v: the long side spans 256. */
static void mif_scale(mif_dims_fn dims, void *ctx, const char *tex,
                      double *su, double *sv)
{
    uint32_t w = 0, h = 0, m;

    if (!dims || !dims(ctx, tex, &w, &h) || !w || !h)
        w = h = 1;
    m = w > h ? w : h;
    *su = 256.0 * w / m;
    *sv = 256.0 * h / m;
}

/* "name.wms" -> "name" */
static void mif_stem(const char *tex, char *out, size_t cap)
{
    size_t l = strlen(tex);

    if (l > 4 && (!strcmp(tex + l - 4, ".wms") || !strcmp(tex + l - 4, ".WMS")))
        l -= 4;
    if (l >= cap)
        l = cap - 1;
    memcpy(out, tex, l);
    out[l] = '\0';
}

/* A track's ground: a 0xccc9 chunk (the game's loader is snow.exe's
 * 0x4da5c8). After the chunk head: 0, 4, the sections, the textures, the
 * faces, the vertices, two words of list total and grid lengths, the grid's
 * origin and cell size, its columns and rows, then 256 32-byte texture
 * names; the sections (100 bytes: a word and the 8 corners of a box, then
 * a count and a pointer), each section's count + 1 face numbers, 24-byte
 * faces (two words, three vertex numbers, a texture), 32-byte vertices (x y
 * z s t ARGB and two words), then grids of face and vertex numbers. */
#define TER_SECT   108u
#define TER_FACE   24u
#define TER_VERT   32u
#define TER_NAMES  256u

typedef struct {
    size_t   at, end, d;                /* the chunk; d: past its head      */
    uint32_t nsect, ntex, nf, nv;
    size_t   sect, lists, face, vtx;
} mif_ter_t;

static int mif_ter(const uint8_t *f, size_t n, size_t at, mif_ter_t *t)
{
    uint64_t total = 0, end;
    uint32_t i;

    memset(t, 0, sizeof *t);
    t->at = at;
    t->end = mif_next(f, n, at);
    t->d = at + 8;
    if (!t->end || rd32(f + at) != 0xccc9u || t->end - t->d < 0x2038 ||
        rd32(f + t->d) != 0 || rd32(f + t->d + 4) != 4)
        return 0;
    t->nsect = rd32(f + t->d + 8);
    t->ntex = rd32(f + t->d + 12);
    t->nf = rd32(f + t->d + 16);
    t->nv = rd32(f + t->d + 20);
    if (t->ntex > TER_NAMES || t->nsect > 65536)
        return 0;
    t->sect = t->d + 0x2038;
    t->lists = t->sect + (size_t)t->nsect * TER_SECT;
    if (t->lists > t->end)
        return 0;
    for (i = 0; i < t->nsect; i++)
        total += (uint64_t)rd32(f + t->sect + (size_t)i * TER_SECT + 0x64) + 1;
    end = t->lists + total * 4;
    t->face = (size_t)end;
    end += (uint64_t)t->nf * TER_FACE;
    t->vtx = (size_t)end;
    end += (uint64_t)t->nv * TER_VERT;
    if (end > t->end)
        return 0;
    for (i = 0; i < t->nf; i++) {
        const uint8_t *fc = f + t->face + (size_t)i * TER_FACE;
        if (rd32(fc + 8) >= t->nv || rd32(fc + 12) >= t->nv ||
            rd32(fc + 16) >= t->nv)
            return 0;
    }
    return 1;
}

int mif_models(const uint8_t *f, size_t n)
{
    size_t at = 0, next;
    int count = 0;

    for (; (next = mif_next(f, n, at)) != 0; at = next) {
        mif_obj_t o;
        mif_ter_t t;
        if ((mif_obj(f, n, at, &o) && o.nf) || (mif_ter(f, n, at, &t) && t.nf))
            count++;
    }
    return count;
}

/* A model's or the ground's tables, for one OBJ writer. */
typedef struct {
    const uint8_t *vb, *fb, *names;
    size_t   vstride, x, st, argb;      /* vertex: stride; x, s, ARGB at    */
    size_t   fstride, fv, ft;           /* face: stride; vertices, texture  */
    uint32_t vdiv;                      /* vertex numbers: word offsets (7) */
    size_t   nstride, nlen;             /* texture names                    */
    uint32_t nv, nf, nt;
} mesh_t;

static void mesh_texname(const mesh_t *m, uint32_t k, char *out, size_t cap)
{
    const uint8_t *p = m->names + (size_t)k * m->nstride;
    size_t i;

    for (i = 0; i + 1 < cap && i < m->nlen && p[i]; i++)
        out[i] = (char)p[i];
    out[i] = '\0';
}

typedef struct {
    abuf_t *obj, *mtl;
    mif_dims_fn dims;
    mif_path_fn path;
    void *ctx;
    uint32_t base, tbase;
    char done[512][36];
    unsigned ndone;
} obj_out_t;

static int mesh_obj(obj_out_t *w, const mesh_t *m, const char *oname)
{
    double (*tsc)[2];
    uint32_t cur = 0xffffffffu, *cls, *vtx, i;

    /* A texture's size sets what its s and t are in u and v, so a vertex
     * two textures of different sizes share gets a u and v for each: one
     * vt per vertex and size. */
    tsc = (double (*)[2])calloc(m->nt + 1, sizeof *tsc);
    cls = (uint32_t *)calloc(m->nt + 1, sizeof *cls);
    vtx = (uint32_t *)calloc((size_t)m->nv * (m->nt + 1), sizeof *vtx);
    if (!tsc || !cls || !vtx) {
        free(tsc); free(cls); free(vtx);
        return 0;
    }
    for (i = 0; i <= m->nt; i++) {
        char tex[40] = "";
        uint32_t k;
        if (i < m->nt)
            mesh_texname(m, i, tex, sizeof tex);
        mif_scale(w->dims, w->ctx, tex, &tsc[i][0], &tsc[i][1]);
        for (k = 0; k < i; k++)
            if (tsc[k][0] == tsc[i][0] && tsc[k][1] == tsc[i][1])
                break;
        cls[i] = k;
    }
    for (i = 0; i < m->nf; i++) {
        const uint8_t *fc = m->fb + (size_t)i * m->fstride;
        uint32_t t = rd32(fc + m->ft), c;
        for (c = 0; c < 3; c++) {
            uint32_t v = rd32(fc + m->fv + 4 * c) / m->vdiv;
            if (v < m->nv)
                vtx[(size_t)v * (m->nt + 1) + cls[t < m->nt ? t : m->nt]] = 1;
        }
    }
    abuf_printf(w->obj, "o %s\n", oname);
    for (i = 0; i < m->nv; i++) {
        const uint8_t *v = m->vb + (size_t)i * m->vstride;
        uint32_t argb = rd32(v + m->argb);
        abuf_printf(w->obj, "v %.9g %.9g %.9g %.6g %.6g %.6g\n",
                    (double)rdf(v + m->x), (double)rdf(v + m->x + 4),
                    -(double)rdf(v + m->x + 8),
                    ((argb >> 16) & 255) / 255.0,
                    ((argb >> 8) & 255) / 255.0, (argb & 255) / 255.0);
    }
    for (i = 0; i < m->nv; i++) {
        const uint8_t *v = m->vb + (size_t)i * m->vstride;
        uint32_t k;
        for (k = 0; k <= m->nt; k++) {
            uint32_t *slot = &vtx[(size_t)i * (m->nt + 1) + k];
            if (!*slot)
                continue;
            *slot = w->tbase++;
            abuf_printf(w->obj, "vt %.17g %.17g\n",
                        (double)rdf(v + m->st) / tsc[k][0],
                        1.0 - (double)rdf(v + m->st + 4) / tsc[k][1]);
        }
    }
    for (i = 0; i < m->nf; i++) {
        const uint8_t *fc = m->fb + (size_t)i * m->fstride;
        uint32_t t = rd32(fc + m->ft);
        uint32_t a = rd32(fc + m->fv) / m->vdiv, b = rd32(fc + m->fv + 4) / m->vdiv,
                 c = rd32(fc + m->fv + 8) / m->vdiv, sz = cls[t < m->nt ? t : m->nt];
        uint32_t ta, tb, tc;

        if (a >= m->nv || b >= m->nv || c >= m->nv)
            continue;
        ta = vtx[(size_t)a * (m->nt + 1) + sz];
        tb = vtx[(size_t)b * (m->nt + 1) + sz];
        tc = vtx[(size_t)c * (m->nt + 1) + sz];
        if (t != cur) {
            char tex[40] = "", stem[40];
            unsigned k;

            cur = t;
            if (t < m->nt)
                mesh_texname(m, t, tex, sizeof tex);
            mif_stem(tex[0] ? tex : "none", stem, sizeof stem);
            abuf_printf(w->obj, "usemtl %s\n", stem);
            for (k = 0; k < w->ndone; k++)
                if (!strcmp(w->done[k], stem))
                    break;
            if (k == w->ndone) {
                const char *p = tex[0] && w->path ? w->path(w->ctx, tex) : NULL;
                if (w->ndone < 512)
                    memcpy(w->done[w->ndone++], stem, strlen(stem) + 1);
                abuf_printf(w->mtl, "\nnewmtl %s\nKd 1 1 1\n", stem);
                if (p)
                    abuf_printf(w->mtl, "map_Kd %s\n", p);
            }
        }
        /* z is negated, so the winding turns. */
        abuf_printf(w->obj, "f %u/%u %u/%u %u/%u\n", a + w->base, ta,
                    c + w->base, tc, b + w->base, tb);
    }
    free(tsc);
    free(cls);
    free(vtx);
    w->base += m->nv;
    return 1;
}

int mif_to_obj(const uint8_t *f, size_t n, const char *mtl_name,
               mif_dims_fn dims, mif_path_fn path, void *ctx,
               abuf_t *obj, abuf_t *mtl)
{
    size_t at = 0, next;
    uint32_t ordinal = 0;
    obj_out_t *w = (obj_out_t *)calloc(1, sizeof *w);
    int any = 0;

    if (!w)
        return 0;
    w->obj = obj;
    w->mtl = mtl;
    w->dims = dims;
    w->path = path;
    w->ctx = ctx;
    w->base = w->tbase = 1;
    abuf_printf(obj, "# Arctic Thunder model, exported by VCThunder.\n"
                     "# Each o NN_NAME is a model of the file; keep the NN_.\n"
                     "mtllib %s\n", mtl_name);
    abuf_printf(mtl, "# Arctic Thunder materials, one per texture.\n");
    for (; (next = mif_next(f, n, at)) != 0; at = next) {
        mif_obj_t o;
        mif_ter_t t;
        mesh_t m;
        char name[20], oname[32];

        memset(&m, 0, sizeof m);
        if (rd32(f + at) == MIF_MODEL) {
            ordinal++;
            if (!mif_obj(f, n, at, &o) || !o.nf)
                continue;
            m.vb = f + o.vtx; m.vstride = MIF_VERT; m.x = 4; m.st = 16; m.argb = 24;
            m.fb = f + o.face; m.fstride = MIF_FACE; m.fv = 4; m.ft = 16; m.vdiv = 7;
            m.names = f + o.tex; m.nstride = MIF_TEXNAME; m.nlen = 32;
            m.nv = o.nv; m.nf = o.nf; m.nt = o.nt;
            mif_objname(f, &o, name);
            snprintf(oname, sizeof oname, "%02u_%s", ordinal, name);
        } else if (mif_ter(f, n, at, &t) && t.nf) {
            m.vb = f + t.vtx; m.vstride = TER_VERT; m.x = 0; m.st = 12; m.argb = 20;
            m.fb = f + t.face; m.fstride = TER_FACE; m.fv = 8; m.ft = 20; m.vdiv = 1;
            m.names = f + t.d + 0x38; m.nstride = 32; m.nlen = 31;
            m.nv = t.nv; m.nf = t.nf; m.nt = t.ntex;
            snprintf(oname, sizeof oname, "00_ground");
        } else {
            continue;
        }
        if (!mesh_obj(w, &m, oname)) {
            free(w);
            return 0;
        }
        any = 1;
    }
    free(w);
    return any && !obj->oom && !mtl->oom;
}

/* ---- the OBJ, read back -------------------------------------------------- */
typedef struct {
    float   p[3], rgb[3];
    int     has_rgb;
} mo_v_t;
typedef struct { uint32_t v, t, mat; } mo_corner_t;
typedef struct {
    char     name[64];
    unsigned ordinal;
    size_t   first, count;              /* corners, three per triangle     */
    size_t   vfirst;                    /* its first v, 1-based             */
} mo_obj_t;
typedef struct {
    mo_v_t      *v;  size_t nv, cv;
    double     (*t)[2]; size_t nt, ct;
    mo_corner_t *c;  size_t nc, cc;
    mo_obj_t    *o;  size_t no, co;
    char       (*mat)[64]; size_t nmat, cmat;
} mo_t;

static int mo_grow(void **p, size_t *cap, size_t need, size_t sz)
{
    void *g;
    size_t nc;

    if (need <= *cap)
        return 1;
    nc = *cap ? *cap * 2 : 256;
    while (nc < need)
        nc *= 2;
    g = realloc(*p, nc * sz);
    if (!g)
        return 0;
    *p = g;
    *cap = nc;
    return 1;
}

static void mo_free(mo_t *m)
{
    free(m->v); free(m->t); free(m->c); free(m->o); free(m->mat);
    memset(m, 0, sizeof *m);
}

/* One OBJ index: 1-based, or negative from the end; 0 when bad. */
static uint32_t mo_index(long i, size_t count)
{
    if (i > 0 && (size_t)i <= count)
        return (uint32_t)i;
    if (i < 0 && (size_t)-i <= count)
        return (uint32_t)(count + 1 + (size_t)i);
    return 0;
}

static int mo_parse(const char *text, size_t n, mo_t *m, char *why, size_t wsz)
{
    size_t at = 0;
    uint32_t mat = 0xffffffffu;
    unsigned lineno = 0;

    while (at < n) {
        char line[1024];
        size_t l = 0;
        const char *p;

        while (at < n && text[at] != '\n') {
            if (l + 1 < sizeof line)
                line[l++] = text[at];
            at++;
        }
        at++;
        lineno++;
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t'))
            l--;
        line[l] = '\0';
        p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (p[0] == 'v' && p[1] == ' ') {
            mo_v_t v;
            int k = sscanf(p + 2, "%f %f %f %f %f %f", &v.p[0], &v.p[1], &v.p[2],
                           &v.rgb[0], &v.rgb[1], &v.rgb[2]);
            if (k < 3) {
                snprintf(why, wsz, "line %u: a vertex without x y z", lineno);
                return 0;
            }
            v.has_rgb = k == 6;
            if (!mo_grow((void **)&m->v, &m->cv, m->nv + 1, sizeof *m->v))
                goto oom;
            m->v[m->nv++] = v;
        } else if (p[0] == 'v' && p[1] == 't' && p[2] == ' ') {
            double uv[2] = { 0, 0 };
            if (sscanf(p + 3, "%lf %lf", &uv[0], &uv[1]) < 1) {
                snprintf(why, wsz, "line %u: a texture coordinate without u", lineno);
                return 0;
            }
            if (!mo_grow((void **)&m->t, &m->ct, m->nt + 1, sizeof *m->t))
                goto oom;
            m->t[m->nt][0] = uv[0];
            m->t[m->nt][1] = uv[1];
            m->nt++;
        } else if (p[0] == 'o' && p[1] == ' ') {
            mo_obj_t *o;
            char *end;
            unsigned long ord = strtoul(p + 2, &end, 10);

            if (!mo_grow((void **)&m->o, &m->co, m->no + 1, sizeof *m->o))
                goto oom;
            o = &m->o[m->no++];
            memset(o, 0, sizeof *o);
            snprintf(o->name, sizeof o->name, "%s", p + 2);
            o->ordinal = (end != p + 2 && *end == '_') ? (unsigned)ord : 0;
            o->first = m->nc;
            o->vfirst = m->nv + 1;
        } else if (!strncmp(p, "usemtl ", 7)) {
            uint32_t k;
            for (k = 0; k < m->nmat; k++)
                if (!strcmp(m->mat[k], p + 7))
                    break;
            if (k == m->nmat) {
                if (!mo_grow((void **)&m->mat, &m->cmat, m->nmat + 1, sizeof *m->mat))
                    goto oom;
                snprintf(m->mat[m->nmat++], 64, "%s", p + 7);
            }
            mat = k;
        } else if (p[0] == 'f' && p[1] == ' ') {
            mo_corner_t poly[64];
            unsigned np = 0, k;
            const char *q = p + 2;

            while (*q) {
                char *end;
                long vi, ti = 0;

                while (*q == ' ' || *q == '\t')
                    q++;
                if (!*q)
                    break;
                vi = strtol(q, &end, 10);
                if (end == q) {
                    snprintf(why, wsz, "line %u: a face this cannot read", lineno);
                    return 0;
                }
                q = end;
                if (*q == '/') {
                    q++;
                    if (*q != '/')
                        ti = strtol(q, &end, 10), q = end;
                    if (*q == '/') {
                        q++;
                        strtol(q, &end, 10);
                        q = end;
                    }
                }
                if (np < 64) {
                    poly[np].v = mo_index(vi, m->nv);
                    poly[np].t = ti ? mo_index(ti, m->nt) : 0;
                    poly[np].mat = mat;
                    if (!poly[np].v) {
                        snprintf(why, wsz, "line %u: a vertex index past the "
                                 "vertices", lineno);
                        return 0;
                    }
                    np++;
                }
                while (*q && *q != ' ' && *q != '\t')
                    q++;
            }
            if (!m->no) {
                snprintf(why, wsz, "line %u: a face before any o line", lineno);
                return 0;
            }
            for (k = 1; k + 1 < np; k++) {
                if (!mo_grow((void **)&m->c, &m->cc, m->nc + 3, sizeof *m->c))
                    goto oom;
                m->c[m->nc++] = poly[0];
                m->c[m->nc++] = poly[k];
                m->c[m->nc++] = poly[k + 1];
                m->o[m->no - 1].count += 3;
            }
        }
    }
    return 1;
oom:
    snprintf(why, wsz, "out of memory");
    return 0;
}

/* The file name of a map_Kd path, as a .wms. */
static void mtl_map_tex(const char *path, char *out, size_t cap)
{
    const char *b = path, *s;
    size_t l;

    for (s = path; *s; s++)
        if (*s == '/' || *s == '\\')
            b = s + 1;
    l = strlen(b);
    for (s = b + l; s > b; s--)
        if (s[-1] == '.') {
            l = (size_t)(s - 1 - b);
            break;
        }
    if (l + 5 > cap)
        l = cap > 5 ? cap - 5 : 0;
    memcpy(out, b, l);
    memcpy(out + l, ".wms", 5);
}

void mtl_maps(const char *mtl, size_t n,
              void (*cb)(void *ctx, const char *tex, const char *path),
              void *ctx)
{
    size_t at = 0;

    while (at < n) {
        char line[1024];
        size_t l = 0;
        const char *p;

        while (at < n && mtl[at] != '\n') {
            if (l + 1 < sizeof line)
                line[l++] = mtl[at];
            at++;
        }
        at++;
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' '))
            l--;
        line[l] = '\0';
        for (p = line; *p == ' ' || *p == '\t'; p++)
            ;
        if (!strncmp(p, "map_Kd ", 7)) {
            char tex[64];
            p += 7;
            /* options (-s 1 1 1 ...) come before the file name */
            while (*p == '-') {
                while (*p && *p != ' ')
                    p++;
                while (*p == ' ')
                    p++;
                while (*p && (*p == '.' || *p == '-' || (*p >= '0' && *p <= '9'))) {
                    while (*p && *p != ' ')
                        p++;
                    while (*p == ' ')
                        p++;
                }
            }
            if (*p) {
                mtl_map_tex(p, tex, sizeof tex);
                cb(ctx, tex, p);
            }
        }
    }
}

/* A material's texture: its map_Kd's file, else its own name. */
static void mtl_tex_for(const char *mtl, size_t n, const char *mat, char *out,
                        size_t cap)
{
    size_t at = 0;
    int in = 0;

    snprintf(out, cap, "%s.wms", mat);
    while (at < n) {
        char line[1024];
        size_t l = 0;
        const char *p;

        while (at < n && mtl[at] != '\n') {
            if (l + 1 < sizeof line)
                line[l++] = mtl[at];
            at++;
        }
        at++;
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' '))
            l--;
        line[l] = '\0';
        for (p = line; *p == ' ' || *p == '\t'; p++)
            ;
        if (!strncmp(p, "newmtl ", 7))
            in = !strcmp(p + 7, mat);
        else if (in && !strncmp(p, "map_Kd ", 7)) {
            const char *q = strrchr(p, ' ');
            mtl_map_tex(q ? q + 1 : p + 7, out, cap);
            return;
        }
    }
}

static int _stricmp_(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        int y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y)
            return x - y;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

typedef struct { uint32_t key[3], idx; int used; } mo_slot_t;

/* A corner's s and t, for a texture of that scale. */
static void mo_st(const mo_t *m, const mo_corner_t *c, const double sc[2],
                  float st[2])
{
    double u = 0, v = 0;

    if (c->t) {
        u = m->t[c->t - 1][0];
        v = m->t[c->t - 1][1];
    }
    st[0] = (float)(u * sc[0]);
    st[1] = (float)((1.0 - v) * sc[1]);
}

/* qsort has no context: the OBJ whose corners are being ordered. */
static const mo_t *s_mo_sort_m;
static size_t s_mo_sort_first;

static int mo_corner_cmp(const void *a, const void *b)
{
    const mo_corner_t *x = &s_mo_sort_m->c[s_mo_sort_first + *(const uint32_t *)a];
    const mo_corner_t *y = &s_mo_sort_m->c[s_mo_sort_first + *(const uint32_t *)b];

    if (x->v != y->v)
        return x->v < y->v ? -1 : 1;
    if (x->t != y->t)
        return x->t < y->t ? -1 : 1;
    if (x->mat != y->mat)
        return x->mat < y->mat ? -1 : 1;
    return 0;
}

/* One model rebuilt from OBJ object k. */
static int mif_rebuild(const uint8_t *f, const mif_obj_t *o, const mo_t *m,
                       const mo_obj_t *src, const char *mtl, size_t mtl_n,
                       mif_dims_fn dims, void *ctx, abuf_t *out,
                       char *why, size_t wsz)
{
    char (*tex)[40] = NULL;
    uint32_t ntex = 0, *mat_tex = NULL, nv = 0, i;
    size_t cap = 1, nf = src->count / 3;
    mo_slot_t *slot = NULL;
    uint32_t *vsrc = NULL;              /* out vertex -> its corner         */
    uint32_t *cidx = NULL, *remap = NULL, *tex_own = NULL;
    uint8_t *vb = NULL, *fb = NULL, head[MIF_HEAD], *tb = NULL;
    double (*sc)[2] = NULL;
    int ok = 0;

    if (!nf) {
        snprintf(why, wsz, "%s has no faces", src->name);
        return 0;
    }
    while (cap < src->count * 2)
        cap *= 2;
    mat_tex = (uint32_t *)calloc(m->nmat + 1, sizeof *mat_tex);
    tex = (char (*)[40])calloc(m->nmat + 1, sizeof *tex);
    sc = (double (*)[2])calloc(m->nmat + 1, sizeof *sc);
    tex_own = (uint32_t *)calloc(m->nmat + 1, sizeof *tex_own);
    slot = (mo_slot_t *)calloc(cap, sizeof *slot);
    vsrc = (uint32_t *)malloc(src->count * sizeof *vsrc);
    cidx = (uint32_t *)malloc(src->count * sizeof *cidx);
    remap = (uint32_t *)malloc(src->count * sizeof *remap);
    fb = (uint8_t *)calloc(nf, MIF_FACE);
    if (!mat_tex || !tex || !sc || !tex_own || !slot || !vsrc || !cidx ||
        !remap || !fb) {
        snprintf(why, wsz, "out of memory");
        goto out;
    }
    /* The textures, in the order the faces first use them. */
    for (i = 0; i <= m->nmat; i++)
        mat_tex[i] = 0xffffffffu;
    for (i = 0; i < src->count; i++) {
        uint32_t mt = m->c[src->first + i].mat, mi = mt < m->nmat ? mt : (uint32_t)m->nmat;
        char name[64];
        uint32_t k;

        if (mat_tex[mi] != 0xffffffffu)
            continue;
        if (mt < m->nmat)
            mtl_tex_for(mtl, mtl_n, m->mat[mt], name, sizeof name);
        else if (o->nt)
            mif_texname(f, o, 0, name, sizeof name);
        else
            snprintf(name, sizeof name, "white.wms");
        if (strlen(name) >= 32) {
            snprintf(why, wsz, "texture name %s is longer than 31", name);
            goto out;
        }
        /* An original texture keeps its own spelling. */
        for (k = 0; k < o->nt; k++) {
            char own[40];
            mif_texname(f, o, k, own, sizeof own);
            if (!_stricmp_(own, name)) {
                memcpy(name, own, strlen(own) + 1);
                break;
            }
        }
        {
            uint32_t own_k = k;
            for (k = 0; k < ntex; k++)
                if (!strcmp(tex[k], name))
                    break;
            if (k == ntex)
                tex_own[ntex] = own_k < o->nt ? own_k : 0xffffffffu;
        }
        if (k == ntex) {
            memcpy(tex[ntex], name, strlen(name) + 1);
            mif_scale(dims, ctx, name, &sc[ntex][0], &sc[ntex][1]);
            ntex++;
        }
        mat_tex[mi] = k;
    }
    /* Vertices: one per position, s and t. */
    for (i = 0; i < src->count; i++) {
        const mo_corner_t *c = &m->c[src->first + i];
        uint32_t t = mat_tex[c->mat < m->nmat ? c->mat : (uint32_t)m->nmat];
        float st[2];
        uint32_t key[3];
        size_t h;

        /* To a thousandth of a texel: one vertex two textures share comes
         * back from each a hair apart. */
        mo_st(m, c, sc[t], st);
        key[0] = c->v;
        key[1] = (uint32_t)(int32_t)lround((double)st[0] * 1024.0);
        key[2] = (uint32_t)(int32_t)lround((double)st[1] * 1024.0);
        h = ((size_t)key[0] * 2654435761u ^ (size_t)key[1] * 40503u ^
             (size_t)key[2] * 97u) & (cap - 1);

        while (slot[h].used && memcmp(slot[h].key, key, sizeof key))
            h = (h + 1) & (cap - 1);
        if (!slot[h].used) {
            slot[h].used = 1;
            memcpy(slot[h].key, key, sizeof key);
            slot[h].idx = nv;
            vsrc[nv++] = (uint32_t)i;
        }
        cidx[i] = slot[h].idx;
    }
    /* In the OBJ's vertex order, so a model saved unchanged keeps its own. */
    s_mo_sort_m = m;
    s_mo_sort_first = src->first;
    qsort(vsrc, nv, sizeof *vsrc, mo_corner_cmp);
    for (i = 0; i < nv; i++)
        remap[cidx[vsrc[i]]] = i;
    for (i = 0; i < src->count; i++) {
        const mo_corner_t *c = &m->c[src->first + i];
        uint32_t t = mat_tex[c->mat < m->nmat ? c->mat : (uint32_t)m->nmat];
        uint8_t *fc = fb + (size_t)(i / 3) * MIF_FACE;
        /* back to the game's winding: a c b */
        static const unsigned at3[3] = { 4, 12, 8 };

        wr32(fc + at3[i % 3], remap[cidx[i]] * 7);
        wr32(fc + 16, t);
        wr32(fc + 20, t);
        if (i / 3 < o->nf)
            memcpy(fc, f + o->face + (size_t)(i / 3) * MIF_FACE, 4);
    }
    vb = (uint8_t *)calloc(nv, MIF_VERT);
    if (!vb) {
        snprintf(why, wsz, "out of memory");
        goto out;
    }
    for (i = 0; i < nv; i++) {
        const mo_corner_t *c = &m->c[src->first + vsrc[i]];
        const mo_v_t *v = &m->v[c->v - 1];
        uint32_t t = mat_tex[c->mat < m->nmat ? c->mat : (uint32_t)m->nmat];
        float st[2];
        uint8_t *d = vb + (size_t)i * MIF_VERT;
        float pos[3] = { v->p[0], v->p[1], -v->p[2] };
        uint32_t argb = 0xff808080u, best = 0, j;
        double bd = -1;

        mo_st(m, c, sc[t], st);
        /* The model's own vertex of the same number lends its colour (and
         * alpha), unless the OBJ has one; past its count, the nearest. */
        if (c->v >= src->vfirst && c->v - src->vfirst < o->nv) {
            best = (uint32_t)(c->v - src->vfirst);
            bd = 0;
        }
        for (j = 0; j < o->nv && bd != 0; j++) {
            const uint8_t *ov = f + o->vtx + (size_t)j * MIF_VERT;
            double dx = rdf(ov + 4) - pos[0], dy = rdf(ov + 8) - pos[1],
                   dz = rdf(ov + 12) - pos[2], dd = dx * dx + dy * dy + dz * dz;
            if (bd < 0 || dd < bd) {
                bd = dd;
                best = j;
            }
        }
        if (o->nv)
            argb = rd32(f + o->vtx + (size_t)best * MIF_VERT + 24);
        if (v->has_rgb) {
            uint32_t r = (uint32_t)(v->rgb[0] * 255.0f + 0.5f),
                     g = (uint32_t)(v->rgb[1] * 255.0f + 0.5f),
                     b = (uint32_t)(v->rgb[2] * 255.0f + 0.5f);
            argb = (argb & 0xff000000u) | (r > 255 ? 255 : r) << 16 |
                   (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
        }
        if (i < o->nv)
            memcpy(d, f + o->vtx + (size_t)i * MIF_VERT, 4);
        wrf(d + 4, pos[0]);
        wrf(d + 8, pos[1]);
        wrf(d + 12, pos[2]);
        wrf(d + 16, st[0]);
        wrf(d + 20, st[1]);
        wr32(d + 24, argb);
    }
    tb = (uint8_t *)calloc(ntex ? ntex : 1, MIF_TEXNAME);
    if (!tb) {
        snprintf(why, wsz, "out of memory");
        goto out;
    }
    for (i = 0; i < ntex; i++)
        if (tex_own[i] != 0xffffffffu)  /* as it was, bytes after it too */
            memcpy(tb + (size_t)i * MIF_TEXNAME,
                   f + o->tex + (size_t)tex_own[i] * MIF_TEXNAME, MIF_TEXNAME);
        else
            memcpy(tb + (size_t)i * MIF_TEXNAME, tex[i], strlen(tex[i]));
    memcpy(head, f + o->at, MIF_HEAD);
    wr32(head + 60, (nv - 1) * 7);
    wr32(head + 80, (uint32_t)nf);
    wr32(head + 88, ntex);
    {
        size_t tail_n = o->end - o->tail;
        size_t total = MIF_HEAD + (size_t)nv * MIF_VERT + 4 + nf * MIF_FACE +
                       (size_t)ntex * MIF_TEXNAME + tail_n;
        uint8_t tail[16 + 4];

        wr32(head + 4, (uint32_t)(total - 8));
        abuf_put(out, head, MIF_HEAD);
        abuf_put(out, vb, (size_t)nv * MIF_VERT);
        abuf_put(out, f + o->word, 4);
        abuf_put(out, fb, nf * MIF_FACE);
        abuf_put(out, tb, (size_t)ntex * MIF_TEXNAME);
        int inside = 1;

        /* Where every vertex is where it was, nothing has moved. */
        if (nv == o->nv) {
            int same = 1;
            for (i = 0; i < nv && same; i++)
                same = !memcmp(vb + (size_t)i * MIF_VERT + 4,
                               f + o->vtx + (size_t)i * MIF_VERT + 4, 12);
            if (same && tail_n == 20)
                inside = 2;
        }
        if (inside == 1 && tail_n == 20 && rd32(f + o->tail) == 1) {
            float r = rdf(f + o->tail + 16);
            unsigned k;
            for (i = 0; i < nv && inside; i++) {
                float d2 = 0;
                for (k = 0; k < 3; k++) {
                    float x = rdf(vb + (size_t)i * MIF_VERT + 4 + 4 * k) -
                              rdf(f + o->tail + 4 + 4 * k);
                    d2 += x * x;
                }
                inside = d2 <= r * r * 1.0001f;
            }
        }
        /* One bounding sphere: made again when the shape leaves it. */
        if (tail_n == 20 && rd32(f + o->tail) == 1 && !inside) {
            float lo[3], hi[3], cen[3], r2 = 0;
            unsigned k;
            for (k = 0; k < 3; k++)
                lo[k] = hi[k] = rdf(vb + 4 + 4 * k);
            for (i = 0; i < nv; i++)
                for (k = 0; k < 3; k++) {
                    float x = rdf(vb + (size_t)i * MIF_VERT + 4 + 4 * k);
                    if (x < lo[k]) lo[k] = x;
                    if (x > hi[k]) hi[k] = x;
                }
            for (k = 0; k < 3; k++)
                cen[k] = (lo[k] + hi[k]) * 0.5f;
            for (i = 0; i < nv; i++) {
                float d2 = 0;
                for (k = 0; k < 3; k++) {
                    float x = rdf(vb + (size_t)i * MIF_VERT + 4 + 4 * k) - cen[k];
                    d2 += x * x;
                }
                if (d2 > r2)
                    r2 = d2;
            }
            wr32(tail, 1);
            for (k = 0; k < 3; k++)
                wrf(tail + 4 + 4 * k, cen[k]);
            wrf(tail + 16, sqrtf(r2));
            abuf_put(out, tail, 20);
        } else {
            abuf_put(out, f + o->tail, tail_n);
        }
    }
    ok = !out->oom;
out:
    free(mat_tex); free(tex); free(sc); free(slot); free(vsrc);
    free(cidx); free(remap); free(tex_own);
    free(vb); free(fb); free(tb);
    return ok;
}

/* The ground from OBJ object 00_ground: its faces and vertices stay the
 * same in number (the sections' face lists and the grids after the
 * vertices count them), so it is rebuilt in place: each face's vertices
 * and texture, each vertex's position, s, t and colour, and the boxes of
 * the sections whose vertices moved. */
static int ter_rebuild(const uint8_t *f, const mif_ter_t *t, const mo_t *m,
                       const mo_obj_t *src, const char *mtl, size_t mtl_n,
                       mif_dims_fn dims, void *ctx, abuf_t *out,
                       char *why, size_t wsz)
{
    size_t len = t->end - t->at, off = t->d - t->at;
    uint8_t *g = (uint8_t *)malloc(len), *moved = NULL;
    uint32_t *mat_tex = NULL, ntex = t->ntex, i;
    double (*sc)[2] = NULL;
    int ok = 0;

    if (!g) {
        snprintf(why, wsz, "out of memory");
        return 0;
    }
    memcpy(g, f + t->at, len);
    if (src->count != (size_t)t->nf * 3) {
        snprintf(why, wsz, "the ground has %u faces and the OBJ's 00_ground "
                 "%u: its faces can be moved, retextured and recoloured, "
                 "not added or removed", t->nf, (unsigned)(src->count / 3));
        goto out;
    }
    mat_tex = (uint32_t *)calloc(m->nmat + 1, sizeof *mat_tex);
    sc = (double (*)[2])calloc(TER_NAMES, sizeof *sc);
    moved = (uint8_t *)calloc(t->nv, 1);
    if (!mat_tex || !sc || !moved) {
        snprintf(why, wsz, "out of memory");
        goto out;
    }
    for (i = 0; i <= m->nmat; i++)
        mat_tex[i] = 0xffffffffu;
    for (i = 0; i < src->count; i++) {
        const mo_corner_t *c = &m->c[src->first + i];
        if (c->v < src->vfirst || c->v - src->vfirst >= t->nv) {
            snprintf(why, wsz, "00_ground uses a vertex past its own %u: its "
                     "vertices can be moved, not added or removed", t->nv);
            goto out;
        }
    }
    /* Each material's texture: a name the ground has, or a new one. */
    for (i = 0; i < src->count; i++) {
        uint32_t mt = m->c[src->first + i].mat, mi = mt < m->nmat ? mt : (uint32_t)m->nmat, k;
        char name[64];

        if (mat_tex[mi] != 0xffffffffu)
            continue;
        if (mt >= m->nmat) {
            mat_tex[mi] = rd32(f + t->face + (size_t)(i / 3) * TER_FACE + 20);
            continue;
        }
        mtl_tex_for(mtl, mtl_n, m->mat[mt], name, sizeof name);
        for (k = 0; k < ntex; k++) {
            char own[40];
            size_t j;
            for (j = 0; j < 31 && g[off + 0x38 + (size_t)k * 32 + j]; j++)
                own[j] = (char)g[off + 0x38 + (size_t)k * 32 + j];
            own[j] = '\0';
            if (!_stricmp_(own, name))
                break;
        }
        if (k == ntex) {
            if (ntex == TER_NAMES || strlen(name) > 31) {
                snprintf(why, wsz, "texture %s: the ground has room for %u "
                         "names of up to 31 letters", name, TER_NAMES);
                goto out;
            }
            memset(g + off + 0x38 + (size_t)ntex * 32, 0, 32);
            memcpy(g + off + 0x38 + (size_t)ntex * 32, name, strlen(name));
            ntex++;
        }
        mat_tex[mi] = k;
    }
    wr32(g + off + 12, ntex);
    for (i = 0; i < ntex; i++) {
        char nm[40];
        size_t j;
        for (j = 0; j < 31 && g[off + 0x38 + i * 32 + j]; j++)
            nm[j] = (char)g[off + 0x38 + i * 32 + j];
        nm[j] = '\0';
        mif_scale(dims, ctx, nm, &sc[i][0], &sc[i][1]);
    }
    for (i = 0; i < src->count; i++) {
        const mo_corner_t *c = &m->c[src->first + i];
        const mo_v_t *v = &m->v[c->v - 1];
        uint32_t vi = (uint32_t)(c->v - src->vfirst);
        uint32_t tx = mat_tex[c->mat < m->nmat ? c->mat : (uint32_t)m->nmat];
        uint8_t *fc = g + (t->face - t->at) + (size_t)(i / 3) * TER_FACE;
        uint8_t *d = g + (t->vtx - t->at) + (size_t)vi * TER_VERT;
        static const unsigned at3[3] = { 8, 16, 12 };   /* a c b -> a b c */
        float pos[3] = { v->p[0], v->p[1], -v->p[2] }, st[2];

        wr32(fc + at3[i % 3], vi);
        wr32(fc + 20, tx);
        if (memcmp(d, pos, 12)) {
            moved[vi] = 1;
            wrf(d, pos[0]);
            wrf(d + 4, pos[1]);
            wrf(d + 8, pos[2]);
        }
        mo_st(m, c, sc[tx < TER_NAMES ? tx : 0], st);
        if (fabsf(st[0] - rdf(d + 12)) > 1e-3f)
            wrf(d + 12, st[0]);
        if (fabsf(st[1] - rdf(d + 16)) > 1e-3f)
            wrf(d + 16, st[1]);
        if (v->has_rgb) {
            uint32_t argb = rd32(d + 20);
            uint32_t r = (uint32_t)(v->rgb[0] * 255.0f + 0.5f),
                     gg = (uint32_t)(v->rgb[1] * 255.0f + 0.5f),
                     b = (uint32_t)(v->rgb[2] * 255.0f + 0.5f);
            wr32(d + 20, (argb & 0xff000000u) | (r > 255 ? 255 : r) << 16 |
                         (gg > 255 ? 255 : gg) << 8 | (b > 255 ? 255 : b));
        }
    }
    /* A section whose vertices moved: its box made again around them. */
    {
        size_t lp = t->lists - t->at;
        for (i = 0; i < t->nsect; i++) {
            uint8_t *sec = g + (t->sect - t->at) + (size_t)i * TER_SECT;
            uint32_t cnt = rd32(sec + 0x64) + 1, j, k, any = 0;
            float lo[3] = { 0, 0, 0 }, hi[3] = { 0, 0, 0 };
            int first = 1;

            for (j = 0; j < cnt; j++) {
                uint32_t fi = rd32(g + lp + 4 * (size_t)j);
                const uint8_t *fc;
                if (fi >= t->nf)
                    continue;
                fc = g + (t->face - t->at) + (size_t)fi * TER_FACE;
                for (k = 0; k < 3; k++)
                    any |= moved[rd32(fc + 8 + 4 * k)];
            }
            if (any)
                for (j = 0; j < cnt; j++) {
                    uint32_t fi = rd32(g + lp + 4 * (size_t)j), c;
                    const uint8_t *fc;
                    if (fi >= t->nf)
                        continue;
                    fc = g + (t->face - t->at) + (size_t)fi * TER_FACE;
                    for (k = 0; k < 3; k++) {
                        const uint8_t *v = g + (t->vtx - t->at) +
                                           (size_t)rd32(fc + 8 + 4 * k) * TER_VERT;
                        for (c = 0; c < 3; c++) {
                            float x = rdf(v + 4 * c);
                            if (first || x < lo[c]) lo[c] = x;
                            if (first || x > hi[c]) hi[c] = x;
                        }
                        first = 0;
                    }
                }
            if (any && !first)
                for (k = 0; k < 8; k++) {
                    wrf(sec + 4 + 12 * k, k & 4 ? hi[0] : lo[0]);
                    wrf(sec + 8 + 12 * k, k & 2 ? hi[1] : lo[1]);
                    wrf(sec + 12 + 12 * k, k & 1 ? hi[2] : lo[2]);
                }
            lp += 4 * (size_t)cnt;
        }
    }
    abuf_put(out, g, len);
    ok = !out->oom;
out:
    free(g);
    free(mat_tex);
    free(sc);
    free(moved);
    return ok;
}

int mif_from_obj(const uint8_t *f, size_t n, const char *obj, size_t obj_n,
                 const char *mtl, size_t mtl_n, mif_dims_fn dims, void *ctx,
                 abuf_t *out, char *why, size_t why_sz)
{
    mo_t m;
    size_t at = 0, next, k;
    unsigned ordinal = 0, used = 0;
    int ok = 0;

    memset(&m, 0, sizeof m);
    why[0] = '\0';
    if (!mo_parse(obj, obj_n, &m, why, why_sz))
        goto out;
    for (; (next = mif_next(f, n, at)) != 0; at = next) {
        mif_obj_t o;
        const mo_obj_t *src = NULL;

        if (rd32(f + at) == MIF_MODEL) {
            ordinal++;
            for (k = 0; k < m.no; k++)
                if (m.o[k].ordinal == ordinal)
                    src = &m.o[k];
        } else if (rd32(f + at) == 0xccc9u) {
            mif_ter_t t;
            for (k = 0; k < m.no; k++)
                if (m.o[k].ordinal == 0 && !strncmp(m.o[k].name, "00_ground", 9))
                    src = &m.o[k];
            if (src && mif_ter(f, n, at, &t)) {
                if (!ter_rebuild(f, &t, &m, src, mtl, mtl_n, dims, ctx, out,
                                 why, why_sz))
                    goto out;
                used++;
                continue;
            }
            src = NULL;
        }
        if (src && mif_obj(f, n, at, &o)) {
            if (!mif_rebuild(f, &o, &m, src, mtl, mtl_n, dims, ctx, out, why,
                             why_sz))
                goto out;
            used++;
        } else {
            abuf_put(out, f + at, next - at);
        }
    }
    if (at != n)
        abuf_put(out, f + at, n - at);
    if (!used) {
        snprintf(why, why_sz, "no o NN_ line names one of its models");
        goto out;
    }
    ok = !out->oom;
out:
    mo_free(&m);
    return ok;
}

void wms_new_dims(uint32_t pw, uint32_t ph, uint32_t *w, uint32_t *h)
{
    uint32_t a = 1, b = 1;

    while (a * 2 <= pw && a < 256)
        a *= 2;
    while (b * 2 <= ph && b < 256)
        b *= 2;
    while (a > b * 8)
        b *= 2;
    while (b > a * 8)
        a *= 2;
    *w = a;
    *h = b;
}

int wms_blank(uint32_t w, uint32_t h, abuf_t *out)
{
    uint8_t head[40];
    tex_info_t t;
    uint32_t m = w > h ? w : h, lw = 0, l, aspect;
    size_t bytes = 0;

    if (!w || !h || w > 256 || h > 256 || (w & (w - 1)) || (h & (h - 1)) ||
        w > h * 8 || h > w * 8)
        return 0;
    while ((256u >> lw) > m)
        lw++;
    for (aspect = 3, l = w; l > h; l /= 2)
        aspect--;
    for (l = h; l > w; l /= 2)
        aspect++;
    memset(&t, 0, sizeof t);
    t.lod_large = lw;
    t.lod_small = lw + 3 > 8 ? 8 : lw + 3;
    t.aspect = aspect;
    t.fmt = TEX_ARGB_4444;
    t.bpp = 2;
    t.levels = t.lod_small - t.lod_large + 1;
    for (l = 0; l < t.levels; l++) {
        uint32_t a, b;
        tex_level_dims(&t, l, &a, &b);
        bytes += (size_t)a * b * 2;
    }
    memset(head, 0, sizeof head);
    wr32(head, 0x8005);
    wr32(head + 8, 2);
    wr32(head + 0x10, w);
    wr32(head + 0x14, h);
    wr32(head + 0x18, t.lod_small);
    wr32(head + 0x1c, t.lod_large);
    wr32(head + 0x20, aspect);
    wr32(head + 0x24, TEX_ARGB_4444);
    abuf_put(out, head, sizeof head);
    while (bytes && !out->oom) {
        static const uint8_t zero[256] = { 0 };
        size_t k = bytes < sizeof zero ? bytes : sizeof zero;
        abuf_put(out, zero, k);
        bytes -= k;
    }
    return !out->oom;
}

/* ---- material classes --------------------------------------------------- */
static const char *const k_mat_names[MAT_COUNT] = {
    "none", "water", "waterfall", "grass", "sand", "rock", "emissive"
};

const char *tex_material_name(int cls)
{
    return cls >= 0 && cls < MAT_COUNT ? k_mat_names[cls] : "none";
}

int tex_material_parse(const char *word)
{
    int i;

    for (i = 0; i < MAT_COUNT; i++) {
        const char *a = word, *b = k_mat_names[i];
        while (*a && *b && (*a | 0x20) == *b)
            a++, b++;
        if (!*b && (!*a || *a == ' ' || *a == '\t' || *a == '\r' || *a == '#'))
            return i;
    }
    return -1;
}

/* Hue in degrees, saturation and value, all of one RGB. */
static void rgb_hsv(float r, float g, float b, float *h, float *s, float *v)
{
    float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    float d = mx - mn;

    *v = mx;
    *s = mx > 0.0f ? d / mx : 0.0f;
    if (d <= 0.0f)
        *h = 0.0f;
    else if (mx == r)
        *h = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
    else if (mx == g)
        *h = 60.0f * ((b - r) / d + 2.0f);
    else
        *h = 60.0f * ((r - g) / d + 4.0f);
}

int tex_material_class(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    double hx = 0, hy = 0, sat = 0, val = 0, cut = 0, gx = 0, gy = 0;
    double n = (double)w * h, wsum = 0;
    float hue, s, v;
    uint32_t x, y;

    if (!rgba || w < 4 || h < 4)
        return MAT_NONE;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            const uint8_t *p = rgba + ((size_t)y * w + x) * 4;
            float ph, ps, pv;
            double l = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];

            if (p[3] < 128)
                cut += 1.0;
            rgb_hsv(p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, &ph, &ps, &pv);
            /* The mean hue as an angle, weighted by how coloured it is. */
            hx += cos(ph * 3.14159265 / 180.0) * ps;
            hy += sin(ph * 3.14159265 / 180.0) * ps;
            wsum += ps;
            sat += ps;
            val += pv;
            if (x + 1 < w) {
                const uint8_t *q = p + 4;
                gx += fabs(0.299 * q[0] + 0.587 * q[1] + 0.114 * q[2] - l);
            }
            if (y + 1 < h) {
                const uint8_t *q = p + (size_t)w * 4;
                gy += fabs(0.299 * q[0] + 0.587 * q[1] + 0.114 * q[2] - l);
            }
        }
    if (cut / n > 0.08)
        return MAT_NONE;                /* a cut-out: leaves, a fence, a sign */
    s = (float)(sat / n);
    v = (float)(val / n);
    hue = wsum > 0 ? (float)(atan2(hy, hx) * 180.0 / 3.14159265) : 0.0f;
    if (hue < 0.0f)
        hue += 360.0f;
    {
        double rough = (gx / (n - h) + gy / (n - w)) / 510.0;
        double streak = gx / (gy + 1.0);

        /* Falling water: pale, blue or white, its detail running down. */
        if (v > 0.55f && s < 0.5f && streak > 1.7 &&
            (s < 0.18f || (hue > 165.0f && hue < 255.0f)))
            return MAT_WATERFALL;
        if (s > 0.22f && hue > 165.0f && hue < 255.0f && v > 0.18f)
            return MAT_WATER;
        if (s > 0.2f && hue > 65.0f && hue < 165.0f)
            return MAT_GRASS;
        if (s > 0.12f && s < 0.62f && hue > 22.0f && hue < 62.0f && v > 0.5f)
            return MAT_SAND;
        if (rough > 0.025 && v > 0.12f && v < 0.78f &&
            (s < 0.24f || (hue > 8.0f && hue < 50.0f && v < 0.5f)))
            return MAT_ROCK;
    }
    return MAT_NONE;
}

/* The share of a texture's pixels that are cut out (alpha below half). */
static double cutout_share(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    size_t i, count = (size_t)w * h, cut = 0;

    for (i = 0; i < count; i++)
        cut += rgba[i * 4 + 3] < 128;
    return count ? (double)cut / (double)count : 0.0;
}

/* How rough a texture is: the mean step in brightness to the next pixel
 * right and down, 0..1. */
static double roughness(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    double sum = 0;
    uint32_t x, y;

    if (w < 2 || h < 2)
        return 0.0;
    for (y = 0; y + 1 < h; y++)
        for (x = 0; x + 1 < w; x++) {
            const uint8_t *p = rgba + ((size_t)y * w + x) * 4;
            const uint8_t *r = p + 4, *d = p + (size_t)w * 4;
            double l = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
            sum += fabs(0.299 * r[0] + 0.587 * r[1] + 0.114 * r[2] - l) +
                   fabs(0.299 * d[0] + 0.587 * d[1] + 0.114 * d[2] - l);
        }
    return sum / ((double)(w - 1) * (h - 1) * 510.0);
}

int tex_terrain_class(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    double grass = 0, sand = 0, n = 0;
    size_t i, count = (size_t)w * h;

    for (i = 0; i < count; i++) {
        const uint8_t *p = rgba + i * 4;
        float hue, s, v;

        if (p[3] < 128)
            continue;
        rgb_hsv(p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, &hue, &s, &v);
        n += 1.0;
        if (s > 0.15f && hue > 60.0f && hue < 170.0f && v > 0.08f)
            grass += 1.0;
        else if (s > 0.12f && s < 0.65f && hue > 20.0f && hue < 60.0f &&
                 v > 0.45f)
            sand += 1.0;
    }
    if (n <= 0)
        return MAT_NONE;
    if (grass / n >= 0.25)
        return MAT_GRASS;
    if (sand / n >= 0.5)
        return MAT_SAND;
    return MAT_ROCK;
}

/* Hydro's groups that are never the ground: buildings and their walls,
 * vehicles, signs, effects, the sky, and the vines, palms and bushes the
 * game already draws. */
static const char *const k_hydro_made[] = {
    "BLDG", "BUIL", "SKY_", "EXP1", "SIGN", "CHUR", "BOAT", "FIRE", "BRID",
    "CRUI", "JUNK", "SUBW", "SAIL", "RAIL", "MIG_", "BATT", "B29_", "SUB_",
    "STAT", "PALA", "NEWY", "GNDL", "FARM", "F86_", "CARO", "TECO", "SUBN",
    "PTBO", "INST", "TORC", "TILE", "PLAN", "LITE", "CANO", "SNKE", "OILT",
    "BLIM", "TENT", "TEMP", "SHIP", "SEWE", "PILI", "MARI", "MARB", "LANT",
    "HUTA", "HUTW", "HUTP", "HUTS", "HELI", "HANG", "CRNE", "BALL", "STUC",
    "STLI", "SLCO", "SHIN", "REFI", "PLMF", "PLMT", "PAGO", "OILD", "NEON",
    "MEDU", "LGLW", "LAVA", "KITE", "JUCR", "FINI", "DOCK", "CRWD", "COIN",
    "TREE", "BUSH", "VINE", "VINH", "CONC", "ROOF", "CARR", "WOOD", "WAGO",
    "TUBE", "TRUC", "TOWR", "PIPE", "PICT", "PAIN", "MONO", "HOTE", "FLAG",
    "DAM_", "COPH", "COPC", "COPB", "BUDD", "BANN", "STAR", "P0WB", "MTRB",
    "MTLR", "HAPI", "HALL", "GALL", "FWHL", "FISH", "DAUP", "CYCL", "CRAT",
    "CLTO", "CHAS", "CATW", "CARV", "CART", "BEAR", "ARMS", "ANTE", "SPHX",
    "CHAN", "CHAI", "CEIL", "CARP", "CABL", "DOOR", "FLOO", "LTHS", "LIGH",
    "LASR", "IGLO", "POST", "ROAD", "RING", "RBOW", "TRAN", "VALV", "WHAL",
    "ORCA", "DOLP", "PENG", "BIRD", "HORS", "CROC", "DRAG", "SPID", "SKUL",
    "MONK", "GEMS", "GLOW", "SMOK", "SPOT", "SNOW", "ICE_", "ICEB",
};

int hydro_material_class(const char *name, const uint8_t *rgba, uint32_t w,
                         uint32_t h)
{
    static const char *const water[] = { "WAT1", "WATR", "WATA" };
    char g[5];
    size_t i;

    if (strlen(name) < 8)
        return -1;
    memcpy(g, name + 3, 4);
    g[4] = '\0';
    for (i = 0; i < sizeof water / sizeof water[0]; i++)
        if (!strcmp(g, water[i]))
            /* WATR_W2n are the waterfalls' sheets (W20 the middle, W21
             * and W22 its faded edges); the other WATR_Wnn are spray, mist
             * puffs (W03) and droplets (W04), and belong to nothing. */
            return strcmp(g, "WATR") || name[8] != 'W' ? MAT_WATER
                 : name[9] == '2'                     ? MAT_WATERFALL
                                                      : MAT_NONE;
    /* Venice's house walls: WA and their colour (WABR, WAGR, WAWH...);
     * WALL, the stone walls and cliff faces, is the ground's. */
    if (g[0] == 'W' && g[1] == 'A' && strcmp(g, "WALL"))
        return MAT_NONE;
    for (i = 0; i < sizeof k_hydro_made / sizeof k_hydro_made[0]; i++)
        if (!strcmp(g, k_hydro_made[i]))
            return MAT_NONE;
    if (!rgba)
        return -1;
    /* A cut-out is a vine, a palm or a fence the game already draws. */
    if (cutout_share(rgba, w, h) > 0.02)
        return MAT_NONE;
    if (!strcmp(g, "GRAS") || !strcmp(g, "JUNG"))
        return MAT_GRASS;
    if (!strcmp(g, "SAND") || !strcmp(g, "DESA"))
        return MAT_SAND;
    /* Everything else natural enough to be the ground: grass by any real
     * share of green, sand, else rock where it is rough, as a cliff is. */
    {
        int t = tex_terrain_class(rgba, w, h);
        if (t == MAT_ROCK && roughness(rgba, w, h) < 0.03)
            return MAT_NONE;            /* smooth and grey: made, not rock */
        return t;
    }
}
