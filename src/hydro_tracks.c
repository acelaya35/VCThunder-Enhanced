/* hydro_tracks.c -- [graphics] bonus_tracks: Catacomb and Castle Von Dandy.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The console releases' two extra tracks, from the player's own PC
 * Hydro.fsd: tex_mods.c puts their objects into the HT.R2 the game reads,
 * and this file gives them places in the game.
 *
 * The arcade's track table (_Tracks_Info, 13 of 0x10c bytes) already has
 * one for the castle: 12, "LOOP3", whose objects are named HMT... as the
 * PC's are. Catacomb, whose objects are named with D, takes 9, the test
 * track nobody races: its name, its group, its world (HDTXTR1TRH0), its
 * loading picture and its letter, which names its water and sky. Its
 * sound bank, which the test track has none of, is the Nile's for now.
 *
 * The track select's items each hold a track and, for one of them, a
 * secret one (Lake Powell's Hydro Speedway), which the game's own
 * _wpr_select_SetSelection selects by its id. The two new tracks are made
 * the secret ones of two more items, and the wheel's travel is cut into
 * the available items in their wheel order and then a BONUS row, Hydro
 * Speedway, Catacomb, Castle Von Dandy, as hydro_boats.c does the boats
 * (menu_wheel.c steps the keys and D-pad through them, going round). The
 * items in the columns always draw their own track (their loop's read of
 * an item's highlight and variant, 0x18b929, comes here).
 *
 * The arcade has no pictures of the new tracks, so the row and the
 * preview are the PC's own, read from the player's Hydro.fsd as the game
 * runs (TIT_*.EGF the names, PIC_*.EGF the pictures) and laid over the
 * picture by the renderer (vglPictureImage, in the visible raster's
 * pixels: the select screen's 512 columns sit at widescreen's origin in
 * it): the three names along the foot, under the countdown (hydro_boats.c makes it smaller, as on the
 * boat select), the chosen one bright, and its picture over the preview.
 *
 * Writes game memory and code, and only for Hydro with bonus_tracks=always
 * and the PC's objects in place.
 */
#include "vcthunder.h"
#include "game.h"
#include "pc_fsd.h"
#include "glide_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEL_ACTIVE      0x005BDE74u
#define SEL_STAGE       0x005BC9B0u     /* 0, 1: the tracks                 */
#define SEL_ENABLE      0x005BD7D8u
#define TRACK_ITEMS     0x005BD8BCu
#define TRACK_STRIDE    0x4Cu
#define TRACK_COUNT     10u
#define TRACK_CUR       0x005BDCB0u
#define STEER           0x00622A08u
#define FN_SET_SELECTION 0x0018ADA0u
#define SITE_ITEM_HL    0x0018B929u     /* cmp [esi-0x47],bl; movzx di,[esi-0x45] */

#define TRACKS_INFO     0x00304A1Cu
#define TRACKS_STRIDE   0x10Cu
#define TRACK_BANKS     0x001ECD2Cu     /* a track's sound bank, 0x14c apart */
#define TRACK_BANKS_STRIDE 0x14Cu

#define SITE_HS_GROUP   0x00188019u     /* _wpr_hiscore_Init's LoadGroup     */
#define FN_LOAD_GROUP   0x001524F8u     /* _obsys_LoadGroup(group, flags)    */
#define FN_OBSYS_LOAD   0x00152128u     /* _obsys_Load(name)                 */
#define HS_PLATES       0x005BC580u     /* the high scores' track plates     */
#define SITE_TRIPWIRE   0x00184101u     /* the one call of _tripwire_Process */
#define FN_TRIPWIRE     0x00174350u
#define CUR_TRACK       0x00639A00u     /* _Tracks_nCurrentTrack             */

#define T_SPEEDWAY 11
#define T_CATACOMB 9
#define T_CASTLE   12
#define T_NILE     5

/* The items that carry the new tracks as their secret ones: Greek Isles
 * and Arctic Circle, which have none, and are open from the start. */
#define HOST_CATACOMB 5u
#define HOST_CASTLE   6u
#define HOST_SPEEDWAY 2u

