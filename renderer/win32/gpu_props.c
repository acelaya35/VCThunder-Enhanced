/* gpu_props.c -- [graphics] prop_density: where the GPU backend's props stand.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The props (palm trees and bushes on grass, boulders on sand, hanging vines
 * on rock) are placed on the ground the game draws: each grass, sand or rock
 * triangle, rebuilt in the world from the game's camera (gpu.c), is laid
 * over a grid fixed in the world, and each grid cell's one random point that
 * falls inside the triangle is a prop. The same cell gives the same prop
 * whichever triangle shows it and on whatever frame, so the props neither
 * move nor flicker; a cache keeps them while they are near, also when their
 * own ground is off the screen, and gpu.c draws them, instanced, each frame.
 *
 * Nothing here touches the GPU.
 */
#include "gpu_int.h"

#include <math.h>
#include <string.h>

#define PROP_MAX     65536              /* props remembered                 */
#define PROP_HASH    131072             /* its table: a power of two        */
#define PROP_REACH   7500.0f            /* the farthest any kind is placed  */
#define PROP_THIN    1400.0f            /* small props thin out past this   */
#define PROP_NEAR    1800.0f            /* palms nearer this in full detail */
#define PROP_FADE_IN 40u                /* frames a confirmed prop fades in */
#define PROP_FORGET  900u               /* frames unseen before forgetting  */

typedef struct {
    uint64_t key;
    float a[4], b[4];                   /* as drawn: see gpu_int.h          */
    float dist;                         /* camera distance it was placed at */
    float cam0[3];                      /* the camera when it was placed    */
    unsigned seen;                      /* the frame its ground last showed */
    /* Shown only once its ground has put it in the same place from a camera
     * that has moved: some of the game's scenery is drawn with a w of its
     * own scale, and rebuilt in the world it slides along the view as the
     * camera comes on -- a palm on it would rise into the air. Ground that
     * disagrees with itself twice keeps no prop. */
    int confirmed, strikes;
    unsigned confirmed_at;              /* the frame it was                 */
    int hits;                           /* agreeing sightings before        */
    float su;                           /* its size's draw, 0..1            */
} prop_t;

static prop_t s_prop[PROP_MAX];
static int s_nprop;
static int s_hash[PROP_HASH];           /* index + 1; 0 empty               */
static unsigned s_frame, s_ground_frames, s_bare_frames;
static float s_density;                 /* 0 off .. 2                       */
static float s_kscale[PROP_GROUPS], s_kvary[PROP_GROUPS]; /* per kind     */

static const struct {
    int cls;                            /* VGL_MAT_*                        */
    float min_up, max_up;               /* the facing's y, for its slope    */
    float cell, chance;
    float size;                         /* times the shader's own shape;
                                         * each strays from it by the
                                         * settings' variation         */
    float reach;                        /* placed and drawn within this     */
    float thin;                         /* thinning past this, 0 never      */
} k_kind[PROP_GROUPS] = {
    { VGL_MAT_GRASS, 0.85f, 1.01f,  54.0f, 0.70f, 5.52f, 7500.0f,   0.0f }, /* palms */
    { VGL_MAT_GRASS, 0.75f, 1.01f,  11.0f, 0.60f, 2.05f, 7500.0f, 1400.0f }, /* bushes */
    { VGL_MAT_SAND,  0.70f, 1.01f,  16.0f, 0.22f, 2.325f, 7500.0f, 1400.0f }, /* boulders */
    { VGL_MAT_ROCK, -0.55f, 0.55f,  22.0f, 0.45f, 7.6875f, 7500.0f,  0.0f }, /* vines */
    { VGL_MAT_GRASS, 0.70f, 1.01f,   6.0f, 0.90f, 12.6f, 2000.0f, 500.0f }, /* ground cover */
};

/* Where the water has been seen: a set of world cells (x and z), for the
 * palm trees' clearance from it, which their size needs -- a palm on the
 * waterline leans over the course, its trunk in the camera's way. */
#define WATER_CELL   30.0f
#define WATER_SLOTS  32768
#define PALM_CLEAR   2                  /* cells kept clear around a palm   */
static uint64_t s_water[WATER_SLOTS];   /* key + 1; 0 empty                 */
static int s_nwater;

static uint64_t mix64(uint64_t x);

static uint64_t water_key(int i, int j)
{
    return ((uint64_t)(uint32_t)i << 32 | (uint32_t)j) + 1u;
}

