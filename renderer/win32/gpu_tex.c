/* gpu_tex.c -- the GPU backend's texture cache and samplers.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * A TMU's current texture as a GPU texture: found by its identity (base,
 * LODs, aspect, format and, for a paletted one, the palette's content),
 * refreshed only in the mip levels the game rewrote, and evicted oldest
 * first. The sixteen samplers live here because the texture's address mode
 * is decided with them. gpu.c draws with what this returns.
 */
#include "gpu_int.h"

#include <string.h>

#define GPU_TEX_CACHE 1024
#define GPU_TEX_HASH 2048
#define GPU_PALETTE_KEYS 256

typedef struct {
    int used, tmu;
    uint32_t base;
    int even_odd, small_lod, large_lod, aspect, format;
    unsigned mem_ver;
    uint64_t pal_key;
    uint64_t age;
    int hash_next;
    SDL_GPUTexture *texture;
    const vgl_hd_t *hd;                 /* sampled in place of the game's   */
    int hd_shift;                       /* log2 of how much larger          */
    int cls;                            /* its material class (VGL_MAT_*)   */
    uint64_t cls_key;                   /* the key it was looked up by      */
    int cls_told;                       /* F10 has logged it                */
    int cut;                            /* alpha cuts texels away           */
    unsigned hd_gen;                    /* s_hd_gen when its HD was decided */
} tex_cache_t;

typedef struct {
    uint64_t hash;
    uint32_t rgba[256];
} palette_key_t;

static SDL_GPUSampler *s_samplers[16];

/* F12 (g_vanilla) changes whether the HD pictures are drawn: each cached
 * texture decides again, the next time it is used. */
int g_vanilla;
static unsigned s_hd_gen;

void texture_hd_refresh(void)
{
    s_hd_gen++;
}
static tex_cache_t s_tex_cache[GPU_TEX_CACHE];
static int s_tex_hash[GPU_TEX_HASH];
static tex_cache_t *s_bound_tex[VGL_TMUS];
static palette_key_t s_palette_keys[GPU_PALETTE_KEYS];
static unsigned s_palette_key_count;
static unsigned s_palette_seen_ver[VGL_TMUS];
static uint64_t s_palette_current_key[VGL_TMUS];
static uint64_t s_age;
uint64_t s_tex_lookups, s_tex_probes;

/* At render scales above one, clamp proven non-tiling primitives so invented
 * sub-pixel samples cannot wrap across a texture edge. Preserve the game's
 * address mode for tiled primitives and all scale-one rendering. */
SDL_GPUSampler *sampler_for(const vgl_tmu_t *u, int no_tile)
{
    SDL_GPUSamplerCreateInfo ci;
    unsigned key = (u->min_filter != VGL_TEXFILTER_POINT) |
                   ((u->mag_filter != VGL_TEXFILTER_POINT) << 1) |
                   ((u->clamp_s == VGL_TEXCLAMP_CLAMP || no_tile) << 2) |
                   ((u->clamp_t == VGL_TEXCLAMP_CLAMP || no_tile) << 3);

    if (s_samplers[key]) return s_samplers[key];
    memset(&ci, 0, sizeof ci);
    ci.min_filter = (key & 1) ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    ci.mag_filter = (key & 2) ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    ci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    ci.address_mode_u = (key & 4) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
                                  : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    ci.address_mode_v = (key & 8) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
                                  : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    ci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    ci.min_lod = 0.0f; ci.max_lod = (float)VGL_MAX_LOD;
    s_samplers[key] = SDL_CreateGPUSampler(device(), &ci);
    /* A null sampler makes vgl_gpu_draw_triangle drop the primitive, which is
     * a picture that silently loses geometry. Sixteen of these exist for the
     * life of the device, so a failure here is the device's. */
    if (!s_samplers[key])
        gpu_failed(GF_SAMPLER);
    return s_samplers[key];
}

static int texture_identity_matches(const tex_cache_t *e, int tmu,
                                    const vgl_tmu_t *u, uint64_t pal_key)
{
    return e->used && e->tmu == tmu && e->base == u->base &&
           e->even_odd == u->even_odd && e->small_lod == u->small_lod &&
           e->large_lod == u->large_lod && e->aspect == u->aspect &&
           e->format == u->format && e->pal_key == pal_key;
}