#define MAX_SLOTS (TRACK_COUNT + 3)
#define TRAVEL_LO (-1.05f)
#define TRAVEL_HI 1.05f
#define HYST 0.03f
#define DWELL_MS 45u

typedef int (__cdecl *set_selection_fn)(int);
typedef int (__cdecl *load_group_fn)(void *, int);
typedef void (__cdecl *tripwire_fn)(void *, int, int);
typedef void *(__cdecl *obsys_load_fn)(const char *);

static int s_slot = -1, s_cand = -1, s_active, s_nslots, s_patched;
static DWORD s_cand_since;
static unsigned s_slot_item[MAX_SLOTS];
static int s_slot_variant[MAX_SLOTS];

static const char k_catacomb[] = "CATACOMB";
static const char k_castle[] = "CASTLE VON DANDY";
static const char k_catacomb_world[] = "HDTXTR1TRH0";
static const char k_catacomb_load[] = "BTWCAVELS10";

static int peek(uint32_t a, void *out, size_t n)
{
    SIZE_T got = 0;

    memset(out, 0, n);
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)a, out,
                             n, &got) && got == n;
}

static int poke(uint32_t a, const void *in, size_t n)
{
    SIZE_T put = 0;

    return WriteProcessMemory(GetCurrentProcess(), (LPVOID)(uintptr_t)a, in,
                              n, &put) && put == n;
}

static uint32_t peek_u32(uint32_t a) { uint32_t v; peek(a, &v, 4); return v; }

static uint32_t item(unsigned k) { return TRACK_ITEMS + k * TRACK_STRIDE; }
static uint32_t info(unsigned t) { return TRACKS_INFO + t * TRACKS_STRIDE; }

static int on(void)
{
    return G && !strcmp(G->id, "hydro") &&
           !_stricmp(g_cfg.bonus_tracks, "always") && tex_mods_pc_merged();
}

static int track_select_up(void)
{
    uint32_t st = peek_u32(SEL_STAGE);

    return peek_u32(SEL_ACTIVE) && st <= 1;
}

/* ---- the track table ----------------------------------------------------- */

static void put32(uint32_t a, uint32_t v) { poke(a, &v, 4); }
static void put16(uint32_t a, uint16_t v) { poke(a, &v, 2); }

static int hook_hiscore(void);
static void hook_tripwire(void);

static int patch_table(void)
{
    char was[16];
    uint32_t p = peek_u32(info(T_CATACOMB) + 8);

    /* The test track's world, as this build has it, or nothing is changed. */
    if (!p || !peek(p, was, 12) || memcmp(was, "HLTLOSATRH0", 12)) {
        LOGW("bonus_tracks: the track table is not where expected; no bonus "
             "tracks");
        return 0;
    }
    put32(info(T_CATACOMB) + 0, (uint32_t)(uintptr_t)k_catacomb);
    put16(info(T_CATACOMB) + 4, 4);             /* the bonus group          */
    put32(info(T_CATACOMB) + 8, (uint32_t)(uintptr_t)k_catacomb_world);
    put32(info(T_CATACOMB) + 0xc, (uint32_t)(uintptr_t)k_catacomb_load);
    put16(info(T_CATACOMB) + 0x10, ('9' << 8) | 'D');
    put32(info(T_CATACOMB) + 0x18, 3);          /* three laps, as the castle */
    put32(info(T_CASTLE) + 0, (uint32_t)(uintptr_t)k_castle);
    put16(info(T_CASTLE) + 4, 4);
    /* The castle's times for Catacomb (the start, then each lap's, ten
     * difficulties each), for want of its own: both are three-lap circuits
     * the console added. */
    {
        uint8_t t[0xf0];

        if (peek(info(T_CASTLE) + 0x1c, t, sizeof t))
            poke(info(T_CATACOMB) + 0x1c, t, sizeof t);
    }
    /* The Nile's sound bank for Catacomb, which the test track had none. */
    put32(TRACK_BANKS + T_CATACOMB * TRACK_BANKS_STRIDE,
          peek_u32(TRACK_BANKS + T_NILE * TRACK_BANKS_STRIDE));
    hook_tripwire();
    if (!hook_hiscore())
        LOGW("bonus_tracks: the high scores' load is not where expected");
    LOGI("bonus_tracks: Catacomb is track %d, Castle Von Dandy %d",
         T_CATACOMB, T_CASTLE);
    return 1;
}