static void water_mark(int i, int j)
{
    uint64_t key = water_key(i, j);
    unsigned slot = (unsigned)mix64(key) & (WATER_SLOTS - 1);

    if (s_nwater >= WATER_SLOTS / 2)
        return;
    while (s_water[slot]) {
        if (s_water[slot] == key)
            return;
        slot = (slot + 1) & (WATER_SLOTS - 1);
    }
    s_water[slot] = key;
    s_nwater++;
}

static int water_at(int i, int j)
{
    uint64_t key = water_key(i, j);
    unsigned slot = (unsigned)mix64(key) & (WATER_SLOTS - 1);

    while (s_water[slot]) {
        if (s_water[slot] == key)
            return 1;
        slot = (slot + 1) & (WATER_SLOTS - 1);
    }
    return 0;
}

static int near_water(const float p[3])
{
    int i0 = (int)floorf(p[0] / WATER_CELL), j0 = (int)floorf(p[2] / WATER_CELL);
    int i, j;

    for (j = -PALM_CLEAR; j <= PALM_CLEAR; j++)
        for (i = -PALM_CLEAR; i <= PALM_CLEAR; i++)
            if (water_at(i0 + i, j0 + j))
                return 1;
    return 0;
}

/* A water triangle, its corners in the world: the cells it covers. */
void props_water(const float P[3][3])
{
    float u0, u1, v0, v1, det;
    int i0, i1, j0, j1, i, j, k;

    if (s_density <= 0.0f)
        return;
    u0 = fminf(P[0][0], fminf(P[1][0], P[2][0]));
    u1 = fmaxf(P[0][0], fmaxf(P[1][0], P[2][0]));
    v0 = fminf(P[0][2], fminf(P[1][2], P[2][2]));
    v1 = fmaxf(P[0][2], fmaxf(P[1][2], P[2][2]));
    for (k = 0; k < 3; k++)
        water_mark((int)floorf(P[k][0] / WATER_CELL),
                   (int)floorf(P[k][2] / WATER_CELL));
    i0 = (int)floorf(u0 / WATER_CELL); i1 = (int)floorf(u1 / WATER_CELL);
    j0 = (int)floorf(v0 / WATER_CELL); j1 = (int)floorf(v1 / WATER_CELL);
    if ((i1 - i0 + 1) * (j1 - j0 + 1) > 256)
        return;
    det = (P[1][0] - P[0][0]) * (P[2][2] - P[0][2]) -
          (P[2][0] - P[0][0]) * (P[1][2] - P[0][2]);
    if (fabsf(det) < 1.0e-6f)
        return;
    for (j = j0; j <= j1; j++)
        for (i = i0; i <= i1; i++) {
            float u = ((float)i + 0.5f) * WATER_CELL;
            float v = ((float)j + 0.5f) * WATER_CELL;
            float w1 = ((u - P[0][0]) * (P[2][2] - P[0][2]) -
                        (P[2][0] - P[0][0]) * (v - P[0][2])) / det;
            float w2 = ((P[1][0] - P[0][0]) * (v - P[0][2]) -
                        (u - P[0][0]) * (P[1][2] - P[0][2])) / det;

            if (w1 >= 0.0f && w2 >= 0.0f && w1 + w2 <= 1.0f)
                water_mark(i, j);
        }
}

static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}

static float unit(uint64_t h, int shift)
{
    return (float)((h >> shift) & 0xffffu) / 65536.0f;
}

static void rehash(void)
{
    int i;

    memset(s_hash, 0, sizeof s_hash);
    for (i = 0; i < s_nprop; i++) {
        unsigned slot = (unsigned)mix64(s_prop[i].key) & (PROP_HASH - 1);

        while (s_hash[slot])
            slot = (slot + 1) & (PROP_HASH - 1);
        s_hash[slot] = i + 1;
    }
}

/* A prop's size, from its kind's group and its draw u. */
static float prop_size(int k, float u)
{
    return (1.0f + s_kvary[k] * (2.0f * u - 1.0f)) * k_kind[k].size *
           s_kscale[k];
}