static unsigned texture_hash_values(int tmu, uint32_t base, int even_odd,
                                    int small_lod, int large_lod,
                                    int aspect, int format, uint64_t pal_key)
{
    /* Project-chosen odd mixers distribute cache buckets only. Identity is
     * always checked field-for-field, so a hash collision changes speed and
     * cannot select different texture content. */
    uint32_t h = base * 0x9e3779b1u;
    h ^= (uint32_t)tmu * 0x85ebca6bu;
    h ^= (uint32_t)even_odd * 0xc2b2ae35u;
    h ^= (uint32_t)small_lod << 3;
    h ^= (uint32_t)large_lod << 7;
    h ^= (uint32_t)aspect << 11;
    h ^= (uint32_t)format << 16;
    h ^= (uint32_t)pal_key;
    h ^= (uint32_t)(pal_key >> 32) * 0x27d4eb2du;
    h ^= h >> 16;
    return h & (GPU_TEX_HASH - 1);
}

static unsigned texture_hash_key(int tmu, const vgl_tmu_t *u,
                                 uint64_t pal_key)
{
    return texture_hash_values(tmu, u->base, u->even_odd,
                               u->small_lod, u->large_lod,
                               u->aspect, u->format, pal_key);
}

static unsigned texture_entry_hash(const tex_cache_t *e)
{
    return texture_hash_values(e->tmu, e->base, e->even_odd,
                               e->small_lod, e->large_lod,
                               e->aspect, e->format, e->pal_key);
}

static tex_cache_t *texture_hash_find(int tmu, const vgl_tmu_t *u,
                                      uint64_t pal_key)
{
    int link = s_tex_hash[texture_hash_key(tmu, u, pal_key)];
    s_tex_lookups++;
    while (link) {
        tex_cache_t *e = &s_tex_cache[link - 1];
        s_tex_probes++;
        if (texture_identity_matches(e, tmu, u, pal_key))
            return e;
        link = e->hash_next;
    }
    return NULL;
}

static void texture_hash_insert(tex_cache_t *e)
{
    unsigned bucket = texture_entry_hash(e);
    int ix = (int)(e - s_tex_cache);
    e->hash_next = s_tex_hash[bucket];
    s_tex_hash[bucket] = ix + 1;
}

static void texture_hash_remove(tex_cache_t *e)
{
    unsigned bucket;
    int *link;
    int target;

    if (!e->used) return;
    bucket = texture_entry_hash(e);
    target = (int)(e - s_tex_cache) + 1;
    link = &s_tex_hash[bucket];
    while (*link) {
        tex_cache_t *cur = &s_tex_cache[*link - 1];
        if (*link == target) {
            *link = cur->hash_next;
            e->hash_next = 0;
            return;
        }
        link = &cur->hash_next;
    }
}

static void texture_unbind(tex_cache_t *e)
{
    int i;
    for (i = 0; i < VGL_TMUS; i++)
        if (s_bound_tex[i] == e)
            s_bound_tex[i] = NULL;
}

static uint64_t texture_palette_key(int tmu, const vgl_tmu_t *u)
{
    const uint8_t *p;
    /* A 64-bit FNV-1a is only a prefilter for the exact memcmp below; palette
     * content equality never rests on the hash. */
    uint64_t hash = 1469598103934665603ull;
    unsigned i;

    if ((u->format != VGL_TEXFMT_P_8 && u->format != VGL_TEXFMT_AP_88) ||
        !u->palette_valid)
        return 0;
    if (s_palette_seen_ver[tmu] == u->pal_ver)
        return s_palette_current_key[tmu];
    p = (const uint8_t *)u->palette;
    for (i = 0; i < sizeof u->palette; i++) {
        hash ^= p[i];
        hash *= 1099511628211ull;
    }
    for (i = 0; i < s_palette_key_count; i++) {
        if (s_palette_keys[i].hash == hash &&
            memcmp(s_palette_keys[i].rgba, u->palette,
                   sizeof u->palette) == 0) {
            s_palette_seen_ver[tmu] = u->pal_ver;
            s_palette_current_key[tmu] = i + 1;
            return i + 1;
        }
    }
    if (s_palette_key_count < GPU_PALETTE_KEYS) {
        i = s_palette_key_count++;
        s_palette_keys[i].hash = hash;
        memcpy(s_palette_keys[i].rgba, u->palette, sizeof u->palette);
        s_palette_current_key[tmu] = i + 1;
    } else {
        /* Exact interning is an optimisation, never a content authority. If a
         * title exceeds the measured 40 unique Offroad palettes and fills the
         * table, retain correctness with a generation-unique non-reused key. */
        s_palette_current_key[tmu] = (1ull << 63) |
            ((uint64_t)(unsigned)tmu << 32) | u->pal_ver;
    }
    s_palette_seen_ver[tmu] = u->pal_ver;
    return s_palette_current_key[tmu];
}