/* ---- the high scores' track plates --------------------------------------- */

/* The high-score screen shows a plate per track from a list it loads
 * (0x308260): 9 is Far East's again and 12 has none, which crashed the
 * castle's. Its LoadGroup call comes here, and the two are loaded after:
 * the PC's GWWPLATCAH0 for Catacomb, the arcade's GWWPLATL3H0 for the
 * castle. */
static int __cdecl hs_load_group(void *group, int flags)
{
    int r = ((load_group_fn)(uintptr_t)FN_LOAD_GROUP)(group, flags);
    obsys_load_fn load = (obsys_load_fn)(uintptr_t)FN_OBSYS_LOAD;

    if (r == -1) {
        void *p;

        if ((p = load("GWWPLATCAH0")) != NULL)
            put32(HS_PLATES + T_CATACOMB * 4, (uint32_t)(uintptr_t)p);
        if ((p = load("GWWPLATL3H0")) != NULL)
            put32(HS_PLATES + T_CASTLE * 4, (uint32_t)(uintptr_t)p);
    }
    return r;
}

static int hook_hiscore(void)
{
    uint8_t b[5];
    int32_t rel;

    if (!peek(SITE_HS_GROUP, b, 5) || b[0] != 0xE8)
        return 0;
    memcpy(&rel, b + 1, 4);
    if ((uint32_t)((int32_t)SITE_HS_GROUP + 5 + rel) != FN_LOAD_GROUP)
        return 0;
    return patch_call(SITE_HS_GROUP, (void *)hs_load_group);
}

/* ---- the bonus tracks' tripwires, logged ---------------------------------- */

/* Which tripwires (checkpoints 1..5, the finish 6, sky, sound...) a bonus
 * track's world fires, each once a race, so a track whose checkpoints do
 * not count says which it has. */
static void __cdecl tripwire_seen(void *obj, int id, int flag)
{
    static int track = -1;
    static uint8_t seen[256];
    int t = (int)peek_u32(CUR_TRACK);

    if (t == T_CATACOMB || t == T_CASTLE) {
        if (t != track) {
            memset(seen, 0, sizeof seen);
            track = t;
        }
        if (id >= 0 && id < 256 && !seen[id]) {
            seen[id] = 1;
            LOGI("bonus_tracks: track %d fires tripwire %d", t, id);
        }
    }
    ((tripwire_fn)(uintptr_t)FN_TRIPWIRE)(obj, id, flag);
}

static void hook_tripwire(void)
{
    uint8_t b[5];
    int32_t rel;

    if (!peek(SITE_TRIPWIRE, b, 5) || b[0] != 0xE8)
        return;
    memcpy(&rel, b + 1, 4);
    if ((uint32_t)((int32_t)SITE_TRIPWIRE + 5 + rel) == FN_TRIPWIRE)
        patch_call(SITE_TRIPWIRE, (void *)tripwire_seen);
}

/* ---- the columns: each item its own track -------------------------------- */

void ht_item_read(void);
__asm__(".text\n"
        ".globl _ht_item_read\n"
        "_ht_item_read:\n"
        "    xorl %edi, %edi\n"
        "    cmpb $0, -0x45(%esi)\n"
        "    jne 1f\n"
        "    cmpb $0, -0x47(%esi)\n"
        "    ret\n"
        "1:  cmpl %edi, %edi\n"
        "    ret\n");

