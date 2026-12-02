/* gpu_rt.c -- [graphics] traced_shadows: the frame's world, for tracing.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Each frame the solid 3D triangles the game draws, rebuilt in the world
 * from its camera (gpu.c), are gathered here, and at the frame's end a
 * bounding volume hierarchy is built over them for the shadow pass to
 * trace sun rays through on the GPU. Only what the game drew can cast a
 * shadow: it draws what is on the screen.
 *
 * Built by splitting at the median of the longest axis of the centroids,
 * four triangles or fewer to a leaf. Nodes are two float4 each: the box's
 * low corner with, in .w, the first child (inner) or first triangle (leaf)
 * as a uint; the high corner with, in .w, the count of triangles (0 for an
 * inner node, whose second child is the first's neighbour). Triangles
 * are three float4: a corner and the two edges from it.
 *
 * Nothing here touches the GPU.
 */
#include "gpu_int.h"

#include <math.h>
#include <string.h>

/* Earlier frames' triangles, kept a little while: the game draws only
 * what is on the screen, so the ground and rock just off it would cast no
 * shadow and a shadow would come and go as the camera turned. Every 20th
 * frame's solid triangles are kept (all but those near the camera: the
 * boats, which move); six such, two seconds' worth, and those of them now
 * off the screen are traced with the frame's own. */
#define RT_SNAPS     4
#define RT_SNAP_MAX  8192
static float s_snap[RT_SNAPS][RT_SNAP_MAX][9];
static int s_snap_n[RT_SNAPS], s_snap_at;
static unsigned s_frames;
static int s_nown = -1;                 /* the frame's own, before joining */

static float s_tri[RT_MAX_TRIS][9];
static float s_cen[RT_MAX_TRIS][3];
static uint32_t s_idx[RT_MAX_TRIS];
static int s_ntri;

static float s_node[RT_MAX_TRIS * 2][8];
static float s_out_tri[RT_MAX_TRIS][12];
static int s_nnode;

void rt_reset(void)
{
    s_ntri = 0;
    s_nown = -1;
}

int rt_count(void)
{
    return s_nown >= 0 ? s_nown : s_ntri;
}

/* The frame's triangles become a snapshot every 20th frame; call before
 * rt_reset. */
void rt_keep(const float cam[3])
{
    int i, n = 0, k, own = rt_count();

    if (++s_frames % 20u != 0u || own <= 0)
        return;
    s_snap_at = (s_snap_at + 1) % RT_SNAPS;
    for (i = 0; i < own && n < RT_SNAP_MAX; i++) {
        float d2 = 0.0f;

        for (k = 0; k < 3; k++) {
            float d = s_cen[i][k] - cam[k];
            d2 += d * d;
        }
        if (d2 < 150.0f * 150.0f)
            continue;                   /* the boats near the camera move */
        memcpy(s_snap[s_snap_at][n++], s_tri[i], sizeof s_tri[i]);
    }
    s_snap_n[s_snap_at] = n;
}

void rt_forget(void)
{
    memset(s_snap_n, 0, sizeof s_snap_n);
}

/* The kept triangles that are off the screen now, joined to the frame's:
 * view is the camera (24 floats as the game keeps it), the projection's
 * focal length and the picture's centre and half size in Glide pixels, and
 * the world units per w. */
void rt_join_kept(const float *view, float f, float cx, float cy, float hw,
                  float hh, float wscale)
{
    int s, i, k;

    if (s_nown < 0)
        s_nown = s_ntri;
    for (s = 0; s < RT_SNAPS; s++)
        for (i = 0; i < s_snap_n[s] && s_ntri < RT_MAX_TRIS; i++) {
            const float *t = s_snap[s][i];
            float c[3], r[3], v[3], d2 = 0.0f;

            for (k = 0; k < 3; k++) {
                c[k] = (t[k] + t[3 + k] + t[6 + k]) / 3.0f;
                r[k] = c[k] - view[21 + k];
                d2 += r[k] * r[k];
            }
            if (d2 > 2500.0f * 2500.0f)
                continue;
            for (k = 0; k < 3; k++)
                v[k] = view[12 + k * 3] * r[0] + view[13 + k * 3] * r[1] +
                       view[14 + k * 3] * r[2];
            /* On the screen now: the frame's own triangles stand there. */
            if (v[2] > 1.0f) {
                float px = cx + (v[0] / v[2]) * f;
                float py = cy - (v[1] / v[2]) * f;

                if (px > cx - hw * 1.02f && px < cx + hw * 1.02f &&
                    py > cy - hh * 1.02f && py < cy + hh * 1.02f)
                    continue;
            }
            (void)wscale;
            for (k = 0; k < 9; k++)
                s_tri[s_ntri][k] = t[k];
            for (k = 0; k < 3; k++)
                s_cen[s_ntri][k] = c[k];
            s_ntri++;
        }
}

void rt_add(const float P[3][3])
{
    int k;

    if (s_ntri >= RT_MAX_TRIS)
        return;
    for (k = 0; k < 3; k++) {
        s_tri[s_ntri][k] = P[0][k];
        s_tri[s_ntri][3 + k] = P[1][k];
        s_tri[s_ntri][6 + k] = P[2][k];
        s_cen[s_ntri][k] = (P[0][k] + P[1][k] + P[2][k]) / 3.0f;
    }
    s_ntri++;
}