/* The HD replacement for the chain a unit holds, by the content of its
 * largest level, or NULL. A mipmapped texture is usually split across both
 * units, even levels on one and odd on the other, and blended by LOD: the
 * half holding the largest level takes the picture (and every level of its
 * chain from it), the other keeps the game's own, and close up, where the
 * picture matters, the blend is all the first. */
/* The material class of the chain a unit holds, by the same key, of its
 * sharpest PRESENT level: the unit holding a split chain's odd half has no
 * largest level, and the host registers each texture's second level too. */
static int class_for(const vgl_tmu_t *u, uint64_t *key_out)
{
    int L = u->lvl_first;
    uint64_t n, key;

    *key_out = 0;
    if (!vgl_class_count() || L < 0 || L > VGL_MAX_LOD || u->lod_off[L] < 0 ||
        !u->mem)
        return 0;
    n = (uint64_t)u->lod_w[L] * u->lod_h[L] * u->bpp;
    if ((uint64_t)u->base + (uint32_t)u->lod_off[L] + n > u->mem_bytes)
        return 0;
    key = vgl_hd_key(u->format, u->lod_w[L], u->lod_h[L],
                     u->mem + u->base + (uint32_t)u->lod_off[L], (size_t)n);
    *key_out = key;
    return vgl_class_find(key);
}

/* The class of what texture_for() last gave each unit: 0 when that was the
 * white stand-in, whose early returns leave s_bound_tex at the texture
 * before. */
static int s_unit_cls[2];
static uint64_t s_unit_key[2];
static int s_unit_cut[2];

int texture_cut(int tmu)
{
    return s_unit_cut[tmu & 1];
}

int texture_class(int tmu)
{
    return s_unit_cls[tmu & 1];
}

uint64_t texture_class_key(int tmu)
{
    return s_unit_key[tmu & 1];
}

/* F10's log: each texture once, with where it was first drawn, so a
 * surface in a screenshot can be told by name (materials_auto.txt lists the
 * keys). */
void texture_class_tell(int tmu, float x, float y, float oow)
{
    tex_cache_t *e = s_bound_tex[tmu];
    static unsigned told;

    if (!e || e->cls_told || !e->cls_key || told >= 4000)
        return;
    e->cls_told = 1;
    told++;
    vgl_log(0, "class view: key %016llx class %d first drawn at %.0f,%.0f "
               "(1/w %.5f), unit %d, unit 0 combine %d", (unsigned long long)e->cls_key,
            e->cls, (double)x, (double)y, (double)oow, tmu, vgl.tmu[0].c_func);
}

static const vgl_hd_t *hd_for(const vgl_tmu_t *u, int *shift)
{
    int L = u->large_lod, w, h, k;
    uint64_t n;
    const vgl_hd_t *hd;

    if (g_vanilla || !vgl_hd_count() || L < 0 || L > VGL_MAX_LOD || u->lod_off[L] < 0 ||
        !u->mem)
        return NULL;
    w = u->lod_w[L];
    h = u->lod_h[L];
    n = (uint64_t)w * (uint64_t)h * u->bpp;
    if ((uint64_t)u->base + (uint32_t)u->lod_off[L] + n > u->mem_bytes)
        return NULL;
    {
        uint64_t key = vgl_hd_key(u->format, w, h,
                                  u->mem + u->base + (uint32_t)u->lod_off[L],
                                  (size_t)n);
        hd = vgl_hd_find(key);
        /* Verbose only: every texture looked for and what it hashed to, so
         * a picture that never takes shows as a key the host never sent. */
        vgl_log(1, "hd: base 0x%08lx format %d %dx%d lod %d..%d mask %d key "
                "%08lx%08lx%s", (unsigned long)u->base, u->format, w, h,
                u->large_lod, u->small_lod, u->even_odd,
                (unsigned long)(key >> 32), (unsigned long)key,
                hd ? " -> picture" : "");
    }
    if (!hd)
        return NULL;
    for (k = 1; k <= 4; k++)
        if (hd->w == w << k && hd->h == h << k) {
            *shift = k;
            return hd;
        }
    return NULL;
}