static void sizes_from(const int sizes_pct[8])
{
    /* The settings' four groups, by kind: trees, ground cover (the bushes
     * and the cover), boulders, vines. */
    static const int group[PROP_GROUPS] = { 0, 1, 2, 3, 1 };
    int k;

    for (k = 0; k < PROP_GROUPS; k++) {
        s_kscale[k] = (float)sizes_pct[group[k] * 2] / 100.0f;
        s_kvary[k] = (float)sizes_pct[group[k] * 2 + 1] / 100.0f;
    }
}

/* The in-game menu's sizes: the props already standing take them at
 * once, where they stand. */
void props_resize(const int sizes_pct[8])
{
    int i;

    sizes_from(sizes_pct);
    for (i = 0; i < s_nprop; i++) {
        int kind = (int)s_prop[i].b[1];
        int k = kind >= PROP_KIND_COVER ? PROP_COVER
              : kind >= PROP_VINES ? PROP_VINES : kind;

        if (kind >= PROP_KIND_USER0)
            continue;                   /* the player's: their own sizes */
        s_prop[i].b[0] = prop_size(k, s_prop[i].su);
    }
}

void props_configure(int density_pct, const int sizes_pct[8])
{
    s_density = density_pct <= 0 ? 0.0f : (float)density_pct / 100.0f;
    sizes_from(sizes_pct);
    s_nprop = 0;
    memset(s_hash, 0, sizeof s_hash);
    s_nwater = 0;
    memset(s_water, 0, sizeof s_water);
}

/* A frame with ground on which nothing new is placed: the props stay. */
void props_ground_seen(void)
{
    if (s_density > 0.0f)
        s_ground_frames = s_frame + 1;
}

int props_on(void)
{
    return s_density > 0.0f && !g_vanilla;
}

/* Room for one more: the props longest unseen go, or, when every one is
 * still in view, the farthest half. */
static void make_room(void)
{
    int i, n = 0;

    for (i = 0; i < s_nprop; i++)
        if (s_frame - s_prop[i].seen < 240u)
            s_prop[n++] = s_prop[i];
    if (n > PROP_MAX - 256) {
        float lim = 0.0f;

        for (i = 0; i < n; i++)
            lim += s_prop[i].dist;
        lim /= (float)n;
        s_nprop = n;
        n = 0;
        for (i = 0; i < s_nprop; i++)
            if (s_prop[i].dist <= lim)
                s_prop[n++] = s_prop[i];
    }
    s_nprop = n;
    rehash();
}

static const float *s_cam_now;

static void add(uint64_t key, const float p[3], float yaw, float scale,
                float su, float kind, const float n[3], float dist)
{
    unsigned slot = (unsigned)mix64(key) & (PROP_HASH - 1);
    prop_t *e;

    while (s_hash[slot]) {
        e = &s_prop[s_hash[slot] - 1];
        if (e->key == key) {
            float dx = p[0] - e->a[0], dy = p[1] - e->a[1], dz = p[2] - e->a[2];
            float diff = sqrtf(dx * dx + dy * dy + dz * dz);
            float tol = 0.03f * fminf(dist, e->dist) + 6.0f;

            e->seen = s_frame;
            if (e->strikes >= 2)
                return;
            /* Before it is confirmed, any difference is a strike. After, only
             * a wide one: smaller ones are the game's detail changing under
             * it, which only a nearer view may move it onto; a wide one is
             * ground of the wrong scale, confirmed while the camera stood
             * still (the start), now sliding as it moves. */
            if (!e->confirmed ? diff > tol
                              : diff > 0.08f * fminf(dist, e->dist) + 15.0f) {
                e->strikes++;
                if (e->confirmed)
                    e->strikes = 2;
                return;
            }
            if (!e->confirmed)
                e->hits++;
            if (!e->confirmed && s_cam_now) {
                float mx = s_cam_now[0] - e->cam0[0];
                float my = s_cam_now[1] - e->cam0[1];
                float mz = s_cam_now[2] - e->cam0[2];

                /* Far enough that ground of the wrong scale would have
                 * slid past the tolerance. */
                float need = 0.12f * e->dist + 5.0f;

                /* Or seen in the same place for a second with the camera
                 * standing, as on the start line, where nothing can slide. */
                if (mx * mx + my * my + mz * mz > need * need ||
                    (e->hits > 15 && mx * mx + my * my + mz * mz < 9.0f))
                {
                    e->confirmed = 1;
                    e->confirmed_at = s_frame;
                    /* A palm by the water is decided once, here, so it
                     * cannot come and go as more of the water is seen. */
                    if ((int)e->b[1] == PROP_PALMS && near_water(e->a))
                        e->strikes = 2;
                }
            }
            /* Nearer ground is the game's finer detail: stand on that. */
            if (dist < e->dist * 0.8f) {
                e->a[0] = p[0]; e->a[1] = p[1]; e->a[2] = p[2];
                e->dist = dist;
            }
            return;
        }
        slot = (slot + 1) & (PROP_HASH - 1);
    }
    if (s_nprop >= PROP_MAX) {
        make_room();
        if (s_nprop >= PROP_MAX)
            return;
        add(key, p, yaw, scale, su, kind, n, dist);
        return;
    }
    e = &s_prop[s_nprop];
    e->key = key;
    e->a[0] = p[0]; e->a[1] = p[1]; e->a[2] = p[2]; e->a[3] = yaw;
    e->b[0] = scale; e->b[1] = kind; e->b[2] = n[0]; e->b[3] = n[2];
    e->su = su;
    e->dist = dist;
    e->seen = s_frame;
    e->confirmed = 0;
    e->strikes = 0;
    e->hits = 0;
    if (s_cam_now)
        memcpy(e->cam0, s_cam_now, sizeof e->cam0);
    s_hash[slot] = ++s_nprop;
}

