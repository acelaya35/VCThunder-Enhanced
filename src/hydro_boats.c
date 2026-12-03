/* hydro_boats.c -- [graphics] bonus_boats: Hydro's boat select with a BONUS row.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The arcade's boat select has 9 items (_wpr_select, 0x54 bytes each at
 * 0x5bc67c). Each holds two boats: its own, and for four of them a secret
 * one (+6), which a code switches to (+3). So the 13 boats are already
 * there, and the screen already loads all 13 and has a preview camera for
 * each. With bonus_boats = always, the wheel's travel is cut into 13 slots
 * instead of 9: the 9 items in their wheel order (the medium column up,
 * the easy row, the hard column down), then the four secret boats as a
 * BONUS row. This file steers the screen to the slot the wheel is in: it
 * opens every item's own band so the game's stepping never moves, and
 * selects the slot's boat with the game's own _wpr_select_SetSelection, so
 * the preview, the sound and the boat that is raced are the game's.
 * menu_wheel.c shows the model (keys, D-pad) the 13 slots instead of the 9.
 *
 * The row is shown as on the PC release, along the foot of the screen, but
 * nothing of the PC's is used: the boats are the arcade's own icon meshes
 * (each item's secret-boat icon, +0x30), drawn with the game's own
 * _mesh3d_DrawOrtho after the boat stage's call of its top art (0x18bf65).
 * The countdown between them keeps its place, smaller and raised: its two
 * digits' calls (0x18cb02, 0x18cb2f) come here, and are drawn last, over
 * everything but the screen's fade, without the depth test (0x18c67e). The columns always draw each
 * item's own boat: their loop's read of an item's highlight and variant
 * (0x18c18c) comes here, which takes an item showing its secret boat as
 * plain, so a chosen secret boat lights only its place in the row, and its
 * name is drawn here. The keys and D-pad go round from the last slot to
 * the first (menu_model.c's wrap); a slot is taken once the wheel has
 * stayed in it a moment, so that jump selects nothing on the way.
 *
 * Writes game memory and code, and only for Hydro with bonus_boats=always;
 * the row and the smaller countdown only while the boat select is up.
 */
#include "vcthunder.h"
#include "game.h"

#include <string.h>

/* The arcade build's cells (HYDRO.EXE, its own symbols: tools/pc-hydro). */
#define SEL_ACTIVE      0x005BDE74u     /* the select screens are up        */
#define SEL_STAGE       0x005BC9B0u     /* 2: the boats                     */
#define SEL_ENABLE      0x005BD7D8u     /* selection changes allowed        */
#define BOAT_ITEMS      0x005BC67Cu
#define BOAT_STRIDE     0x54u
#define BOAT_COUNT      9u
#define BOAT_CUR        0x005BDC6Cu     /* the current item                 */
#define STEER           0x00622A08u     /* _Controls_InputState + 8         */
#define FN_SET_SELECTION 0x0018ADA0u    /* _wpr_select_SetSelection(id)     */
#define FN_HIDE_BOAT    0x00167100u     /* _player_DoNotDrawBoat(p, hide)   */
#define FN_DRAW_ORTHO   0x00149678u     /* _mesh3d_DrawOrtho                */
#define FN_ORTHO_FX     0x001495D8u     /* _mesh3d_SetOrthoEffects          */
#define FN_ZSTATE       0x0013DB88u     /* _gutil_ZbufferSetState           */
#define SITE_TENS       0x0018CB02u     /* the countdown's tens digit call  */
#define SITE_ONES       0x0018CB2Fu     /* and its ones digit               */
#define SITE_TOP        0x0018BF65u     /* the boat stage's call of the top
                                         * art and countdown, every frame   */
#define FN_TOP          0x0018C980u
#define SITE_END        0x0018C67Eu     /* cmp [esp+0x1c],ebx; jne 0x18c693:
                                         * the stage's art done, the fade
                                         * to come                          */
