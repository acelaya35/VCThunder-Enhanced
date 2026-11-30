/* lod.c -- [graphics] lod_distance: how far away each mesh keeps its detail.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Every mesh in Hydro and Offroad is the head of a singly linked chain of
 * levels of detail. _mesh3d_DetermineLod walks it: it takes the squared length
 * of the current transform's translation -- the object's distance from the
 * camera, squared -- and steps to the next, coarser level while that level's
 * switch threshold, also a squared distance, is below it. Hydro additionally
 * repeats the walk inline at the top of _mesh3d_DrawWithLod, whose remainder
 * is _mesh3d_Draw instruction for instruction; Offroad's DrawWithLod calls
 * DetermineLod instead.
 *
 * A distance scale s is the same walk against d^2 / s^2: every switch happens
 * s times further away. VCT_LOD_DISTANCE_MAX means "always the first level".
 * At 100% nothing is installed and the game runs its own code, so the default
 * is the cabinet's picture bit for bit.
 *
 * Every caller in both titles is a draw. The one that is not named so --
 * Offroad's _wavegen_AnimateOb, which animates the chosen level and copies its
 * bounding sphere -- is reached only from _worldob_Draw, and gameplay's wave
 * heights come from _wavegen_CalcWaveHeight, which has no levels. So the
 * choice changes the picture and nothing the race, the link or drawinterp's
 * state blend can see.
 *
 * The struct offsets are per title, and each is checked against the very
 * instruction that uses it before anything is patched, together with the
 * functions' first bytes. The image is already pinned by its sha256 (loader.c);
 * what these catch is another hook on the same function -- profile.c times
 * DetermineLod -- which this must refuse rather than overwrite.
 */
#include "vcthunder.h"

#include <string.h>

typedef struct {
    uint32_t    off;        /* from the function's first byte */
    uint8_t     n;
    uint8_t     b[7];
} lod_sig_t;

typedef struct {
    const char *id;
    uint32_t    next_off;       /* mesh -> next, coarser level              */
    uint32_t    thresh_off;     /* the squared switch distance              */
    int         thresh_on_next; /* Hydro reads it from the level it steps to */
    uint32_t    xfm_operand;    /* where DetermineLod names _Xfm_pStackTop  */
    lod_sig_t   det[3];         /* DetermineLod                              */
    int         inline_walk;    /* Hydro: DrawWithLod walks the chain itself */
    uint32_t    dwl_xfm_operand;
    lod_sig_t   dwl[3];         /* DrawWithLod, when it walks inline         */
} lod_layout_t;

static const lod_layout_t k_layouts[] = {
    {   "hydro", 0xC8, 0xC4, 1,
        0x14,                                           /* a1 <_Xfm_pStackTop> */
        { { 0x00, 5, { 0x56, 0x8B, 0x74, 0x24, 0x08 } },       /* push esi; mov esi,[esp+8] */
          { 0x05, 6, { 0x8B, 0x8E, 0xC8, 0x00, 0x00, 0x00 } }, /* mov ecx,[esi+0xC8] */
          { 0x3D, 6, { 0xD9, 0x81, 0xC4, 0x00, 0x00, 0x00 } } },/* fld [ecx+0xC4] */
        1,
        0x15,
        { { 0x00, 5, { 0x53, 0x8B, 0x5C, 0x24, 0x08 } },       /* push ebx; mov ebx,[esp+8] */
          { 0x05, 6, { 0x8B, 0x8B, 0xC8, 0x00, 0x00, 0x00 } }, /* mov ecx,[ebx+0xC8] */
          { 0x3E, 6, { 0xD9, 0x81, 0xC4, 0x00, 0x00, 0x00 } } },/* fld [ecx+0xC4] */
    },
    {   "offroad", 0xD8, 0xD4, 0,
        0x16,                                           /* 8b 3d <_Xfm_pStackTop> */
        { { 0x00, 4, { 0x8B, 0x44, 0x24, 0x04 } },             /* mov eax,[esp+4] */
          { 0x04, 6, { 0x8B, 0x88, 0xD8, 0x00, 0x00, 0x00 } }, /* mov ecx,[eax+0xD8] */
          { 0x3D, 6, { 0xD9, 0x80, 0xD4, 0x00, 0x00, 0x00 } } },/* fld [eax+0xD4] */
        0, 0, { { 0, 0, { 0 } } },
    },
};

typedef int (__cdecl *mesh_draw_fn)(void *mesh, uint32_t frustum,
                                    uint32_t flags);

static const lod_layout_t *s_lay;
static float        s_inv_scale_sq = 1.0f;
static int          s_force_first;
static uint32_t     s_xfm_top;      /* &_Xfm_pStackTop */
static mesh_draw_fn s_mesh_draw;

/* The level DetermineLod would choose with every threshold scaled. A pure
 * function of its arguments, so tests/lod_test.c runs it on a chain of its
 * own. */