/* One ground triangle of class cls, its corners in the world, the camera
 * at cam. */
/* ---- the player's props (src/user_props.c) -----------------------------
 * Each is a kind of its own, PROP_KIND_USER0 + its id, placed by the rules
 * its prop.txt gives: its grounds, its courses, its textures by name, how
 * thick and how big. The course is told by the names of the textures the
 * ground is drawn with: the second letter of a Hydro track texture's name
 * is its course, and a vote over the ground drawn says which it is. */
typedef struct {
    int classes, tracks, not_tracks, flags;
    float chance, cell, height, vary, min_up, max_up, reach, thin;
    float sway, width;
    uint64_t keys[512];
    int nkeys;
} uprop_t;

static uprop_t s_uprop[UPROP_MAX];
static int s_nuprop;

#define NAME_SLOTS 16384
static uint64_t s_name_key[NAME_SLOTS];
static uint32_t s_name_mask[NAME_SLOTS];  /* the courses, a bit a letter  */
static float s_vote[26];
static int s_track = -1;                  /* its letter - 'A', -1 unknown */
static unsigned s_vote_frame;

void props_texture_name(uint64_t key, const char *name)
{
    unsigned slot, i;
    char c;

    if (!key || !name || !name[0] || !name[1])
        return;
    c = name[1];
    if (c < 'A' || c > 'Z')
        return;
    slot = (unsigned)mix64(key) & (NAME_SLOTS - 1);
    for (i = 0; i < NAME_SLOTS; i++, slot = (slot + 1) & (NAME_SLOTS - 1)) {
        if (s_name_key[slot] == key || !s_name_key[slot]) {
            s_name_key[slot] = key;
            s_name_mask[slot] |= 1u << (c - 'A');
            return;
        }
    }
}

static uint32_t name_mask(uint64_t key)
{
    unsigned slot, i;

    if (!key)
        return 0;
    slot = (unsigned)mix64(key) & (NAME_SLOTS - 1);
    for (i = 0; i < NAME_SLOTS; i++, slot = (slot + 1) & (NAME_SLOTS - 1)) {
        if (s_name_key[slot] == key)
            return s_name_mask[slot];
        if (!s_name_key[slot])
            return 0;
    }
    return 0;
}

static void track_vote(uint64_t key)
{
    uint32_t m = name_mask(key);
    int k, n = 0;

    if (!m)
        return;
    for (k = 0; k < 26; k++)
        n += (m >> k) & 1;
    for (k = 0; k < 26; k++)
        if ((m >> k) & 1)
            s_vote[k] += 1.0f / (float)n;
}

/* Once a second or so: the course the ground has said most. */
static void track_settle(void)
{
    float best = 0.0f, total = 0.0f;
    int k, at = -1;

    if (s_frame - s_vote_frame < 60u)
        return;
    s_vote_frame = s_frame;
    for (k = 0; k < 26; k++) {
        total += s_vote[k];
        if (s_vote[k] > best) {
            best = s_vote[k];
            at = k;
        }
    }
    if (total > 40.0f && at >= 0 && at != s_track && best > total * 0.3f) {
        s_track = at;
        vgl_log(0, "props: the course is %c (from its textures' names)",
                'A' + at);
    }
    for (k = 0; k < 26; k++)
        s_vote[k] *= 0.5f;
}