#define END_FADE        0x0018C684u
#define END_NO_FADE     0x0018C693u
#define SITE_ITEM_HL    0x0018C18Cu     /* cmp [esi-0x4f],bl; movzx di,[esi-0x4d] */
#define DWELL_MS        45u             /* a slot's stay before it is taken */
#define SHADOW_DX       0x001F2F68u     /* the items' shadow offset (float) */
#define SEL_CHOSEN      0x005BC978u     /* a boat has been taken            */

/* Where things go, in the ortho space: origin the centre, y up, and the
 * arcade's 512 x 384, so a unit is 1.25 of the picture's 640 x 480. The
 * countdown: where the game has it (digits at -22 and 22, y -170, a
 * digit's middle 18 units over its origin), at this size, raised by its
 * own height. */
#define CD_SCALE    0.47f
#define CD_TENS_X  (-22.0f * CD_SCALE)
#define CD_ONES_X   (22.0f * CD_SCALE)
#define CD_H        40.0f               /* a digit's height at scale 1      */
#define CD_Y       (-152.0f - 18.0f * CD_SCALE + CD_H * CD_SCALE)
/* The row: four cells along the foot, between the two columns (the
 * picture's x 170, 270, 370, 470 and y 446), by slot. */
#define ROW_Y     (-165.0f)
#define ROW_SCALE   0.62f
static const float s_row_x[4] = { 120.0f, 40.0f, -40.0f, -120.0f };

#define SLOTS 13
#define TRAVEL_LO (-1.05f)              /* the 9 items' bands' outer edges  */
#define TRAVEL_HI 1.05f
#define HYST 0.03f

typedef int  (__cdecl *set_selection_fn)(int);
typedef void (__cdecl *hide_boat_fn)(void *, int);
typedef void (__cdecl *draw_ortho_fn)(void *, float, float, float, int, float);
typedef void (__cdecl *ortho_fx_fn)(float, float, float, float, int);
typedef int  (__cdecl *zstate_fn)(int);
typedef void (__cdecl *top_fn)(int, int);

static const unsigned s_bonus_item[4] = { 0, 1, 7, 8 };

static int s_slot = -1;
static int s_active;
static int s_hooked;                    /* 1 hooked, -1 refused             */
static int s_cand = -1;                 /* the slot the wheel is in         */
static DWORD s_cand_since;
/* Reads and writes that fail rather than fault. */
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

static int on(void)
{
    return G && !strcmp(G->id, "hydro") &&
           !_stricmp(g_cfg.bonus_boats, "always");
}

static int boat_select_up(void)
{
    return peek_u32(SEL_ACTIVE) && peek_u32(SEL_STAGE) == 2;
}

static uint32_t item(unsigned k)
{
    return BOAT_ITEMS + k * BOAT_STRIDE;
}

/* Slot to item and which of its boats: the 9 in wheel order, then the
 * secret boats of the medium column's foot and middle, then the hard
 * column's middle and foot. The row shows them the other way round, right
 * to left (s_row_x). */
static void slot_boat(int slot, unsigned *k, int *variant)
{
    if (slot < (int)BOAT_COUNT) {
        *k = (unsigned)slot;
        *variant = 0;
    } else {
        *k = s_bonus_item[slot - (int)BOAT_COUNT];
        *variant = 1;
    }
}

static float slot_lo(int slot)
{
    return TRAVEL_LO + (TRAVEL_HI - TRAVEL_LO) * (float)slot / SLOTS;
}

int hydro_boats_active(void)
{
    return s_active;
}

/* The 13 slots' bands and the current one, for menu_wheel.c. */
int hydro_boats_slots(float *lo, float *hi, int *current)
{
    int k;

    if (!s_active)
        return 0;
    for (k = 0; k < SLOTS; k++) {
        lo[k] = slot_lo(k);
        hi[k] = slot_lo(k + 1);
    }
    *current = s_slot;
    return SLOTS;
}

