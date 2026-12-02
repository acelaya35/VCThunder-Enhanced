/* tweak_menu.c -- F11: the enhancements' values, changed as the game runs.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * F11 opens a menu over the picture's top left: Up and Down choose a row,
 * Left and Right change it (held, they repeat), Enter on "Save" writes the
 * values to vcthunder.ini's [graphics], and F11 or Escape closes it. Each
 * change goes to the renderer at once (vglSetOption); what draws through
 * the renderer's layer cannot start in a game that began without the layer,
 * and says "restart" instead. While the menu is open the keyboard is its
 * own: the game sees every key up (io_host_grab_keys).
 *
 * The picture is drawn here with GDI, white text on black read as the
 * text's coverage, and handed to the renderer premultiplied
 * (vglMenuImage), which lays it over each presented frame.
 */
#include "vcthunder.h"
#include "io.h"
#include "ini_doc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The renderer's ids (renderer/win32/gpu.c, vglSetOption). */
enum {
    OPT_BLOOM, OPT_GRADE, OPT_CRT, OPT_AO, OPT_SHAFTS, OPT_SPEED_BLUR,
    OPT_MATERIAL, OPT_WATER, OPT_WATER_RED, OPT_WATER_GREEN, OPT_WATER_BLUE,
    OPT_WATER_CLARITY, OPT_PROPS, OPT_PROP_SIZE0,
    OPT_LIGHTS = OPT_PROP_SIZE0 + 8, OPT_RT, OPT_ANISOTROPY, OPT_FOG, OPT_AA,
    OPT_LIGHT_STRENGTH, OPT_RT_AMBIENT, OPT_LIGHT_RADIUS
};

enum { T_HEAD, T_BOOL, T_ENUM, T_NUM, T_POW2, T_SAVE, T_REVERT };
enum { F_NONE, F_INT, F_UINT, F_STR };

typedef struct {
    int type;
    const char *label;
    const char *key;                    /* [graphics]                       */
    int opt;
    int lo, hi, step;
    const char *choices;                /* T_ENUM: "off|subtle|strong"      */
    int ftype;
    void *field;                        /* in g_cfg                         */
    size_t fsize;
    int value, saved, restart;
} item_t;

#define FIELD_I(f)  F_INT, &g_cfg.f, 0
#define FIELD_U(f)  F_UINT, &g_cfg.f, 0
#define FIELD_S(f)  F_STR, g_cfg.f, sizeof g_cfg.f