int props_track(void)
{
    return s_track;
}

int props_user_add(const int *p, int n)
{
    uprop_t *u;

    if (!p || n < 14 || s_nuprop >= UPROP_MAX)
        return -1;
    u = &s_uprop[s_nuprop];
    memset(u, 0, sizeof *u);
    u->classes = p[0];
    u->tracks = p[1];
    u->not_tracks = p[2];
    u->chance = (float)p[3] / 1000.0f;
    u->cell = (float)p[4] / 100.0f;
    u->height = (float)p[5] / 100.0f;
    u->vary = (float)p[6] / 100.0f;
    u->sway = (float)p[7] / 100.0f;
    u->min_up = (float)p[8] / 1000.0f;
    u->max_up = (float)p[9] / 1000.0f;
    u->reach = (float)p[10];
    u->flags = p[11];
    u->width = (float)p[12] / 1000.0f;
    u->thin = (float)p[13];
    if (u->reach > PROP_REACH)
        u->reach = PROP_REACH;
    return s_nuprop++;
}

void props_user_texture(int id, uint64_t key)
{
    if (id < 0 || id >= s_nuprop || !key ||
        s_uprop[id].nkeys >= (int)(sizeof s_uprop[id].keys /
                                   sizeof s_uprop[id].keys[0]))
        return;
    s_uprop[id].keys[s_uprop[id].nkeys++] = key;
}

int props_user_count(void)
{
    return s_nuprop;
}

void props_user_shape(int id, float *sway, float *width, int *flags)
{
    *sway = s_uprop[id].sway;
    *width = s_uprop[id].width;
    *flags = s_uprop[id].flags;
}

static int user_wants(const uprop_t *u, int cls, const float n[3], float d,
                      uint64_t key)
{
    int k;

    if (!(u->classes & (1 << cls)) || n[1] < u->min_up || n[1] > u->max_up ||
        d > u->reach + 600.0f)
        return 0;
    if (u->tracks && (s_track < 0 || !((u->tracks >> s_track) & 1)))
        return 0;
    if (u->not_tracks && s_track >= 0 && ((u->not_tracks >> s_track) & 1))
        return 0;
    if (u->flags & 4) {
        for (k = 0; k < u->nkeys; k++)
            if (u->keys[k] == key)
                return 1;
        return 0;
    }
    return 1;
}

static void user_ground(const float P[3][3], int cls, const float n[3],
                        float d, int ax, int ua, int va, uint64_t key)
{
    int id;

    for (id = 0; id < s_nuprop; id++) {
        const uprop_t *u = &s_uprop[id];
        float g = u->cell, chance = u->chance * s_density;
        float u0, u1, v0, v1, det, pu[3], pv[3];
        int i0, i1, j0, j1, i, j, kk = PROP_KIND_USER0 + id;

        if (!user_wants(u, cls, n, d, key))
            continue;
        if (chance > 0.95f)
            chance = 0.95f;
        for (i = 0; i < 3; i++) {
            pu[i] = P[i][ua];
            pv[i] = P[i][va];
        }
        u0 = fminf(pu[0], fminf(pu[1], pu[2]));
        u1 = fmaxf(pu[0], fmaxf(pu[1], pu[2]));
        v0 = fminf(pv[0], fminf(pv[1], pv[2]));
        v1 = fmaxf(pv[0], fmaxf(pv[1], pv[2]));
        i0 = (int)floorf(u0 / g); i1 = (int)floorf(u1 / g);
        j0 = (int)floorf(v0 / g); j1 = (int)floorf(v1 / g);
        if ((i1 - i0 + 1) * (j1 - j0 + 1) > 900)
            continue;
        det = (pu[1] - pu[0]) * (pv[2] - pv[0]) -
              (pu[2] - pu[0]) * (pv[1] - pv[0]);
        if (fabsf(det) < 1.0e-6f)
            continue;
        for (j = j0; j <= j1; j++)
            for (i = i0; i <= i1; i++) {
                uint64_t ck = ((uint64_t)(uint32_t)i << 32 | (uint32_t)j) ^
                              ((uint64_t)(kk * 4 + ax + 1) *
                               0x9e3779b97f4a7c15ull);
                uint64_t h = mix64(ck ^ 0x9e3779b97f4a7c15ull);
                float uu, vv, w1, w2, w0, p[3], su;
                int q;

                if (unit(h, 0) >= chance)
                    continue;
                if (u->thin > 0.0f && d > u->thin &&
                    unit(h, 8) > (u->thin / d) * (u->thin / d))
                    continue;
                uu = ((float)i + 0.1f + 0.8f * unit(h, 16)) * g;
                vv = ((float)j + 0.1f + 0.8f * unit(h, 32)) * g;
                w1 = ((uu - pu[0]) * (pv[2] - pv[0]) -
                      (pu[2] - pu[0]) * (vv - pv[0])) / det;
                w2 = ((pu[1] - pu[0]) * (vv - pv[0]) -
                      (uu - pu[0]) * (pv[1] - pv[0])) / det;
                w0 = 1.0f - w1 - w2;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                    continue;
                for (q = 0; q < 3; q++)
                    p[q] = w0 * P[0][q] + w1 * P[1][q] + w2 * P[2][q];
                if ((u->flags & 1) && near_water(p))
                    continue;
                su = unit(h, 24);
                add(ck, p, unit(h, 40) * 6.2831853f,
                    (1.0f + u->vary * (2.0f * su - 1.0f)) * u->height, su,
                    (float)kk, n, d);
            }
    }
}