static void select_slot(int slot)
{
    set_selection_fn set = (set_selection_fn)(uintptr_t)FN_SET_SELECTION;
    hide_boat_fn hide = (hide_boat_fn)(uintptr_t)FN_HIDE_BOAT;
    unsigned k;
    int variant;
    int16_t id = -1;
    uint32_t cur;

    slot_boat(slot, &k, &variant);
    peek(item(k) + 4 + (uint32_t)variant * 2, &id, 2);
    if (id < 0)
        return;
    /* The boat on show now goes: the game shows the current one and only
     * hides what its own stepping leaves. */
    cur = peek_u32(BOAT_CUR);
    if (cur) {
        uint8_t v = 0;
        uint32_t player;

        peek(cur + 3, &v, 1);
        player = peek_u32(cur + 0xc + (uint32_t)v * 4);
        if (player)
            hide((void *)(uintptr_t)player, 1);
    }
    set(id);
    s_slot = slot;
}

/* ---- the countdown and the row, drawn by the game ---------------------- */

static int row_up(void)
{
    return s_active && on() && boat_select_up();
}

static void draw_row(void)
{
    draw_ortho_fn draw = (draw_ortho_fn)(uintptr_t)FN_DRAW_ORTHO;
    ortho_fx_fn fx = (ortho_fx_fn)(uintptr_t)FN_ORTHO_FX;
    zstate_fn zstate = (zstate_fn)(uintptr_t)FN_ZSTATE;
    float dx = 0.0f;
    int j;

    peek(SHADOW_DX, &dx, 4);
    if (!(dx > -64.0f && dx < 64.0f))
        dx = 0.0f;
    for (j = 0; j < 4; j++) {
        uint32_t it = item(s_bonus_item[j]);
        uint32_t icon = peek_u32(it + 0x30), shadow = peek_u32(it + 0x38);
        int sel = s_slot == (int)BOAT_COUNT + j;
        float sc = ROW_SCALE * (sel ? 1.12f : 1.0f);

        if (!icon)
            continue;
        /* As the columns: the chosen one bright, the others dimmed. */
        if (sel)
            fx(1.0f, 1.0f, 1.0f, 1.0f, 0);
        else
            fx(0.45f, 0.45f, 0.45f, 1.0f, 0);
        if (shadow)
            draw((void *)(uintptr_t)shadow, s_row_x[j] - dx * ROW_SCALE,
                 ROW_Y, 4000.0f, 0, sc);
        draw((void *)(uintptr_t)icon, s_row_x[j], ROW_Y, 2000.0f, 0, sc);
    }
    fx(1.0f, 1.0f, 1.0f, 1.0f, 0);
    /* A chosen secret boat: its name where the game puts a boat's. */
    if (s_slot >= (int)BOAT_COUNT) {
        unsigned k;
        int v;
        uint32_t label;

        slot_boat(s_slot, &k, &v);
        label = peek_u32(item(k) + 0x40);
        if (label) {
            int z = zstate(3);

            draw((void *)(uintptr_t)label, 0.0f, -102.0f, 2000.0f, 0, 1.1f);
            zstate(z);
        }
    }
}

/* Smaller, so the row's middle boats have room beside it, and kept for
 * the end of the stage's art (countdown_last): over every other layer. */
static struct { void *mesh; float x, z, scale; int flag; } s_digit[2];
static int s_digits;

static void countdown_digit(void *mesh, float x, float y, float z, int flag,
                            float scale, float mx)
{
    if (row_up()) {
        if (s_digits < 2) {
            s_digit[s_digits].mesh = mesh;
            s_digit[s_digits].x = mx;
            s_digit[s_digits].z = z;
            s_digit[s_digits].scale = scale * CD_SCALE;
            s_digit[s_digits].flag = flag;
            s_digits++;
        }
        return;
    }
    /* The track select's BONUS row (hydro_tracks.c) below it: the same
     * place and size, drawn now over what is drawn so far. */
    if (hydro_tracks_active()) {
        zstate_fn zstate = (zstate_fn)(uintptr_t)FN_ZSTATE;
        int old = zstate(3);

        ((draw_ortho_fn)(uintptr_t)FN_DRAW_ORTHO)(mesh, mx, CD_Y, z, flag,
                                                  scale * CD_SCALE);
        zstate(old);
        return;
    }
    ((draw_ortho_fn)(uintptr_t)FN_DRAW_ORTHO)(mesh, x, y, z, flag, scale);
}