static void quick_select(uint32_t *idx, int n, int nth, int axis)
{
    int lo = 0, hi = n - 1;

    while (lo < hi) {
        float pivot = s_cen[idx[(lo + hi) / 2]][axis];
        int i = lo, j = hi;

        while (i <= j) {
            while (s_cen[idx[i]][axis] < pivot) i++;
            while (s_cen[idx[j]][axis] > pivot) j--;
            if (i <= j) {
                uint32_t t = idx[i];
                idx[i] = idx[j];
                idx[j] = t;
                i++;
                j--;
            }
        }
        if (nth <= j)
            hi = j;
        else if (nth >= i)
            lo = i;
        else
            break;
    }
}

/* Node `at` over idx[first .. first + n). */
static void build(int at, int first, int n, int depth)
{
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    float clo[3] = { 1e30f, 1e30f, 1e30f }, chi[3] = { -1e30f, -1e30f, -1e30f };
    int i, k, axis, mid;

    for (i = first; i < first + n; i++) {
        const float *t = s_tri[s_idx[i]];

        for (k = 0; k < 9; k++) {
            if (t[k] < lo[k % 3]) lo[k % 3] = t[k];
            if (t[k] > hi[k % 3]) hi[k % 3] = t[k];
        }
        for (k = 0; k < 3; k++) {
            float c = s_cen[s_idx[i]][k];

            if (c < clo[k]) clo[k] = c;
            if (c > chi[k]) chi[k] = c;
        }
    }
    memcpy(&s_node[at][0], lo, 12);
    memcpy(&s_node[at][4], hi, 12);
    if (n <= 4 || depth >= 30) {
        uint32_t f = (uint32_t)first, c = (uint32_t)n;

        memcpy(&s_node[at][3], &f, 4);
        memcpy(&s_node[at][7], &c, 4);
        return;
    }
    axis = 0;
    for (k = 1; k < 3; k++)
        if (chi[k] - clo[k] > chi[axis] - clo[axis])
            axis = k;
    mid = n / 2;
    quick_select(s_idx + first, n, mid, axis);
    {
        /* The two children side by side: the second is the first + 1. */
        int left = s_nnode;
        uint32_t lf, zero = 0;

        s_nnode += 2;
        build(left, first, mid, depth + 1);
        build(left + 1, first + mid, n - mid, depth + 1);
        lf = (uint32_t)left;
        memcpy(&s_node[at][3], &lf, 4);
        memcpy(&s_node[at][7], &zero, 4);
    }
}

int rt_build(const float **nodes, int *nnodes, const float **tris, int *ntris)
{
    int i, k;

    *nnodes = *ntris = 0;
    if (s_ntri <= 0)
        return 0;
    for (i = 0; i < s_ntri; i++)
        s_idx[i] = (uint32_t)i;
    s_nnode = 1;
    build(0, 0, s_ntri, 0);
    for (i = 0; i < s_ntri; i++) {
        const float *t = s_tri[s_idx[i]];

        for (k = 0; k < 3; k++) {
            s_out_tri[i][k] = t[k];
            s_out_tri[i][4 + k] = t[3 + k] - t[k];
            s_out_tri[i][8 + k] = t[6 + k] - t[k];
        }
        s_out_tri[i][3] = s_out_tri[i][7] = s_out_tri[i][11] = 0.0f;
    }
    *nodes = &s_node[0][0];
    *nnodes = s_nnode;
    *tris = &s_out_tri[0][0];
    *ntris = s_ntri;
    return 1;
}

/* ---- a check, for the log: the same tracing on the CPU ------------------ */

static int ray_tri(const float o[3], const float d[3], const float *t, float tmax)
{
    float e1[3], e2[3], pv[3], tv[3], qv[3], det, id, u, v, h;
    int k;

    for (k = 0; k < 3; k++) {
        e1[k] = t[3 + k] - t[k];
        e2[k] = t[6 + k] - t[k];
        tv[k] = o[k] - t[k];
    }
    pv[0] = d[1] * e2[2] - d[2] * e2[1];
    pv[1] = d[2] * e2[0] - d[0] * e2[2];
    pv[2] = d[0] * e2[1] - d[1] * e2[0];
    det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
    if (fabsf(det) < 1.0e-9f)
        return 0;
    id = 1.0f / det;
    u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * id;
    if (u < 0.0f || u > 1.0f)
        return 0;
    qv[0] = tv[1] * e1[2] - tv[2] * e1[1];
    qv[1] = tv[2] * e1[0] - tv[0] * e1[2];
    qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
    v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * id;
    if (v < 0.0f || u + v > 1.0f)
        return 0;
    h = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * id;
    return h > 0.05f && h < tmax;
}

/* From up to 256 of the frame's triangles' middles, lifted a little, toward
 * the sun: how many are blocked, by every triangle in turn. */
void rt_selftest(const float L[3], int *tested, int *blocked)
{
    int i, j, step = s_ntri > 256 ? s_ntri / 256 : 1;

    *tested = *blocked = 0;
    for (i = 0; i < s_ntri; i += step) {
        float o[3];
        int k;

        for (k = 0; k < 3; k++)
            o[k] = s_cen[i][k] + L[k] * 1.0f;
        o[1] += 0.5f;
        (*tested)++;
        for (j = 0; j < s_ntri; j++)
            if (j != i && ray_tri(o, L, s_tri[j], 4000.0f)) {
                (*blocked)++;
                break;
            }
    }
}