/* The frame's player props, by id, as props_collect does the rest; after
 * it, the same frame. */
int props_collect_user(const float cam[3], const float rows[9],
                       prop_inst_t *out, int max, int counts[UPROP_MAX])
{
    static uint8_t id_of[PROP_MAX];
    static float fade_of[PROP_MAX];
    int start[UPROP_MAX], at[UPROP_MAX];
    int i, g, n = 0;

    for (g = 0; g < UPROP_MAX; g++)
        counts[g] = 0;
    track_settle();
    if (!s_nuprop || s_ground_frames != s_frame)
        return 0;
    for (i = 0; i < s_nprop; i++) {
        const prop_t *e = &s_prop[i];
        int id = (int)e->b[1] - PROP_KIND_USER0;
        float r[3], x, y, z, d, fade, fin, reach;

        id_of[i] = 0xff;
        if (id < 0 || id >= s_nuprop)
            continue;
        if (s_frame - e->seen > PROP_FORGET || !e->confirmed || e->strikes >= 2)
            continue;
        r[0] = e->a[0] - cam[0];
        r[1] = e->a[1] - cam[1];
        r[2] = e->a[2] - cam[2];
        d = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        reach = s_uprop[id].reach;
        if (d > reach)
            continue;
        x = rows[0] * r[0] + rows[1] * r[1] + rows[2] * r[2];
        y = rows[3] * r[0] + rows[4] * r[1] + rows[5] * r[2];
        z = rows[6] * r[0] + rows[7] * r[1] + rows[8] * r[2];
        if (z < -2.0f * e->b[0] ||
            fabsf(x) > z * 1.8f + 2.0f * e->b[0] ||
            fabsf(y) > z * 1.3f + 2.0f * e->b[0])
            continue;
        fade = (reach - d) / (reach * 0.33f);
        fin = (float)(s_frame - e->confirmed_at) / (float)PROP_FADE_IN;
        if (fin < fade)
            fade = fin;
        if (fade > 1.0f)
            fade = 1.0f;
        if (fade <= 0.0f)
            continue;
        id_of[i] = (uint8_t)id;
        fade_of[i] = fade;
        counts[id]++;
    }
    for (g = 0; g < UPROP_MAX; g++) {
        if (n + counts[g] > max)
            counts[g] = max - n;
        start[g] = at[g] = n;
        n += counts[g];
    }
    for (i = 0; i < s_nprop; i++) {
        int id = id_of[i];
        const prop_t *e = &s_prop[i];

        if (id == 0xff || at[id] >= start[id] + counts[id])
            continue;
        memcpy(out[at[id]].a, e->a, sizeof e->a);
        memcpy(out[at[id]].b, e->b, sizeof e->b);
        out[at[id]].b[1] = (float)(int)e->b[1] + 0.9f * fade_of[i];
        at[id]++;
    }
    return n;
}