void __cdecl hb_countdown_last(void);
void __cdecl hb_countdown_last(void)
{
    draw_ortho_fn draw = (draw_ortho_fn)(uintptr_t)FN_DRAW_ORTHO;
    ortho_fx_fn fx = (ortho_fx_fn)(uintptr_t)FN_ORTHO_FX;
    zstate_fn zstate = (zstate_fn)(uintptr_t)FN_ZSTATE;
    int k, old;

    if (!s_digits)
        return;
    old = zstate(3);
    fx(1.0f, 1.0f, 1.0f, 1.0f, 0);
    for (k = 0; k < s_digits; k++)
        draw(s_digit[k].mesh, s_digit[k].x, CD_Y, s_digit[k].z,
             s_digit[k].flag, s_digit[k].scale);
    zstate(old);
    s_digits = 0;
}

/* In place of 0x18c67e's cmp and jne: the digits, then on to the fade or
 * past it as the game would (its [esp+0x1c] is ours at +0x20). */
void hb_end(void);
__asm__(".text\n"
        ".globl _hb_end\n"
        "_hb_end:\n"
        "    pushal\n"
        "    call _hb_countdown_last\n"
        "    popal\n"
        "    cmpl %ebx, 0x20(%esp)\n"
        "    jne 1f\n"
        "    movl $0x0018C684, (%esp)\n"
        "    ret\n"
        "1:  movl $0x0018C693, (%esp)\n"
        "    ret\n");

static int hook_end(void)
{
    static const uint8_t want[6] = { 0x39, 0x5c, 0x24, 0x1c, 0x75, 0x0f };
    uint8_t b[6];
    int32_t rel;

    if (!peek(SITE_END, b, 6) || memcmp(b, want, 6) ||
        SITE_END + 6 + 0x0f != END_NO_FADE || SITE_END + 6 != END_FADE)
        return 0;
    rel = (int32_t)((intptr_t)hb_end - (intptr_t)(SITE_END + 5));
    b[0] = 0xE8;
    memcpy(b + 1, &rel, 4);
    b[5] = 0x90;
    if (!poke(SITE_END, b, 6))
        return 0;
    FlushInstructionCache(GetCurrentProcess(), (LPCVOID)(uintptr_t)SITE_END, 6);
    return 1;
}

static void __cdecl countdown_tens(void *mesh, float x, float y, float z,
                                   int flag, float scale)
{
    countdown_digit(mesh, x, y, z, flag, scale, CD_TENS_X);
}

static void __cdecl countdown_ones(void *mesh, float x, float y, float z,
                                   int flag, float scale)
{
    countdown_digit(mesh, x, y, z, flag, scale, CD_ONES_X);
}

/* The boat stage's top art and countdown, then the row: every frame, as
 * the countdown's own digits blink. */
static void __cdecl boat_top(int a, int b)
{
    ((top_fn)(uintptr_t)FN_TOP)(a, b);
    if (row_up())
        draw_row();
}

/* The columns' read of an item (esi its +0x50): ZF set when it is not
 * highlighted, di its variant. An item showing its secret boat reads as
 * plain and as its own boat. In place of 0x18c18c's 8 bytes, called. */
void hb_item_read(void);
__asm__(".text\n"
        ".globl _hb_item_read\n"
        "_hb_item_read:\n"
        "    xorl %edi, %edi\n"
        "    cmpb $0, -0x4d(%esi)\n"
        "    jne 1f\n"
        "    cmpb $0, -0x4f(%esi)\n"
        "    ret\n"
        "1:  cmpl %edi, %edi\n"
        "    ret\n");

static int hook_item_read(void)
{
    static const uint8_t want[8] = { 0x38, 0x5e, 0xb1, 0x66, 0x0f, 0xb6, 0x7e,
                                     0xb3 };
    uint8_t b[8];
    int32_t rel;

    if (!peek(SITE_ITEM_HL, b, 8) || memcmp(b, want, 8))
        return 0;
    rel = (int32_t)((intptr_t)hb_item_read - (intptr_t)(SITE_ITEM_HL + 5));
    b[0] = 0xE8;
    memcpy(b + 1, &rel, 4);
    b[5] = b[6] = b[7] = 0x90;
    if (!poke(SITE_ITEM_HL, b, 8))
        return 0;
    FlushInstructionCache(GetCurrentProcess(), (LPCVOID)(uintptr_t)SITE_ITEM_HL,
                          8);
    return 1;
}