int texture_hd(int tmu, int *large_lod)
{
    const tex_cache_t *e = s_bound_tex[tmu];

    if (!e || !e->hd)
        return 0;
    *large_lod = e->large_lod;
    return e->hd_shift;
}

static SDL_GPUTexture *texture_load(int tmu);

SDL_GPUTexture *texture_for(int tmu)
{
    SDL_GPUTexture *t = texture_load(tmu);
    const tex_cache_t *e = s_bound_tex[tmu];

    s_unit_cls[tmu & 1] = t != s_white && e && e->texture == t ? e->cls : 0;
    s_unit_key[tmu & 1] = s_unit_cls[tmu & 1] ? e->cls_key : 0;
    s_unit_cut[tmu & 1] = t != s_white && e && e->texture == t ? e->cut : 0;
    return t;
}

static SDL_GPUTexture *texture_load(int tmu)
{
    const vgl_tmu_t *u = &vgl.tmu[tmu];
    tex_cache_t *slot = NULL;
    uint64_t pal_key;
    uint32_t dirty_mips = ~0u;
    int i, new_identity, hd_shift = 0, cls = 0, cls_told = 0;
    uint64_t cls_key = 0;
    const vgl_hd_t *hd = NULL;
    LARGE_INTEGER begin, end;

    if (!u->valid || u->lvl_first < 0) return s_white;
    pal_key = texture_palette_key(tmu, u);
    slot = s_bound_tex[tmu];
    if (!slot || !texture_identity_matches(slot, tmu, u, pal_key))
        slot = texture_hash_find(tmu, u, pal_key);
    if (slot && slot->mem_ver == u->mem_ver && slot->hd_gen == s_hd_gen) {
        slot->age = ++s_age;
        s_bound_tex[tmu] = slot;
        return slot->texture;
    }
    if (slot) {
        dirty_mips = slot->hd_gen != s_hd_gen
            ? ~0u : vgl_tex_dirty_mips(tmu, slot->mem_ver);
        if (!dirty_mips) {
            /* Writes elsewhere in this TMU do not invalidate this identity. */
            slot->mem_ver = u->mem_ver;
            slot->age = ++s_age;
            s_bound_tex[tmu] = slot;
            return slot->texture;
        }
    }
    if (!slot) {
        for (i = 0; i < GPU_TEX_CACHE; i++) {
            if (!s_tex_cache[i].used) {
                slot = &s_tex_cache[i];
                break;
            }
            if (!slot || s_tex_cache[i].age < slot->age)
                slot = &s_tex_cache[i];
        }
    }
    if (!slot) return s_white;

    QueryPerformanceCounter(&begin);

    /* A cache replacement or refresh may release or overwrite a texture used
     * by the pending CPU-side batch. Record that draw first; the following
     * copy then remains ordered after it in the same GPU command buffer. The
     * same holds for the 2D run's recorded batches. */
    flush_batch();
    run_draw();
    new_identity = !texture_identity_matches(slot, tmu, u, pal_key);
    if (new_identity)
        dirty_mips = ~0u;
    /* Whether this is a texture the player has redrawn larger: decided by
     * the largest level's content, so again whenever that level changes. */
    if (new_identity || (dirty_mips & (1u << u->large_lod))) {
        hd = hd_for(u, &hd_shift);
        if (!new_identity && (hd != slot->hd || hd_shift != slot->hd_shift)) {
            new_identity = 1;           /* a different size of texture      */
            dirty_mips = ~0u;
        }
    } else {
        hd = slot->hd;
        hd_shift = slot->hd_shift;
    }
    if (new_identity || (dirty_mips & (1u << (u->lvl_first >= 0 ? u->lvl_first
                                                                : u->large_lod)))) {
        cls = class_for(u, &cls_key);
        cls_told = 0;
    } else {
        cls = slot->cls;
        cls_key = slot->cls_key;
        cls_told = slot->cls_told;
    }

    /* The texture is deliberately 256-wide (or its aspect-ratio counterpart)
     * with absolute Glide LOD numbers as GPU mip indices. Split even/odd chains
     * can then use SampleLevel without repacking either half. Uploads and the
     * draws which consume them stay ordered in one command buffer. Paletted
     * variants are cached by exact palette content: Offroad alternates 40
     * palettes across 158,094 downloads, so a generation counter would turn
     * every return to existing content into a full decode and upload. */
    if (new_identity) {
        texture_hash_remove(slot);
        texture_unbind(slot);
        if (slot->texture) SDL_ReleaseGPUTexture(device(), slot->texture);
        memset(slot, 0, sizeof *slot);
        if (hd) {
            /* The HD picture at mip 0 and its chain under it, as far as the
             * game's own chain reaches: mip m is Glide level
             * large_lod + m - shift. */
            int levels = hd_shift + (u->small_lod - u->large_lod) + 1, m;

            if (levels > hd->levels)
                levels = hd->levels;
            slot->texture = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                         (unsigned)hd->w, (unsigned)hd->h,
                                         (unsigned)levels);
            if (!slot->texture) goto fail;
            /* Larger than half the upload arena: its own transfer, waited
             * for, which is still before any draw that samples it. */
            for (m = 0; m < levels; m++) {
                unsigned lw = (unsigned)hd->lw[m], lh = (unsigned)hd->lh[m];
                int ok = (uint64_t)lw * lh * 4u > 4u * 1024u * 1024u
                    ? upload_rgba(slot->texture, (unsigned)m, lw, lh, hd->px[m])
                    : queue_rgba(slot->texture, (unsigned)m, lw, lh, hd->px[m]);
                if (!ok)
                    goto fail;
            }
            {
                static unsigned seen;
                vgl_log_capped(&seen, 64, "hd: tmu %d base 0x%08lx drawn from "
                               "a %dx%d picture", tmu, (unsigned long)u->base,
                               hd->w, hd->h);
            }
        } else {
            slot->texture = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                         u->lod_w[0], u->lod_h[0],
                                         VGL_MAX_LOD + 1);
            if (!slot->texture) goto fail;
        }
    }
    /* An HD texture's picture is the player's, whatever the game writes
     * around it; the game's own levels are uploaded only without one. */
    {
        int was_cut = new_identity ? 0 : slot->cut;

        if (!hd && !queue_texture_mips(slot->texture, tmu, dirty_mips))
            goto fail;
        slot->cut = hd ? 0 : (was_cut || g_tex_cut);
    }
    slot->hd = hd;
    slot->hd_shift = hd ? hd_shift : 0;
    slot->hd_gen = s_hd_gen;
    slot->cls = cls;
    slot->cls_key = cls_key;
    slot->cls_told = cls_told;
    slot->used = 1; slot->tmu = tmu; slot->base = u->base;
    slot->even_odd = u->even_odd;
    slot->small_lod = u->small_lod; slot->large_lod = u->large_lod;
    slot->aspect = u->aspect; slot->format = u->format;
    slot->mem_ver = u->mem_ver;
    slot->pal_key = pal_key;
    slot->age = ++s_age;
    if (new_identity)
        texture_hash_insert(slot);
    s_bound_tex[tmu] = slot;
    QueryPerformanceCounter(&end);
    if (elapsed_ms(begin, end) >= GPU_HITCH_LOG_MS)
        vgl_log(0, "gpu: slow texture resolve at frame %llu: tmu %d base "
                   "0x%08lx lod %d..%d mask %d, %.3f ms",
                (unsigned long long)s_frame_index, tmu,
                (unsigned long)u->base, u->large_lod, u->small_lod,
                u->even_odd, elapsed_ms(begin, end));
    return slot->texture;

fail:
    texture_hash_remove(slot);
    texture_unbind(slot);
    if (slot->texture) SDL_ReleaseGPUTexture(device(), slot->texture);
    memset(slot, 0, sizeof *slot);
    gpu_failed(GF_UPLOAD);
    return s_white;
}

void gpu_tex_release(void)
{
    int i;
    for (i = 0; i < GPU_TEX_CACHE; i++) {
        if (s_tex_cache[i].texture)
            SDL_ReleaseGPUTexture(device(), s_tex_cache[i].texture);
        memset(&s_tex_cache[i], 0, sizeof s_tex_cache[i]);
    }
    memset(s_tex_hash, 0, sizeof s_tex_hash);
    memset(s_bound_tex, 0, sizeof s_bound_tex);
    memset(s_palette_keys, 0, sizeof s_palette_keys);
    s_palette_key_count = 0;
    memset(s_palette_seen_ver, 0, sizeof s_palette_seen_ver);
    memset(s_palette_current_key, 0, sizeof s_palette_current_key);
}