void props_ground(const float P[3][3], int cls, const float cam[3],
                  uint64_t tex_key)
{
    float e1[3], e2[3], n[3], len, c[3], d;
    int k, ax, ua, va;

    if (s_density <= 0.0f)
        return;
    s_cam_now = cam;
    s_ground_frames = s_frame + 1;
    for (k = 0; k < 3; k++) {
        e1[k] = P[1][k] - P[0][k];
        e2[k] = P[2][k] - P[0][k];
        c[k] = (P[0][k] + P[1][k] + P[2][k]) / 3.0f - cam[k];
    }
    d = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (d > PROP_REACH + 600.0f)
        return;
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(len > 1.0e-6f))
        return;
    n[0] /= len; n[1] /= len; n[2] /= len;
    /* Facing the camera, which sees its drawn side. */
    if (n[0] * c[0] + n[1] * c[1] + n[2] * c[2] > 0.0f) {
        n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
    }
    /* The grid lies in the world plane the triangle faces most. */
    ax = fabsf(n[1]) >= fabsf(n[0]) && fabsf(n[1]) >= fabsf(n[2]) ? 1 :
         fabsf(n[0]) >= fabsf(n[2]) ? 0 : 2;
    ua = ax == 0 ? 2 : 0;
    va = ax == 1 ? 2 : 1;
    track_vote(tex_key);
    user_ground(P, cls, n, d, ax, ua, va, tex_key);
    for (k = 0; k < PROP_GROUPS; k++) {
        float g = k_kind[k].cell, chance = k_kind[k].chance * s_density;
        float u0, u1, v0, v1, det, pu[3], pv[3];
        int i0, i1, j0, j1, i, j;

        if (k_kind[k].cls != cls || n[1] < k_kind[k].min_up ||
            n[1] > k_kind[k].max_up || d > k_kind[k].reach + 600.0f)
            continue;
        if (chance > 0.95f)
            chance = 0.95f;
        for (i = 0; i < 3; i++) {
            pu[i] = P[i][ua];
            pv[i] = P[i][va];
        }
        u0 = fminf(pu[0], fminf(pu[1], pu[2]));
        u1 = fmaxf(pu[0], fmaxf(pu[1], pu[2]));
        v0 = fminf(pv[0], fminf(pv[1], pv[2]));
        v1 = fmaxf(pv[0], fmaxf(pv[1], pv[2]));
        i0 = (int)floorf(u0 / g); i1 = (int)floorf(u1 / g);
        j0 = (int)floorf(v0 / g); j1 = (int)floorf(v1 / g);
        if ((i1 - i0 + 1) * (j1 - j0 + 1) > 900)
            continue;                   /* far hills: too big to scatter  */
        det = (pu[1] - pu[0]) * (pv[2] - pv[0]) -
              (pu[2] - pu[0]) * (pv[1] - pv[0]);
        if (fabsf(det) < 1.0e-6f)
            continue;
        for (j = j0; j <= j1; j++)
            for (i = i0; i <= i1; i++) {
                uint64_t key = ((uint64_t)(uint32_t)i << 32 |
                                (uint32_t)j) ^
                               ((uint64_t)(k * 4 + ax + 1) *
                                0x9e3779b97f4a7c15ull);
                uint64_t h = mix64(key ^ 0x9e3779b97f4a7c15ull);
                float u, v, w1, w2, w0, p[3], kind;
                int q;

                if (unit(h, 0) >= chance)
                    continue;
                /* Bushes and boulders are specks far off: past PROP_THIN
                 * they thin out with the square of the distance, about as
                 * many on the screen as near, so their reach costs little. */
                if (k_kind[k].thin > 0.0f && d > k_kind[k].thin &&
                    unit(h, 8) > (k_kind[k].thin / d) * (k_kind[k].thin / d))
                    continue;
                u = ((float)i + 0.1f + 0.8f * unit(h, 16)) * g;
                v = ((float)j + 0.1f + 0.8f * unit(h, 32)) * g;
                w1 = ((u - pu[0]) * (pv[2] - pv[0]) -
                      (pu[2] - pu[0]) * (v - pv[0])) / det;
                w2 = ((pu[1] - pu[0]) * (v - pv[0]) -
                      (u - pu[0]) * (pv[1] - pv[0])) / det;
                w0 = 1.0f - w1 - w2;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                    continue;
                for (q = 0; q < 3; q++)
                    p[q] = w0 * P[0][q] + w1 * P[1][q] + w2 * P[2][q];
                /* Vines come in six kinds; the rest in one each. */
                kind = (float)k;
                if (k == PROP_VINES)
                    kind = (float)(PROP_VINES + (int)((h >> 48) % 6u));
                if (k == PROP_COVER)
                    kind = (float)(PROP_KIND_COVER + (int)((h >> 52) % 3u));
                add(key, p, unit(h, 40) * 6.2831853f,
                    prop_size(k, unit(h, 24)), unit(h, 24), kind, n, d);
            }
    }
}