static int call_to(uint32_t site, uint32_t target)
{
    uint8_t b[5];
    int32_t rel;

    if (!peek(site, b, 5) || b[0] != 0xE8)
        return 0;
    memcpy(&rel, b + 1, 4);
    return (uint32_t)((int32_t)site + 5 + rel) == target;
}

/* The countdown's two digits, for either screen's row. */
static int s_cd_hooked;

void hydro_boats_hook_countdown(void)
{
    if (s_cd_hooked)
        return;
    s_cd_hooked = -1;
    if (call_to(SITE_TENS, FN_DRAW_ORTHO) && call_to(SITE_ONES, FN_DRAW_ORTHO) &&
        patch_call(SITE_TENS, (void *)countdown_tens) &&
        patch_call(SITE_ONES, (void *)countdown_ones))
        s_cd_hooked = 1;
}

static void hook(void)
{
    if (s_hooked)
        return;
    hydro_boats_hook_countdown();
    if (s_cd_hooked < 0 || !call_to(SITE_TOP, FN_TOP) ||
        !hook_item_read() || !hook_end()) {
        s_hooked = -1;
        LOGW("bonus_boats: the countdown's calls are not where expected; "
             "no BONUS row is drawn");
        return;
    }
    if (patch_call(SITE_TOP, (void *)boat_top))
        s_hooked = 1;
    else
        s_hooked = -1;
}

void hydro_boats_frame(void)
{
    static const float open_lo = -100.0f, open_hi = 100.0f;
    float steer = 0.0f, w = (TRAVEL_HI - TRAVEL_LO) / SLOTS;
    unsigned k;
    int slot;

    if (!on() || !boat_select_up()) {
        if (s_active)
            LOGI("bonus_boats: the boat select is down");
        s_active = 0;
        s_slot = -1;
        s_cand = -1;
        return;
    }
    hook();
    /* The game's own stepping held still: every band the whole wheel. */
    for (k = 0; k < BOAT_COUNT; k++) {
        poke(item(k) + 0x44, &open_lo, 4);
        poke(item(k) + 0x48, &open_hi, 4);
    }
    if (!peek_u32(SEL_ENABLE)) {
        s_active = 1;                   /* chosen: the wheel moves nothing  */
        return;
    }
    peek(STEER, &steer, 4);
    if (!s_active) {
        uint32_t cur = peek_u32(BOAT_CUR);

        s_active = 1;
        /* Where the game put it: its item, or that item's secret boat. */
        s_slot = 4;
        if (cur >= BOAT_ITEMS) {
            unsigned ci = (cur - BOAT_ITEMS) / BOAT_STRIDE;
            uint8_t cv = 0;
            int c;

            peek(cur + 3, &cv, 1);
            for (c = 0; c < SLOTS; c++) {
                unsigned kk;
                int v;

                slot_boat(c, &kk, &v);
                if (kk == ci && v == cv)
                    s_slot = c;
            }
        }
        LOGI("bonus_boats: the boat select is up, 13 slots (slot %d)", s_slot);
    }
    if (s_slot >= 0 && steer >= slot_lo(s_slot) - HYST &&
        steer < slot_lo(s_slot + 1) + HYST) {
        s_cand = s_slot;
        return;
    }
    slot = (int)((steer - TRAVEL_LO) / w);
    if (slot < 0) slot = 0;
    if (slot >= SLOTS) slot = SLOTS - 1;
    /* Taken once the wheel stays: a jump round from one end to the other
     * passes every slot between, and selects none of them. */
    if (slot != s_cand) {
        s_cand = slot;
        s_cand_since = GetTickCount();
        return;
    }
    if (slot != s_slot && GetTickCount() - s_cand_since >= DWELL_MS)
        select_slot(slot);
}