static int hook_item_read(void)
{
    static const uint8_t want[8] = { 0x38, 0x5e, 0xb9, 0x66, 0x0f, 0xb6, 0x7e,
                                     0xbb };
    uint8_t b[8];
    int32_t rel;

    if (!peek(SITE_ITEM_HL, b, 8) || memcmp(b, want, 8))
        return 0;
    rel = (int32_t)((intptr_t)ht_item_read - (intptr_t)(SITE_ITEM_HL + 5));
    b[0] = 0xE8;
    memcpy(b + 1, &rel, 4);
    b[5] = b[6] = b[7] = 0x90;
    if (!poke(SITE_ITEM_HL, b, 8))
        return 0;
    FlushInstructionCache(GetCurrentProcess(), (LPCVOID)(uintptr_t)SITE_ITEM_HL,
                          8);
    return 1;
}

/* ---- the BONUS row and preview, the PC's own pictures ------------------- */

typedef void (__stdcall *picture_image_fn)(int, int, int, int, int, int,
                                           const void *);

typedef struct {
    int w, h;
    uint8_t *rgba;                      /* straight alpha                   */
} pic_t;

static const char *const k_pic_name[3] = {
    "HYDRO_SPEEDWAY", "CATACOMB", "CASTLE_VON_DANDY" };
static pic_t s_tit[3], s_pic[3];
static int s_pics_loaded;

/* An EGF: "EGF", 4; a word: bits 0..5 the format (bit 0: 4444, else
 * 1555), 6..15 the width / 32, 16..31 the height / 32; the texels. The
 * names' plates are keyed on pure red. */
static int egf_load(const char *path, pic_t *out, int red_key)
{
    uint32_t size, word, n, i;
    uint8_t *raw;

    memset(out, 0, sizeof *out);
    if (!pc_fsd_size(path, &size) || size < 8 || !(raw = (uint8_t *)malloc(size)))
        return 0;
    if (!pc_fsd_read(path, 0, raw, size) || memcmp(raw, "EGF\x04", 4)) {
        free(raw);
        return 0;
    }
    memcpy(&word, raw + 4, 4);
    out->w = (int)((word >> 6) & 1023) * 32;
    out->h = (int)(word >> 16) * 32;
    n = (uint32_t)out->w * (uint32_t)out->h;
    if (!n || 8 + (size_t)n * 2 > size ||
        !(out->rgba = (uint8_t *)malloc((size_t)n * 4))) {
        free(raw);
        return 0;
    }
    for (i = 0; i < n; i++) {
        uint16_t v = (uint16_t)(raw[8 + i * 2] | raw[9 + i * 2] << 8);
        uint8_t *d = out->rgba + (size_t)i * 4;

        if (word & 1) {
            d[0] = (uint8_t)(((v >> 8) & 15) * 17);
            d[1] = (uint8_t)(((v >> 4) & 15) * 17);
            d[2] = (uint8_t)((v & 15) * 17);
            d[3] = (uint8_t)((v >> 12) * 17);
        } else {
            d[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31);
            d[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31);
            d[2] = (uint8_t)((v & 31) * 255 / 31);
            d[3] = (v & 0x8000) && !(red_key && (v & 0x7fff) == 0x7c00) ? 255 : 0;
        }
    }
    free(raw);
    return 1;
}

/* A picture cut to the part that shows, so it is placed by what is seen. */
static void crop(pic_t *p)
{
    int x0 = p->w, y0 = p->h, x1 = -1, y1 = -1, x, y;
    uint8_t *n;

    if (!p->rgba)
        return;
    for (y = 0; y < p->h; y++)
        for (x = 0; x < p->w; x++)
            if (p->rgba[((size_t)y * p->w + x) * 4 + 3]) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (x1 < 0 || !(n = (uint8_t *)malloc((size_t)(x1 - x0 + 1) * (y1 - y0 + 1) * 4)))
        return;
    for (y = y0; y <= y1; y++)
        memcpy(n + (size_t)(y - y0) * (x1 - x0 + 1) * 4,
               p->rgba + ((size_t)y * p->w + x0) * 4, (size_t)(x1 - x0 + 1) * 4);
    free(p->rgba);
    p->rgba = n;
    p->w = x1 - x0 + 1;
    p->h = y1 - y0 + 1;
}