static const uint8_t *lod_choose(const uint8_t *mesh, const lod_layout_t *lay,
                                 const uint8_t *xfm, float inv_scale_sq,
                                 int force_first, uint32_t *out_level)
{
    const uint8_t *cur = mesh, *next = NULL;
    uint32_t level = 0;

    if (cur && !force_first)
        memcpy(&next, cur + lay->next_off, sizeof next);
    if (next && xfm) {
        float t[3], d2;

        memcpy(t, xfm + 0x54, sizeof t);
        d2 = (t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) * inv_scale_sq;
        while (next) {
            float th;

            memcpy(&th, (lay->thresh_on_next ? next : cur) + lay->thresh_off,
                   sizeof th);
            /* The game's fcomp/fnstsw/test ah,1 steps on C0, which is set
             * for "below" AND for unordered: a NaN distance walks to the
             * coarsest level there, so it does here. */
            if (th >= d2)
                break;
            cur = next;
            memcpy(&next, cur + lay->next_off, sizeof next);
            level++;
        }
    }
    if (out_level)
        *out_level = level;
    return cur;
}

static const uint8_t *current_xfm(void)
{
    const uint8_t *xfm;

    memcpy(&xfm, (const void *)(uintptr_t)s_xfm_top, sizeof xfm);
    return xfm;
}

/* _mesh3d_DetermineLod(mesh, &level): the level, and its index when asked. */
static void *__cdecl lod_determine(void *mesh, uint32_t *out_level)
{
    return (void *)lod_choose((const uint8_t *)mesh, s_lay, current_xfm(),
                              s_inv_scale_sq, s_force_first, out_level);
}

/* Hydro's _mesh3d_DrawWithLod: its own walk, then _mesh3d_Draw's body. */
static int __cdecl lod_draw_with_lod(void *mesh, uint32_t frustum,
                                     uint32_t flags)
{
    return s_mesh_draw(lod_determine(mesh, NULL), frustum, flags);
}

static int sig_ok(uint32_t fn, const lod_sig_t *sig, unsigned n,
                  uint32_t xfm_operand, const char *what)
{
    unsigned i;
    uint32_t named;

    for (i = 0; i < n; i++)
        if (memcmp((const void *)(uintptr_t)(fn + sig[i].off), sig[i].b,
                   sig[i].n)) {
            LOGW("lod: not installed; %s @0x%08X is not the code this layout "
                 "was read from (+0x%X differs)%s", what, fn, sig[i].off,
                 i == 0 ? ", most likely another hook on it: [diag] "
                          "profile_ms times it" : "");
            return 0;
        }
    memcpy(&named, (const void *)(uintptr_t)(fn + xfm_operand), sizeof named);
    if (named != s_xfm_top) {
        LOGW("lod: not installed; %s @0x%08X reads its transform from 0x%08X, "
             "not _Xfm_pStackTop 0x%08X", what, fn, named, s_xfm_top);
        return 0;
    }
    return 1;
}

int lod_install(unsigned percent)
{
    const lod_layout_t *lay = NULL;
    unsigned i;

    if (percent <= 100u)
        return 1;                       /* the game's own code, untouched */
    for (i = 0; i < sizeof k_layouts / sizeof k_layouts[0]; i++)
        if (!strcmp(k_layouts[i].id, G->id))
            lay = &k_layouts[i];
    if (!lay) {
        LOGW("lod: not installed; %s has no mesh LOD layout here, so "
             "lod_distance = %u%% does nothing", G->id, percent);
        return 0;
    }
    if (!game_require("lod", "_mesh3d_DetermineLod", G->mesh3d_determinelod) ||
        !game_require("lod", "_Xfm_pStackTop", G->xfm_pstacktop))
        return 0;
    if (lay->inline_walk &&
        (!game_require("lod", "_mesh3d_DrawWithLod", G->mesh3d_drawwithlod) ||
         !game_require("lod", "_mesh3d_Draw", G->mesh3d_draw)))
        return 0;

    s_xfm_top = G->xfm_pstacktop;
    if (!sig_ok(G->mesh3d_determinelod, lay->det, 3, lay->xfm_operand,
                "_mesh3d_DetermineLod") ||
        (lay->inline_walk &&
         !sig_ok(G->mesh3d_drawwithlod, lay->dwl, 3, lay->dwl_xfm_operand,
                 "_mesh3d_DrawWithLod")))
        return 0;

    s_lay = lay;
    s_force_first = percent >= VCT_LOD_DISTANCE_MAX;
    s_inv_scale_sq = 1.0f / (((float)percent / 100.0f) *
                             ((float)percent / 100.0f));
    s_mesh_draw = (mesh_draw_fn)(uintptr_t)G->mesh3d_draw;
    patch_jmp(G->mesh3d_determinelod, (const void *)lod_determine);
    if (lay->inline_walk)
        patch_jmp(G->mesh3d_drawwithlod, (const void *)lod_draw_with_lod);
    if (s_force_first)
        LOGI("lod: %s draws every mesh at its first level of detail",
             G->id);
    else
        LOGI("lod: %s switches every mesh's detail %u%% as far away",
             G->id, percent);
    return 1;
}