static item_t s_items[] = {
    { T_HEAD, "Lighting", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL, 0, 0, 0, 0 },
    { T_BOOL, "Path Tracing", "traced_shadows", OPT_RT, 0, 1, 1, NULL,
      FIELD_I(traced_shadows), 0, 0, 0 },
    { T_NUM, "Ambient light", "rt_ambient", OPT_RT_AMBIENT, 0, 300, 10, NULL,
      FIELD_U(rt_ambient), 0, 0, 0 },
    { T_BOOL, "Glowing lights", "glowing_lights", OPT_LIGHTS, 0, 1, 1, NULL,
      FIELD_I(glowing_lights), 0, 0, 0 },
    { T_NUM, "Light strength", "light_strength", OPT_LIGHT_STRENGTH, 0, 300,
      10, NULL, FIELD_U(light_strength), 0, 0, 0 },
    { T_NUM, "Light radius", "light_radius", OPT_LIGHT_RADIUS, 25, 300, 5,
      NULL, FIELD_U(light_radius), 0, 0, 0 },
    { T_BOOL, "Material lighting", "material_lighting", OPT_MATERIAL, 0, 1, 1,
      NULL, FIELD_I(material_lighting), 0, 0, 0 },
    { T_BOOL, "Ambient occlusion", "ambient_occlusion", OPT_AO, 0, 1, 1, NULL,
      FIELD_I(ambient_occlusion), 0, 0, 0 },
    { T_ENUM, "Sun shafts", "sun_shafts", OPT_SHAFTS, 0, 2, 1,
      "off|subtle|strong", FIELD_S(sun_shafts), 0, 0, 0 },
    { T_HEAD, "Picture", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL, 0, 0, 0, 0 },
    { T_BOOL, "Anti-aliasing", "anti_aliasing", OPT_AA, 0, 1, 1, NULL,
      FIELD_I(anti_aliasing), 0, 0, 0 },
    { T_ENUM, "Bloom", "bloom", OPT_BLOOM, 0, 3, 1,
      "off|subtle|normal|strong", FIELD_S(bloom), 0, 0, 0 },
    { T_ENUM, "Colour grading", "colour_grading", OPT_GRADE, 0, 3, 1,
      "off|vivid|warm|cool", FIELD_S(colour_grading), 0, 0, 0 },
    { T_ENUM, "CRT effect", "crt", OPT_CRT, 0, 2, 1, "off|scanlines|full",
      FIELD_S(crt), 0, 0, 0 },
    { T_POW2, "Anisotropy", "anisotropy", OPT_ANISOTROPY, 1, 16, 1, NULL,
      FIELD_U(anisotropy), 0, 0, 0 },
    { T_NUM, "Fog distance", "fog_distance", OPT_FOG, 100, 300, 10, NULL,
      FIELD_U(fog_distance), 0, 0, 0 },
    { T_HEAD, "Water", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL, 0, 0, 0, 0 },
    { T_BOOL, "Enhanced Water", "water_effects", OPT_WATER, 0, 1, 1, NULL,
      FIELD_I(water_effects), 0, 0, 0 },
    { T_NUM, "Water red", "water_red", OPT_WATER_RED, 50, 150, 5, NULL,
      FIELD_U(water_red), 0, 0, 0 },
    { T_NUM, "Water green", "water_green", OPT_WATER_GREEN, 50, 150, 5, NULL,
      FIELD_U(water_green), 0, 0, 0 },
    { T_NUM, "Water blue", "water_blue", OPT_WATER_BLUE, 50, 150, 5, NULL,
      FIELD_U(water_blue), 0, 0, 0 },
    { T_NUM, "Water opacity", "water_opacity", OPT_WATER_CLARITY, 40, 400, 5,
      NULL, FIELD_U(water_opacity), 0, 0, 0 },
    { T_HEAD, "Props", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL, 0, 0, 0, 0 },
    { T_NUM, "Prop density", "prop_density", OPT_PROPS, 0, 200, 10, NULL,
      FIELD_U(prop_density), 0, 0, 0 },
    { T_NUM, "Tree scale", "prop_tree_scale", OPT_PROP_SIZE0 + 0, 25, 300, 5,
      NULL, FIELD_U(prop_tree_scale), 0, 0, 0 },
    { T_NUM, "Tree size variation", "prop_tree_variation", OPT_PROP_SIZE0 + 1,
      0, 90, 1, NULL, FIELD_U(prop_tree_variation), 0, 0, 0 },
    { T_NUM, "Ground cover scale", "prop_cover_scale", OPT_PROP_SIZE0 + 2, 25,
      300, 5, NULL, FIELD_U(prop_cover_scale), 0, 0, 0 },
    { T_NUM, "Ground cover variation", "prop_cover_variation",
      OPT_PROP_SIZE0 + 3, 0, 90, 1, NULL, FIELD_U(prop_cover_variation),
      0, 0, 0 },
    { T_NUM, "Boulder scale", "prop_boulder_scale", OPT_PROP_SIZE0 + 4, 25,
      300, 5, NULL, FIELD_U(prop_boulder_scale), 0, 0, 0 },
    { T_NUM, "Boulder size variation", "prop_boulder_variation",
      OPT_PROP_SIZE0 + 5, 0, 90, 1, NULL, FIELD_U(prop_boulder_variation),
      0, 0, 0 },
    { T_NUM, "Vine scale", "prop_vine_scale", OPT_PROP_SIZE0 + 6, 25, 300, 5,
      NULL, FIELD_U(prop_vine_scale), 0, 0, 0 },
    { T_NUM, "Vine size variation", "prop_vine_variation", OPT_PROP_SIZE0 + 7,
      0, 90, 1, NULL, FIELD_U(prop_vine_variation), 0, 0, 0 },
    { T_HEAD, "", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL, 0, 0, 0, 0 },
    { T_SAVE, "Save to vcthunder.ini", NULL, 0, 0, 0, 0, NULL, F_NONE, NULL,
      0, 0, 0, 0 },
    { T_REVERT, "Undo changes since the last save", NULL, 0, 0, 0, 0, NULL,
      F_NONE, NULL, 0, 0, 0, 0 },
};
#define N_ITEMS ((int)(sizeof s_items / sizeof s_items[0]))