static void load_pics(void)
{
    char path[96];
    int k, got = 0;

    if (s_pics_loaded)
        return;
    s_pics_loaded = 1;
    for (k = 0; k < 3; k++) {
        snprintf(path, sizeof path, "H:\\DATA\\TEXTURES\\TIT_%s.EGF",
                 k_pic_name[k]);
        got += egf_load(path, &s_tit[k], 1);
        snprintf(path, sizeof path, "H:\\DATA\\TEXTURES\\PIC_%s.EGF",
                 k_pic_name[k]);
        got += egf_load(path, &s_pic[k], 0);
        crop(&s_tit[k]);
        crop(&s_pic[k]);
    }
    LOGI("bonus_tracks: %d of 6 track pictures read from the Hydro.fsd", got);
}

/* The overlay: the picture's x 150..490, y 170..480, two pixels a unit. */
#define OV_X 150
#define OV_Y 170
#define OV_W 340
#define OV_H 310
#define OV_PX 2
static uint8_t s_ov[OV_W * OV_PX * OV_H * OV_PX * 4];

/* src drawn over the rectangle (x, y, w, h) in picture units, its
 * colour times bright, sampled bilinearly, premultiplied over s_ov. */
static void blit(const pic_t *src, float x, float y, float w, float h,
                 float bright)
{
    int px0, py0, px1, py1, px, py;

    if (!src->rgba)
        return;
    px0 = (int)((x - OV_X) * OV_PX);
    py0 = (int)((y - OV_Y) * OV_PX);
    px1 = (int)((x + w - OV_X) * OV_PX);
    py1 = (int)((y + h - OV_Y) * OV_PX);
    for (py = py0 < 0 ? 0 : py0; py < py1 && py < OV_H * OV_PX; py++)
        for (px = px0 < 0 ? 0 : px0; px < px1 && px < OV_W * OV_PX; px++) {
            float u = ((float)(px - px0) + 0.5f) / (float)(px1 - px0) * src->w - 0.5f;
            float v = ((float)(py - py0) + 0.5f) / (float)(py1 - py0) * src->h - 0.5f;
            int u0 = (int)u, v0 = (int)v, c;
            float fu = u - (float)u0, fv = v - (float)v0, acc[4] = { 0, 0, 0, 0 };
            uint8_t *d = s_ov + ((size_t)py * OV_W * OV_PX + px) * 4;
            int k;

            for (k = 0; k < 4; k++) {
                int su = u0 + (k & 1), sv = v0 + (k >> 1);
                float wt = ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                const uint8_t *s;

                if (su < 0) su = 0;
                if (sv < 0) sv = 0;
                if (su >= src->w) su = src->w - 1;
                if (sv >= src->h) sv = src->h - 1;
                s = src->rgba + ((size_t)sv * src->w + su) * 4;
                for (c = 0; c < 3; c++)
                    acc[c] += wt * s[3] / 255.0f * s[c];
                acc[3] += wt * s[3];
            }
            {
                float a = acc[3] / 255.0f;

                for (c = 0; c < 3; c++)
                    d[c] = (uint8_t)(acc[c] * bright + d[c] * (1 - a) + 0.5f);
                d[3] = (uint8_t)(acc[3] + d[3] * (1 - a) + 0.5f);
            }
        }
}

/* A black oval with a grey rim, centred at (cx, cy), half-axes a and b
 * in picture units, as the stock tracks' plates; under a name. */
