/* water_waves.c -- Hydro's waves at each in-between picture's own moment.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * _water_Draw sets eight wave phases from the game's frame counter before the
 * routine it calls at the end turns them into vertices. Four come from the
 * float _Gameloop_fFrameCounter times a constant, and _glcount_Advance keeps
 * that float equal to (float)_Gameloop_nFrameCounter, so the state blend
 * already moves them to an in-between's fraction of the tick. The other four
 * are the integer counter shifted -- n << 5, << 6, << 9, << 10 -- and an
 * integer is never blended: those stay at tick N+1 in every in-between, and
 * the water steps at 30 Hz under a picture that does not.
 *
 * So for that one call, inside an in-between only, the four are the blended
 * float's own value at each shift, round(f * 2^k): exactly n << k whenever f
 * is a whole frame, and in between otherwise. No earlier frame has to be
 * remembered, a tick that advances two frames is right too, and everything
 * after the call sees the game's own values again. Gameplay never does:
 * _water_GetHeight reaches the same wave arithmetic, but only in the work
 * pass, and the in-between's memory is restored before the game runs on.
 *
 * The phases are statics without symbols, so their addresses are read from
 * the instructions that store them, each checked first: the counter load,
 * the copy to the register, the shift by k and the store of that register.
 */
#include "vcthunder.h"

#include <math.h>
#include <string.h>

typedef void (__cdecl *wave_mesh_fn)(void);

static wave_mesh_fn s_real;
static uint32_t     s_fframe;        /* &_Gameloop_fFrameCounter */
static uint32_t     s_phase[4];

static const struct {
    uint8_t copy_off, copy[2];       /* mov <reg>, esi    (esi = the counter) */
    uint8_t shl_off, shl[3];         /* shl <reg>, k                         */
    uint8_t mov_off, mov_n, mov[2];  /* mov [phase], <reg>                   */
    uint8_t k;
} k_phase[4] = {
    { 0x2B, { 0x8B, 0xCE }, 0x2D, { 0xC1, 0xE1, 0x05 }, 0x32, 2, { 0x89, 0x0D }, 5 },
    { 0x1C, { 0x8B, 0xC6 }, 0x1E, { 0xC1, 0xE0, 0x06 }, 0x21, 1, { 0xA3 },       6 },
    { 0x48, { 0x8B, 0xC6 }, 0x4D, { 0xC1, 0xE0, 0x09 }, 0x5C, 1, { 0xA3 },       9 },
    { 0x40, { 0x8B, 0xD6 }, 0x4A, { 0xC1, 0xE2, 0x0A }, 0x56, 2, { 0x89, 0x15 }, 10 },
};
#define LOAD_N_OFF   0x16             /* mov esi, [_Gameloop_nFrameCounter] */
#define LOAD_F_OFF   0x3A             /* fld [_Gameloop_fFrameCounter]      */
#define MESH_CALL    0x507            /* call <the wave mesh routine>       */

static uint32_t rd32(uint32_t va)
{
    uint32_t v;

    memcpy(&v, (const void *)(uintptr_t)va, sizeof v);
    return v;
}

static int bytes_at(uint32_t va, const uint8_t *b, size_t n)
{
    return !memcmp((const void *)(uintptr_t)va, b, n);
}

static int in_data(uint32_t va)
{
    return va >= G->data_va && va + 4u <= G->span_end;
}

static void __cdecl water_waves(void)
{
    uint32_t saved[4];
    float f;
    unsigned i;

    memcpy(&f, (const void *)(uintptr_t)s_fframe, sizeof f);
    /* 2^24 frames is where a float stops holding every whole frame. */
    if (!drawreplay_in_between() || !(f >= 0.0f && f < 16777216.0f)) {
        s_real();
        return;
    }
    for (i = 0; i < 4; i++) {
        uint32_t *p = (uint32_t *)(uintptr_t)s_phase[i];
        double v = (double)f * (double)(1u << k_phase[i].k);

        saved[i] = *p;
        *p = (uint32_t)(int64_t)llround(v);   /* modulo 2^32, as n << k is */
    }
    s_real();
    for (i = 0; i < 4; i++)
        *(uint32_t *)(uintptr_t)s_phase[i] = saved[i];
}

int water_waves_install(void)
{
    static const uint8_t load_n[2] = { 0x8B, 0x35 }, load_f[2] = { 0xD9, 0x05 };
    uint32_t w, site, nframe;
    unsigned i;

    if (!game_optional("water waves", "_water_Draw", G->water_draw))
        return 1;
    w = G->water_draw;
    site = w + MESH_CALL;
    if (!bytes_at(w + LOAD_N_OFF, load_n, 2) ||
        !bytes_at(w + LOAD_F_OFF, load_f, 2) ||
        *(const uint8_t *)(uintptr_t)site != 0xE8) {
        LOGW("water waves: not installed; _water_Draw @0x%08X is not the "
             "code its phases were read from", w);
        return 0;
    }
    nframe = rd32(w + LOAD_N_OFF + 2);
    s_fframe = rd32(w + LOAD_F_OFF + 2);
    for (i = 0; i < 4; i++) {
        if (!bytes_at(w + k_phase[i].copy_off, k_phase[i].copy, 2) ||
            !bytes_at(w + k_phase[i].shl_off, k_phase[i].shl, 3) ||
            !bytes_at(w + k_phase[i].mov_off, k_phase[i].mov,
                      k_phase[i].mov_n)) {
            LOGW("water waves: not installed; the n << %u phase in "
                 "_water_Draw @0x%08X differs at +0x%X", k_phase[i].k, w,
                 k_phase[i].mov_off);
            return 0;
        }
        s_phase[i] = rd32(w + k_phase[i].mov_off + k_phase[i].mov_n);
        if (!in_data(s_phase[i])) {
            LOGW("water waves: not installed; the n << %u phase 0x%08X is "
                 "outside the game's data", k_phase[i].k, s_phase[i]);
            return 0;
        }
    }
    if (!in_data(nframe) || !in_data(s_fframe)) {
        LOGW("water waves: not installed; the frame counters 0x%08X/0x%08X "
             "are outside the game's data", nframe, s_fframe);
        return 0;
    }
    s_real = (wave_mesh_fn)(uintptr_t)(site + 5u + rd32(site + 1u));
    if (!patch_call(site, (const void *)water_waves))
        return 0;
    LOGI("water waves: %s's waves move with every in-between picture "
         "(phases 0x%08X 0x%08X 0x%08X 0x%08X from 0x%08X)", G->id,
         s_phase[0], s_phase[1], s_phase[2], s_phase[3], s_fframe);
    return 1;
}