typedef int (__stdcall *set_option_fn)(int, int);
typedef void (__stdcall *menu_image_fn)(int, int, const void *);
typedef void (__stdcall *vanilla_fn)(int);

static set_option_fn s_set;
static menu_image_fn s_image;
static int s_open, s_sel, s_top, s_looked, s_escape_held;
static char s_status[200];

/* The picture: its size at 1x, and its rows. */
#define MENU_W     460
#define ROW_H      24
#define VISIBLE    22
#define MENU_TOP   40                   /* the title's band                 */
#define MENU_FOOT  44                   /* the keys' band                   */
#define MENU_H     (MENU_TOP + VISIBLE * ROW_H + MENU_FOOT)

static int choice_count(const char *c)
{
    int n = 1;

    for (; *c; c++)
        if (*c == '|')
            n++;
    return n;
}

static void choice_name(const char *c, int i, char *out, size_t cap)
{
    size_t n = 0;

    while (i > 0 && *c) {
        if (*c++ == '|')
            i--;
    }
    while (*c && *c != '|' && n + 1 < cap)
        out[n++] = *c++;
    out[n] = 0;
}

static int choice_index(const char *c, const char *name)
{
    char buf[32];
    int i, n = choice_count(c);

    for (i = 0; i < n; i++) {
        choice_name(c, i, buf, sizeof buf);
        if (!_stricmp(buf, name))
            return i;
    }
    return 0;
}

static int field_get(const item_t *it)
{
    switch (it->ftype) {
    case F_INT: return *(const int *)it->field;
    case F_UINT: return (int)*(const unsigned *)it->field;
    case F_STR: return choice_index(it->choices, (const char *)it->field);
    }
    return 0;
}

static void field_put(item_t *it)
{
    switch (it->ftype) {
    case F_INT: *(int *)it->field = it->value; break;
    case F_UINT: *(unsigned *)it->field = (unsigned)it->value; break;
    case F_STR:
        choice_name(it->choices, it->value, (char *)it->field, it->fsize);
        break;
    }
}

/* What the renderer takes for the item's value. */
static int renderer_value(const item_t *it)
{
    if (it->opt == OPT_WATER_CLARITY)   /* opacity's inverse */
        return (10000 + it->value / 2) / (it->value ? it->value : 100);
    return it->value;
}

static void apply(item_t *it)
{
    field_put(it);
    if (s_set)
        it->restart = !s_set(it->opt, renderer_value(it));
}

static void value_text(const item_t *it, char *out, size_t cap)
{
    switch (it->type) {
    case T_BOOL: snprintf(out, cap, "%s", it->value ? "On" : "Off"); break;
    case T_ENUM: {
        char n[32];

        choice_name(it->choices, it->value, n, sizeof n);
        if (n[0] >= 'a' && n[0] <= 'z')
            n[0] = (char)(n[0] - 'a' + 'A');
        snprintf(out, cap, "%s", n);
        break;
    }
    case T_POW2:
        if (it->value <= 1) snprintf(out, cap, "Off");
        else snprintf(out, cap, "%dx", it->value);
        break;
    case T_NUM: snprintf(out, cap, "%d%%", it->value); break;
    default: out[0] = 0; break;
    }
    if (it->restart && cap > 12)
        strncat(out, "  (restart)", cap - strlen(out) - 1);
}