static void oval(float cx, float cy, float a, float b, int lit)
{
    int px, py;
    float rim = lit ? 2.0f : 1.5f;
    float grey = lit ? 0.80f : 0.55f;

    for (py = 0; py < OV_H * OV_PX; py++)
        for (px = 0; px < OV_W * OV_PX; px++) {
            float x = OV_X + ((float)px + 0.5f) / OV_PX - cx;
            float y = OV_Y + ((float)py + 0.5f) / OV_PX - cy;
            float n = sqrtf((x * x) / (a * a) + (y * y) / (b * b));
            /* Distance outside the edge, roughly, in picture units. */
            float d = (n - 1.0f) * b, cov, ring, c;
            uint8_t *o;
            int k;

            if (d > 1.0f)
                continue;
            cov = d < -0.5f / OV_PX ? 1.0f : 0.5f - d * OV_PX;
            if (cov > 1.0f) cov = 1.0f;
            if (cov <= 0.0f)
                continue;
            /* The rim: within rim of the edge, grey; inside it, black. */
            ring = -d < rim ? 1.0f : (-d < rim + 1.0f / OV_PX ?
                                      1.0f - (-d - rim) * OV_PX : 0.0f);
            c = grey * ring;
            o = s_ov + ((size_t)py * OV_W * OV_PX + px) * 4;
            for (k = 0; k < 3; k++)
                o[k] = (uint8_t)(c * 255.0f * cov + o[k] * (1.0f - cov) + 0.5f);
            o[3] = (uint8_t)(255.0f * cov + o[3] * (1.0f - cov) + 0.5f);
        }
}

/* The row, and the chosen bonus track's picture over the preview; lit is
 * the chosen one of the three, or -1. */
static void show_row(HMODULE glide, int lit)
{
    static picture_image_fn put;
    static int looked;
    int k;

    if (!looked) {
        looked = 1;
        if (glide)
            put = (picture_image_fn)(void *)GetProcAddress(glide,
                                                     "vglPictureImage@28");
    }
    if (!put)
        return;
    if (lit < -1) {
        put(0, 0, 0, 0, 0, 0, NULL);
        return;
    }
    load_pics();
    memset(s_ov, 0, sizeof s_ov);
    /* The picture, framed, over the preview's own frame. */
    if (lit >= 0)
        blit(&s_pic[lit], 179, 179, 282, 206, 1.0f);
    /* Each name on its oval, at its own shape, no wider than 76 or taller
     * than 15, the chosen one a little larger. */
    for (k = 0; k < 3; k++) {
        float cx = 222.0f + 98.0f * (float)k, cy = 457.0f, f, w, h;
        float g = k == lit ? 1.06f : 1.0f;

        oval(cx, cy, 46.0f * g, 13.0f * g, k == lit);
        if (!s_tit[k].rgba)
            continue;
        f = 76.0f / (float)s_tit[k].w;
        if (15.0f / (float)s_tit[k].h < f)
            f = 15.0f / (float)s_tit[k].h;
        if (k == lit)
            f *= 1.06f;
        w = (float)s_tit[k].w * f;
        h = (float)s_tit[k].h * f;
        blit(&s_tit[k], cx - w / 2, cy - h / 2, w, h, k == lit ? 1.0f : 0.5f);
    }
    {
        /* The 640 x 480 picture this is laid out in is the game's own
         * screen: its 512 columns at widescreen's origin, its full
         * height. */
        int vw = 0, vh = 0;
        float o = ws_origin(), sx, sy;

        glide_view_size(&vw, &vh);
        if (vw <= 0 || vh <= 0)
            return;
        sx = ((float)vw - 2.0f * o) / 640.0f;
        sy = (float)vh / 480.0f;
        put((int)(o + OV_X * sx + 0.5f), (int)(OV_Y * sy + 0.5f),
            (int)(OV_W * sx + 0.5f), (int)(OV_H * sy + 0.5f),
            OV_W * OV_PX, OV_H * OV_PX, s_ov);
    }
}

/* ---- the wheel's slots --------------------------------------------------- */

static float slot_lo(int slot)
{
    return TRAVEL_LO + (TRAVEL_HI - TRAVEL_LO) * (float)slot / (float)s_nslots;
}

int hydro_tracks_active(void)
{
    return s_active && s_nslots > 0;
}

int hydro_tracks_slots(float *lo, float *hi, int *current)
{
    int k;

    if (!hydro_tracks_active())
        return 0;
    for (k = 0; k < s_nslots; k++) {
        lo[k] = slot_lo(k);
        hi[k] = slot_lo(k + 1);
    }
    *current = s_slot;
    return s_nslots;
}

