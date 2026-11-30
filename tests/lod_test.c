/* lod_test.c -- lod.c's level choice against the game's own walk.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * lod_choose() is what both titles' _mesh3d_DetermineLod compute, with every
 * threshold scaled. It runs here on chains built in memory with each title's
 * layout: no game data, no patching. The cases are the walk's edges -- an
 * exact threshold, a lone mesh, a NaN distance -- and the two places the
 * titles differ: which level holds the threshold, and Hydro's inline walk.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../src/lod.c"

/* What lod.c links against, and none of it runs here. */
const game_profile_t *g_game;
log_level_t g_log_level = LOG_ERR;
void log_printf(log_level_t level, const char *fmt, ...)
{
    (void)level; (void)fmt;
}
void patch_jmp(uint32_t va, const void *target) { (void)va; (void)target; }
int game_require(const char *subsystem, const char *what, uint32_t va)
{
    (void)subsystem; (void)what;
    return va != 0;
}

static int s_failures, s_checks;

static void check(int ok, const char *what)
{
    s_checks++;
    if (!ok) {
        printf("  FAIL: %s\n", what);
        s_failures++;
    }
}

/* Three levels, a -> b -> c, each holding its threshold where `lay` reads it:
 * the switch to b at 10 units, to c at 20, so 100 and 400 squared. */
static uint8_t s_mesh[3][0x100], s_xfm[0x60];

static const lod_layout_t *layout(const char *id)
{
    unsigned i;

    for (i = 0; i < sizeof k_layouts / sizeof k_layouts[0]; i++)
        if (!strcmp(k_layouts[i].id, id))
            return &k_layouts[i];
    return NULL;
}

static void chain(const lod_layout_t *lay, int levels)
{
    static const float th[2] = { 100.0f, 400.0f };
    int i;

    memset(s_mesh, 0, sizeof s_mesh);
    for (i = 0; i + 1 < levels; i++) {
        const uint8_t *next = s_mesh[i + 1];

        memcpy(s_mesh[i] + lay->next_off, &next, sizeof next);
        memcpy(s_mesh[lay->thresh_on_next ? i + 1 : i] + lay->thresh_off,
               &th[i], sizeof th[i]);
    }
}

static void at(float x, float y, float z)
{
    float t[3] = { x, y, z };

    memcpy(s_xfm + 0x54, t, sizeof t);
}

static int chosen(const lod_layout_t *lay, float pct, int force,
                  uint32_t *level)
{
    float s = pct / 100.0f;
    const uint8_t *m = lod_choose(s_mesh[0], lay, s_xfm, 1.0f / (s * s),
                                  force, level);
    int i;

    for (i = 0; i < 3; i++)
        if (m == s_mesh[i])
            return i;
    return -1;
}

static void title(const char *id)
{
    const lod_layout_t *lay = layout(id);
    char what[128];
    uint32_t level = 99;

    if (!lay) {
        check(0, "a layout exists for each title");
        return;
    }
    chain(lay, 3);

    at(5.0f, 0.0f, 0.0f);
    check(chosen(lay, 100, 0, &level) == 0 && level == 0,
          (snprintf(what, sizeof what, "%s: near keeps the first level", id),
           what));
    at(0.0f, 15.0f, 0.0f);
    check(chosen(lay, 100, 0, &level) == 1 && level == 1,
          (snprintf(what, sizeof what, "%s: past the first switch, the second",
                    id), what));
    at(0.0f, 0.0f, 30.0f);
    check(chosen(lay, 100, 0, &level) == 2 && level == 2,
          (snprintf(what, sizeof what, "%s: past both, the coarsest", id),
           what));
    at(6.0f, 8.0f, 0.0f);                       /* 100 squared, exactly */
    check(chosen(lay, 100, 0, NULL) == 0,
          (snprintf(what, sizeof what, "%s: exactly at a threshold stays, as "
                    "the game's strict compare does", id), what));

    at(0.0f, 0.0f, 30.0f);
    check(chosen(lay, 200, 0, &level) == 1 && level == 1,
          (snprintf(what, sizeof what, "%s: at 200%% a 30-unit mesh is only "
                    "past the first switch, now at 20", id), what));
    check(chosen(lay, 400, 0, NULL) == 0,
          (snprintf(what, sizeof what, "%s: at 400%% it keeps the first", id),
           what));
    check(chosen(lay, 100, 1, &level) == 0 && level == 0,
          (snprintf(what, sizeof what, "%s: Max keeps the first however far",
                    id), what));

    at(NAN, 0.0f, 0.0f);
    check(chosen(lay, 100, 0, NULL) == 2,
          (snprintf(what, sizeof what, "%s: a NaN distance walks to the "
                    "coarsest, as C0 does for unordered", id), what));

    chain(lay, 1);
    at(0.0f, 0.0f, 1000.0f);
    check(chosen(lay, 100, 0, &level) == 0 && level == 0,
          (snprintf(what, sizeof what, "%s: a mesh with no levels is drawn "
                    "as itself", id), what));
}

int main(void)
{
    title("hydro");
    title("offroad");
    check(layout("hydro") && layout("hydro")->inline_walk &&
          layout("offroad") && !layout("offroad")->inline_walk,
          "only Hydro's DrawWithLod repeats the walk");
    if (s_failures) {
        printf("lod-test: %d of %d checks FAILED\n", s_failures, s_checks);
        return 1;
    }
    printf("lod-test: %d checks, all passed\n", s_checks);
    return 0;
}
