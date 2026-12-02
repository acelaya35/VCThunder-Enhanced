/* gpu_rt.c -- [graphics] traced_shadows: the frame's world, for tracing.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Two bounding volume hierarchies are traced together. The frame's own
 * solid triangles, rebuilt in the world from the game's camera (gpu.c),
 * are a small one built each frame: they include the boats, which move.
 * The rest -- the props' stand-ins and the ground kept from the last two
 * seconds that is now off the screen (the game draws only what is on it,
 * and a shadow would come and go as the camera turned) -- is a larger one
 * that changes slowly and is built only every tenth frame.
 *
 * Built by splitting at the median of the longest axis of the centroids,
 * four triangles or fewer to a leaf. Nodes are two float4 each: the box's
 * low corner with, in .w, the first child (inner) or first triangle (leaf)
 * as a uint; the high corner with, in .w, the count of triangles (0 for an
 * inner node, whose second child is the first's neighbour). Triangles are
 * three float4: a corner and the two edges from it. Indices are within the
 * tree; the shader adds the static tree's place (RT_STATIC_NODE_BASE,
 * RT_STATIC_TRI_BASE).
 *
 * Nothing here touches the GPU.
 */
#include "gpu_int.h"

#include <math.h>
#include <string.h>

/* The frame's own. */
static float s_tri[RT_DYN_TRIS][9];
static int s_ntri;
/* The props' stand-ins, this frame. */
static float s_proxy[RT_STATIC_TRIS][9];
static int s_nproxy;

/* Earlier frames' own, every 20th, all but those near the camera (the
 * boats); four such. */
#define RT_SNAPS     4
#define RT_SNAP_MAX  8192
static float s_snap[RT_SNAPS][RT_SNAP_MAX][9];
static int s_snap_n[RT_SNAPS], s_snap_at;
static unsigned s_frames;

/* Building: the input, its centroids and order, and the outputs. */
static float s_in[RT_STATIC_TRIS][9];
static float s_cen[RT_STATIC_TRIS][3];
static uint32_t s_idx[RT_STATIC_TRIS];
static float (*s_node)[8];
static int s_nnode;

static float s_dyn_node[RT_DYN_TRIS * 2][8];
static float s_dyn_tri[RT_DYN_TRIS][12];
static float s_st_node[RT_STATIC_TRIS * 2][8];
static float s_st_tri[RT_STATIC_TRIS][12];

void rt_reset(void)
{
    s_ntri = 0;
    s_nproxy = 0;
}

int rt_count(void)
{
    return s_ntri;
}

void rt_add(const float P[3][3])
{
    if (s_ntri >= RT_DYN_TRIS)
        return;
    memcpy(s_tri[s_ntri], P, 36);
    s_ntri++;
}

void rt_add_proxy(const float P[3][3])
{
    if (s_nproxy >= RT_STATIC_TRIS / 2)
        return;
    memcpy(s_proxy[s_nproxy], P, 36);
    s_nproxy++;
}

void rt_keep(const float cam[3])
{
    int i, n = 0, k;

    if (++s_frames % 20u != 0u || s_ntri <= 0)
        return;
    s_snap_at = (s_snap_at + 1) % RT_SNAPS;
    for (i = 0; i < s_ntri && n < RT_SNAP_MAX; i++) {
        float d2 = 0.0f;

        for (k = 0; k < 3; k++) {
            float c = (s_tri[i][k] + s_tri[i][3 + k] + s_tri[i][6 + k]) / 3.0f;
            float d = c - cam[k];
            d2 += d * d;
        }
        if (d2 < 150.0f * 150.0f)
            continue;
        memcpy(s_snap[s_snap_at][n++], s_tri[i], sizeof s_tri[i]);
    }
    s_snap_n[s_snap_at] = n;
}

void rt_forget(void)
{
    memset(s_snap_n, 0, sizeof s_snap_n);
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

static void build(int at, int first, int n, int depth)
{
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    float clo[3] = { 1e30f, 1e30f, 1e30f }, chi[3] = { -1e30f, -1e30f, -1e30f };
    int i, k, axis, mid;

    for (i = first; i < first + n; i++) {
        const float *t = s_in[s_idx[i]];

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

/* The hierarchy over s_in[0 .. n) into nodes and tris. */
static int build_tree(int n, float (*nodes)[8], float (*tris)[12])
{
    int i, k;

    if (n <= 0)
        return 0;
    for (i = 0; i < n; i++) {
        s_idx[i] = (uint32_t)i;
        for (k = 0; k < 3; k++)
            s_cen[i][k] = (s_in[i][k] + s_in[i][3 + k] + s_in[i][6 + k]) / 3.0f;
    }
    s_node = nodes;
    s_nnode = 1;
    build(0, 0, n, 0);
    for (i = 0; i < n; i++) {
        const float *t = s_in[s_idx[i]];

        for (k = 0; k < 3; k++) {
            tris[i][k] = t[k];
            tris[i][4 + k] = t[3 + k] - t[k];
            tris[i][8 + k] = t[6 + k] - t[k];
        }
        tris[i][3] = tris[i][7] = tris[i][11] = 0.0f;
    }
    return s_nnode;
}

int rt_build_dyn(const float **nodes, int *nnodes, const float **tris, int *ntris)
{
    memcpy(s_in, s_tri, (size_t)s_ntri * sizeof s_tri[0]);
    *nnodes = build_tree(s_ntri, s_dyn_node, s_dyn_tri);
    *ntris = s_ntri;
    *nodes = &s_dyn_node[0][0];
    *tris = &s_dyn_tri[0][0];
    return *nnodes > 0;
}

/* The kept triangles now off the screen, and the props' stand-ins: view
 * is the camera (24 floats as the game keeps it), then the projection's
 * focal length and the picture's centre and half size in Glide pixels. */
int rt_build_static(const float *view, float f, float cx, float cy, float hw,
                    float hh, const float **nodes, int *nnodes,
                    const float **tris, int *ntris)
{
    int s, i, k, n = 0;

    for (i = 0; i < s_nproxy && n < RT_STATIC_TRIS; i++)
        memcpy(s_in[n++], s_proxy[i], sizeof s_proxy[i]);
    for (s = 0; s < RT_SNAPS; s++)
        for (i = 0; i < s_snap_n[s] && n < RT_STATIC_TRIS; i++) {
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
            memcpy(s_in[n++], t, 36);
        }
    *nnodes = build_tree(n, s_st_node, s_st_tri);
    *ntris = n;
    *nodes = &s_st_node[0][0];
    *tris = &s_st_tri[0][0];
    return *nnodes > 0;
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

void rt_selftest(const float L[3], int *tested, int *blocked)
{
    int i, j, k, step = s_ntri > 256 ? s_ntri / 256 : 1;

    *tested = *blocked = 0;
    for (i = 0; i < s_ntri; i += step) {
        float o[3];

        for (k = 0; k < 3; k++)
            o[k] = (s_tri[i][k] + s_tri[i][3 + k] + s_tri[i][6 + k]) / 3.0f +
                   L[k];
        o[1] += 0.5f;
        (*tested)++;
        for (j = 0; j < s_ntri; j++)
            if (j != i && ray_tri(o, L, s_tri[j], 4000.0f)) {
                (*blocked)++;
                break;
            }
    }
}