/* The open items in wheel order, then the BONUS row. */
static void make_slots(void)
{
    /* Round from the hard column's foot: the row from its right end, as
     * the boats' does; the row shows them Speedway, Catacomb, castle. */
    static const unsigned bonus_item[3] = { HOST_CASTLE, HOST_CATACOMB,
                                            HOST_SPEEDWAY };
    unsigned k;
    int n = 0;

    for (k = 0; k < TRACK_COUNT; k++) {
        uint8_t open = 0;

        peek(item(k), &open, 1);
        if (!open)
            continue;
        s_slot_item[n] = k;
        s_slot_variant[n++] = 0;
    }
    for (k = 0; k < 3; k++) {
        s_slot_item[n] = bonus_item[k];
        s_slot_variant[n++] = 1;
    }
    s_nslots = n;
}

static void select_slot(int slot)
{
    int16_t id = -1;

    peek(item(s_slot_item[slot]) + 4 + (uint32_t)s_slot_variant[slot] * 2, &id,
         2);
    if (id < 0)
        return;
    ((set_selection_fn)(uintptr_t)FN_SET_SELECTION)(id);
    s_slot = slot;
}

void hydro_tracks_frame(HMODULE glide)
{
    static int shown = -2;
    static const float open_lo = -100.0f, open_hi = 100.0f;
    static int hooked;
    float steer = 0.0f, w;
    unsigned k;
    int slot;

    if (!on()) {
        s_active = 0;
        return;
    }
    if (!s_patched)
        s_patched = patch_table() ? 1 : -1;
    if (s_patched < 0)
        return;
    if (!track_select_up()) {
        if (s_active)
            LOGI("bonus_tracks: the track select is down");
        s_active = 0;
        s_slot = s_cand = -1;
        if (shown != -2) {
            show_row(glide, -2);
            shown = -2;
        }
        return;
    }
    hydro_boats_hook_countdown();
    if (s_active) {
        int lit = s_slot >= s_nslots - 3 ? 2 - (s_slot - (s_nslots - 3)) : -1;

        if (lit != shown) {
            show_row(glide, lit);
            shown = lit;
        }
    }
    if (!hooked)
        hooked = hook_item_read() ? 1 : -1;
    if (hooked < 0)
        return;
    /* The new tracks as two items' secret ones, every frame: the select
     * sets its items up afresh each time it opens. */
    {
        int16_t v = T_CATACOMB;

        poke(item(HOST_CATACOMB) + 6, &v, 2);
        v = T_CASTLE;
        poke(item(HOST_CASTLE) + 6, &v, 2);
    }
    for (k = 0; k < TRACK_COUNT; k++) {
        poke(item(k) + 0x3c, &open_lo, 4);
        poke(item(k) + 0x40, &open_hi, 4);
    }
    if (!peek_u32(SEL_ENABLE)) {
        s_active = s_nslots > 0;
        return;
    }
    if (!s_active) {
        uint32_t cur = peek_u32(TRACK_CUR);
        int c;

        make_slots();
        s_active = 1;
        s_slot = 0;
        if (cur >= TRACK_ITEMS) {
            unsigned ci = (cur - TRACK_ITEMS) / TRACK_STRIDE;
            uint8_t cv = 0;

            peek(cur + 3, &cv, 1);
            for (c = 0; c < s_nslots; c++)
                if (s_slot_item[c] == ci && s_slot_variant[c] == cv)
                    s_slot = c;
        }
        LOGI("bonus_tracks: the track select is up, %d slots (slot %d)",
             s_nslots, s_slot);
    }
    peek(STEER, &steer, 4);
    w = (TRAVEL_HI - TRAVEL_LO) / (float)s_nslots;
    if (s_slot >= 0 && steer >= slot_lo(s_slot) - HYST &&
        steer < slot_lo(s_slot + 1) + HYST) {
        s_cand = s_slot;
        return;
    }
    slot = (int)((steer - TRAVEL_LO) / w);
    if (slot < 0) slot = 0;
    if (slot >= s_nslots) slot = s_nslots - 1;
    if (slot != s_cand) {
        s_cand = slot;
        s_cand_since = GetTickCount();
        return;
    }
    if (slot != s_slot && GetTickCount() - s_cand_since >= DWELL_MS)
        select_slot(slot);
}