/* The frame's props, by draw group, within reach of the camera and before
 * it: rows the camera's rotation (world to camera, row by row). Each fades
 * in as a dissolve, over the outer third of its kind's reach and over its
 * first frames once confirmed. */
int props_collect(const float cam[3], const float rows[9],
                  prop_inst_t *out, int max, int counts[PROP_DRAW_GROUPS])
{
    int i, g, n = 0;

    for (g = 0; g < PROP_DRAW_GROUPS; g++)
        counts[g] = 0;
    s_frame++;
    /* A frame with no ground is a menu or another course: after a second
     * of them, nothing here belongs to what comes next. */
    if (s_ground_frames != s_frame) {
        if (++s_bare_frames > 60 && (s_nprop || s_nwater)) {
            s_nprop = 0;
            memset(s_hash, 0, sizeof s_hash);
            s_nwater = 0;
            memset(s_water, 0, sizeof s_water);
        }
        return 0;
    }
    s_bare_frames = 0;
    /* One pass over the props, each into its group's run of out (a count,
     * then places). */
    {
        static uint8_t grp_of[PROP_MAX];
        static float fade_of[PROP_MAX];
        int start[PROP_DRAW_GROUPS], at[PROP_DRAW_GROUPS];

        for (i = 0; i < s_nprop; i++) {
            const prop_t *e = &s_prop[i];
            float r[3], z, x, y, d, fade, fin, reach;
            int grp = (int)e->b[1];

            grp_of[i] = 0xff;
            if (grp >= PROP_KIND_USER0)
                continue;               /* props_collect_user's */
            if (grp >= PROP_KIND_COVER)
                grp = PROP_COVER;
            else if (grp > PROP_VINES)
                grp = PROP_VINES;
            if (s_frame - e->seen > PROP_FORGET || !e->confirmed ||
                e->strikes >= 2)
                continue;
            r[0] = e->a[0] - cam[0];
            r[1] = e->a[1] - cam[1];
            r[2] = e->a[2] - cam[2];
            d = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
            reach = k_kind[grp].reach;
            if (d > reach)
                continue;
            if (grp == PROP_PALMS && d >= PROP_NEAR)
                grp = PROP_PALMS_FAR;
            x = rows[0] * r[0] + rows[1] * r[1] + rows[2] * r[2];
            y = rows[3] * r[0] + rows[4] * r[1] + rows[5] * r[2];
            z = rows[6] * r[0] + rows[7] * r[1] + rows[8] * r[2];
            /* Off the picture: by its centre, with room for its size. */
            if (z < -30.0f * e->b[0] ||
                fabsf(x) > z * 1.8f + 30.0f * e->b[0] ||
                fabsf(y) > z * 1.3f + 30.0f * e->b[0])
                continue;
            fade = (reach - d) / (reach * 0.33f);
            fin = (float)(s_frame - e->confirmed_at) / (float)PROP_FADE_IN;
            if (fin < fade)
                fade = fin;
            if (fade > 1.0f)
                fade = 1.0f;
            if (fade <= 0.0f)
                continue;
            grp_of[i] = (uint8_t)grp;
            fade_of[i] = fade;
            counts[grp]++;
        }
        for (g = 0, n = 0; g < PROP_DRAW_GROUPS; g++) {
            if (n + counts[g] > max)
                counts[g] = max - n;
            start[g] = at[g] = n;
            n += counts[g];
        }
        for (i = 0; i < s_nprop; i++) {
            int gg = grp_of[i];
            const prop_t *e = &s_prop[i];

            if (gg == 0xff || at[gg] >= start[gg] + counts[gg])
                continue;
            memcpy(out[at[gg]].a, e->a, sizeof e->a);
            memcpy(out[at[gg]].b, e->b, sizeof e->b);
            out[at[gg]].b[1] = (float)(int)e->b[1] + 0.9f * fade_of[i];
            at[gg]++;
        }
    }
    return n;
}