static int selectable(int i)
{
    return s_items[i].type != T_HEAD;
}

/* ---- the picture -------------------------------------------------------- */

static void draw(void)
{
    static uint8_t *rgba;
    BITMAPINFO bi;
    HDC dc;
    HBITMAP bmp, old_bmp;
    HFONT font, bold, old_font;
    uint8_t *bits = NULL;
    int row, x, y;
    /* Each pixel's row in the list, -1 the title, -2 the foot. */
    static int kind_of_row[VISIBLE];

    if (!s_image)
        return;
    if (!rgba && !(rgba = (uint8_t *)malloc((size_t)MENU_W * MENU_H * 4)))
        return;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = MENU_W;
    bi.bmiHeader.biHeight = -MENU_H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dc = CreateCompatibleDC(NULL);
    if (!dc)
        return;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(dc);
        return;
    }
    old_bmp = (HBITMAP)SelectObject(dc, bmp);
    memset(bits, 0, (size_t)MENU_W * MENU_H * 4);
    font = CreateFontA(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, "Segoe UI");
    bold = CreateFontA(-17, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, "Segoe UI");
    old_font = (HFONT)SelectObject(dc, bold);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    {
        RECT r = { 16, 0, MENU_W - 16, MENU_TOP };

        DrawTextA(dc, "Enhancements", -1, &r,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, font);
        DrawTextA(dc, "F11 to close", -1, &r,
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    for (row = 0; row < VISIBLE; row++) {
        int i = s_top + row;
        RECT r;
        char v[48];

        kind_of_row[row] = 0;
        if (i >= N_ITEMS)
            continue;
        r.left = s_items[i].type == T_HEAD ? 16 : 28;
        r.right = MENU_W - 16;
        r.top = MENU_TOP + row * ROW_H;
        r.bottom = r.top + ROW_H;
        SelectObject(dc, s_items[i].type == T_HEAD ? bold : font);
        DrawTextA(dc, s_items[i].label, -1, &r,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        value_text(&s_items[i], v, sizeof v);
        if (v[0])
            DrawTextA(dc, v, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        kind_of_row[row] = s_items[i].type == T_HEAD ? 1
                         : i == s_sel ? 2 : s_items[i].restart ? 3 : 0;
    }
    SelectObject(dc, font);
    {
        RECT r = { 16, MENU_H - MENU_FOOT, MENU_W - 16, MENU_H - 20 };
        RECT r2 = { 16, MENU_H - 22, MENU_W - 16, MENU_H - 2 };

        DrawTextA(dc, "Up/Down choose    Left/Right change    Esc closes",
                  -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawTextA(dc, s_status, -1, &r2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    GdiFlush();
    /* Coverage to colour, over the panel, premultiplied. */
    for (y = 0; y < MENU_H; y++) {
        int lr = y >= MENU_TOP && y < MENU_TOP + VISIBLE * ROW_H
                 ? (y - MENU_TOP) / ROW_H : -1;
        int k = lr >= 0 ? kind_of_row[lr] : (y < MENU_TOP ? 4 : 5);
        float bg[3] = { 0.06f, 0.08f, 0.11f }, ba = 0.82f, tc[3];

        if (k == 2) {
            bg[0] = 0.20f; bg[1] = 0.26f; bg[2] = 0.36f; ba = 0.92f;
        }
        if (k == 4) {
            bg[0] = 0.10f; bg[1] = 0.14f; bg[2] = 0.20f; ba = 0.9f;
        }
        switch (k) {
        case 1: tc[0] = 0.55f; tc[1] = 0.80f; tc[2] = 1.00f; break;
        case 2: tc[0] = 1.00f; tc[1] = 0.86f; tc[2] = 0.40f; break;
        case 3: tc[0] = 1.00f; tc[1] = 0.62f; tc[2] = 0.45f; break;
        case 5: tc[0] = 0.70f; tc[1] = 0.74f; tc[2] = 0.80f; break;
        default: tc[0] = 0.92f; tc[1] = 0.94f; tc[2] = 0.96f; break;
        }
        for (x = 0; x < MENU_W; x++) {
            const uint8_t *s = bits + ((size_t)y * MENU_W + x) * 4;
            uint8_t *d = rgba + ((size_t)y * MENU_W + x) * 4;
            int m = s[0] > s[1] ? s[0] : s[1];
            float cov = (float)(m > s[2] ? m : s[2]) / 255.0f;
            float a = cov + ba * (1.0f - cov);
            int c;

            for (c = 0; c < 3; c++)
                d[c] = (uint8_t)((tc[c] * cov + bg[c] * ba * (1.0f - cov)) *
                                 255.0f + 0.5f);
            d[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    SelectObject(dc, old_font);
    SelectObject(dc, old_bmp);
    DeleteObject(font);
    DeleteObject(bold);
    DeleteObject(bmp);
    DeleteDC(dc);
    s_image(MENU_W, MENU_H, rgba);
}

/* ---- the keys ----------------------------------------------------------- */

static int raw_down(int vk)
{
    return (GetAsyncKeyState(vk) & 0x8000) != 0 && window_input_focused();
}

/* A press, and while held, again after 350 ms and every 45 ms. */
static int pressed(int vk, int slot)
{
    static int down[8];
    static DWORD next[8];
    DWORD now = GetTickCount();
    int d = raw_down(vk);

    if (!d) {
        down[slot] = 0;
        return 0;
    }
    if (!down[slot]) {
        down[slot] = 1;
        next[slot] = now + 350;
        return 1;
    }
    if ((LONG)(now - next[slot]) >= 0) {
        next[slot] = now + 45;
        return 1;
    }
    return 0;
}

static void change(item_t *it, int dir)
{
    int v = it->value;

    switch (it->type) {
    case T_BOOL: v = !v; break;
    case T_ENUM: {
        int n = choice_count(it->choices);

        v = (v + dir + n) % n;
        break;
    }
    case T_POW2:
        v = dir > 0 ? (v < 2 ? 2 : v * 2) : v / 2;
        if (v < 1) v = 1;
        if (v > 16) v = 16;
        break;
    case T_NUM:
        v += dir * it->step;
        if (v < it->lo) v = it->lo;
        if (v > it->hi) v = it->hi;
        break;
    default:
        return;
    }
    if (v == it->value)
        return;
    it->value = v;
    apply(it);
    s_status[0] = 0;
}

static void save(void)
{
    ini_doc_t doc;
    char why[160];
    int i, ok;

    memset(&doc, 0, sizeof doc);
    if (!ini_doc_load(&doc, "vcthunder.ini")) {
        snprintf(s_status, sizeof s_status, "vcthunder.ini could not be read");
        return;
    }
    ok = 1;
    for (i = 0; i < N_ITEMS && ok; i++) {
        item_t *it = &s_items[i];
        char v[32];

        if (!it->key)
            continue;
        switch (it->type) {
        case T_BOOL: snprintf(v, sizeof v, "%s", it->value ? "true" : "false"); break;
        case T_ENUM: choice_name(it->choices, it->value, v, sizeof v); break;
        default: snprintf(v, sizeof v, "%d", it->value); break;
        }
        ok = ini_doc_set(&doc, "graphics", it->key, v);
    }
    why[0] = 0;
    if (ok)
        ok = ini_doc_save(&doc, why, sizeof why);
    ini_doc_free(&doc);
    if (ok) {
        for (i = 0; i < N_ITEMS; i++)
            s_items[i].saved = s_items[i].value;
        snprintf(s_status, sizeof s_status, "Saved to vcthunder.ini");
        LOGI("graphics: F11 menu: saved to vcthunder.ini");
    } else {
        snprintf(s_status, sizeof s_status, "Not saved: %s",
                 why[0] ? why : "vcthunder.ini could not be written");
        LOGW("graphics: F11 menu: not saved (%s)", why);
    }
}

static void revert(void)
{
    int i;

    for (i = 0; i < N_ITEMS; i++)
        if (s_items[i].key && s_items[i].value != s_items[i].saved) {
            s_items[i].value = s_items[i].saved;
            apply(&s_items[i]);
        }
    snprintf(s_status, sizeof s_status, "Back to the saved values");
}

static void open_menu(HMODULE glide)
{
    int i;

    if (!s_looked) {
        s_looked = 1;
        if (glide) {
            s_set = (set_option_fn)(void *)GetProcAddress(glide, "vglSetOption@8");
            s_image = (menu_image_fn)(void *)GetProcAddress(glide,
                                                           "vglMenuImage@12");
        }
    }
    if (!s_set || !s_image) {
        LOGI("graphics: F11: the in-game menu needs the GPU renderer");
        return;
    }
    /* F12's plain game ends here: the menu changes the enhanced one. */
    glide_vanilla_off();
    for (i = 0; i < N_ITEMS; i++) {
        if (!s_items[i].key)
            continue;
        s_items[i].value = field_get(&s_items[i]);
        if (s_items[i].type == T_POW2 && s_items[i].value < 1)
            s_items[i].value = 1;
    }
    /* What the game started with is what "undo" goes back to, until a
     * save. */
    {
        static int first = 1;

        if (first) {
            for (i = 0; i < N_ITEMS; i++)
                s_items[i].saved = s_items[i].value;
            first = 0;
        }
    }
    if (!selectable(s_sel))
        s_sel = 1;
    s_open = 1;
    s_status[0] = 0;
    io_host_grab_keys(1);
    LOGI("graphics: F11: the enhancements menu is open");
    draw();
}

static void close_menu(void)
{
    s_open = 0;
    io_host_grab_keys(0);
    if (s_image)
        s_image(0, 0, NULL);
    LOGI("graphics: F11: the enhancements menu is closed");
}

int tweak_menu_holds_escape(void)
{
    if (s_escape_held && !(GetAsyncKeyState(VK_ESCAPE) & 0x8000))
        s_escape_held = 0;
    return s_open || s_escape_held;
}

void tweak_menu_frame(HMODULE glide)
{
    static int f11;
    int d = raw_down(VK_F11), dirty = 0;

    if (d && !f11) {
        if (s_open)
            close_menu();
        else
            open_menu(glide);
    }
    f11 = d;
    if (!s_open)
        return;
    if (raw_down(VK_ESCAPE)) {
        s_escape_held = 1;
        close_menu();
        return;
    }
    if (pressed(VK_UP, 0)) {
        int i = s_sel;

        do i = (i - 1 + N_ITEMS) % N_ITEMS; while (!selectable(i));
        s_sel = i;
        dirty = 1;
    }
    if (pressed(VK_DOWN, 1)) {
        int i = s_sel;

        do i = (i + 1) % N_ITEMS; while (!selectable(i));
        s_sel = i;
        dirty = 1;
    }
    if (pressed(VK_LEFT, 2)) {
        change(&s_items[s_sel], -1);
        dirty = 1;
    }
    if (pressed(VK_RIGHT, 3)) {
        change(&s_items[s_sel], 1);
        dirty = 1;
    }
    if (pressed(VK_RETURN, 4)) {
        if (s_items[s_sel].type == T_REVERT)
            revert();
        else if (s_items[s_sel].type == T_SAVE)
            save();
        else if (s_items[s_sel].type == T_BOOL || s_items[s_sel].type == T_ENUM)
            change(&s_items[s_sel], 1);
        dirty = 1;
    }
    if (dirty) {
        /* The chosen row in view, with its heading where there is room. */
        if (s_sel - 1 < s_top)
            s_top = s_sel - 1 < 0 ? 0 : s_sel - 1;
        if (s_sel >= s_top + VISIBLE)
            s_top = s_sel - VISIBLE + 1;
        if (s_top > N_ITEMS - VISIBLE)
            s_top = N_ITEMS - VISIBLE < 0 ? 0 : N_ITEMS - VISIBLE;
        draw();
    }
}
