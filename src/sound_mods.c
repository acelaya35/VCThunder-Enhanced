/* sound_mods.c -- [mods] sounds: the games' sounds from mods/.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Every sound both titles play is 16-bit mono PCM in game memory, handed to
 * this host's mixer by pointer (Hydro's _audio_dspcmd_Play, Offroad's
 * Audiolib Allocate). A sound is named by its content: the 64-bit FNV-1a of
 * its bytes, as 16 hex digits, the key `extract` ends each WAV's name with
 * (<anything>_<key>.wav, or just <key>.wav). A WAV anywhere under
 * <mods_dir>/<title>/, of any rate, mono or stereo 16-bit PCM, plays in place
 * of the sound with its key -- unless it is still exactly what `extract`
 * wrote (mods_files.c), which would only replace a sound with itself.
 *
 * Hashing a sound costs its length, and race music is megabytes, so a sound
 * is hashed once per place it lives: a small table remembers each pointer
 * and length with a cheap fingerprint of 17 samples, and only a pointer whose
 * fingerprint changed -- a buffer refilled at a load -- is hashed again.
 * Replacements are found and read in one walk at startup, so nothing touches
 * the disk while the game plays.
 *
 * Callers ask after any held-thread check (an in-between picture's sound
 * commands are dropped before they reach here) and after everything that
 * keys on the game's own pointer, such as Hydro's loop flags.
 */
#include "vcthunder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SM_SEEN_CAP  2048u              /* power of two                     */
#define SM_WAV_MAX   (64u * 1024u * 1024u)
#define SM_REPORT    64u                /* sounds logged as they first play */

typedef struct {
    uint64_t   hash;
    sound_mod_t snd;
} sm_mod_t;

typedef struct {
    const int16_t *pcm;
    uint32_t       bytes;
    uint32_t       spot;
    uint64_t       hash;
    int            used;
} sm_seen_t;

static CRITICAL_SECTION s_cs;
static int       s_on;
static char      s_dir[MAX_PATH];       /* <mods_dir>\<title>                */
static sm_mod_t *s_mods;
static unsigned  s_nmods;
static sm_seen_t s_seen[SM_SEEN_CAP];
static unsigned  s_hashed, s_played_mod;

static uint64_t fnv1a64(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 14695981039346656037ULL;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* 17 samples across the sound: what a refilled buffer cannot keep. */
static uint32_t spot(const int16_t *pcm, uint32_t frames)
{
    uint32_t h = 2166136261u, i;

    for (i = 0; i <= 16u; i++) {
        uint16_t s = (uint16_t)pcm[(uint64_t)(frames - 1u) * i / 16u];

        h = (h ^ s) * 16777619u;
    }
    return h;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* A WAV as 16-bit mono at its own rate, stereo averaged. 0, having said
 * why, for anything else. */
static int load_wav(const char *path, sound_mod_t *out)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long n;
    size_t at;
    uint32_t rate = 0, data = 0, data_n = 0;
    uint16_t tag = 0, ch = 0, bits = 0;
    int ok = 0;

    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 44 &&
        (uint32_t)n <= SM_WAV_MAX && fseek(f, 0, SEEK_SET) == 0 &&
        (b = (uint8_t *)malloc((size_t)n)) != NULL &&
        fread(b, 1, (size_t)n, f) == (size_t)n &&
        !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) {
        for (at = 12; at + 8 <= (size_t)n; ) {
            uint32_t len = rd32(b + at + 4);

            if (len > (size_t)n - at - 8)
                len = (uint32_t)((size_t)n - at - 8);   /* a short last chunk */
            if (!memcmp(b + at, "fmt ", 4) && len >= 16) {
                tag = rd16(b + at + 8);
                ch = rd16(b + at + 10);
                rate = rd32(b + at + 12);
                bits = rd16(b + at + 22);
            } else if (!memcmp(b + at, "data", 4)) {
                data = (uint32_t)(at + 8);
                data_n = len;
            }
            at += 8 + (size_t)len + (len & 1u);
        }
        if (tag != 1 || bits != 16 || (ch != 1 && ch != 2) || !rate ||
            !data || data_n < 2u * ch) {
            LOGW("sound mods: %s is not 16-bit PCM mono or stereo; skipped",
                 path);
        } else {
            uint32_t frames = data_n / (2u * ch), i;
            int16_t *pcm = (int16_t *)malloc((size_t)frames * 2u);

            if (pcm) {
                for (i = 0; i < frames; i++) {
                    const uint8_t *s = b + data + (size_t)i * 2u * ch;
                    int32_t v = (int16_t)rd16(s);

                    if (ch == 2)
                        v = (v + (int16_t)rd16(s + 2)) / 2;
                    pcm[i] = (int16_t)v;
                }
                out->pcm = pcm;
                out->frames = frames;
                out->rate = rate;
                ok = 1;
            }
        }
    }
    free(b);
    fclose(f);
    return ok;
}

/* <anything>_<16 hex>.wav or <16 hex>.wav: the key. */
static int parse_name(const char *name, uint64_t *out)
{
    size_t len = strlen(name);
    const char *k;
    uint64_t v = 0;
    int i;

    if (len < 20 || _stricmp(name + len - 4, ".wav"))
        return 0;
    k = name + len - 20;
    if (k != name && k[-1] != '_')
        return 0;
    for (i = 0; i < 16; i++) {
        char c = k[i];
        unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0') :
                     c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10) :
                     c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 16u;

        if (d > 15u)
            return 0;
        v = v << 4 | d;
    }
    *out = v;
    return 1;
}

static int mod_cmp(const void *a, const void *b)
{
    uint64_t x = ((const sm_mod_t *)a)->hash, y = ((const sm_mod_t *)b)->hash;

    return x < y ? -1 : x > y;
}

static const sound_mod_t *mod_of(uint64_t hash)
{
    unsigned lo = 0, hi = s_nmods;

    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;

        if (s_mods[mid].hash == hash)
            return &s_mods[mid].snd;
        if (s_mods[mid].hash < hash)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static unsigned s_cap;

static int visit(void *ctx, const char *path, const char *name)
{
    sm_mod_t m;

    (void)ctx;
    if (!parse_name(name, &m.hash) || !load_wav(path, &m.snd))
        return 0;
    /* Exported at a guessed rate (asset_extract.c): its pitch is relative
     * to that, and it plays at the game's own rate scaled by it. */
    m.snd.rel = strstr(name, "_unknownrate_") ? 22050u : 0u;
    if (s_nmods == s_cap) {
        unsigned nc = s_cap ? s_cap * 2u : 64u;
        sm_mod_t *g = (sm_mod_t *)realloc(s_mods, nc * sizeof *g);

        if (!g) {
            free((void *)m.snd.pcm);
            return 0;
        }
        s_mods = g;
        s_cap = nc;
    }
    s_mods[s_nmods++] = m;
    LOGI("sound mods: %s replaces %016llx (%u frames at %u Hz)", name,
         (unsigned long long)m.hash, m.snd.frames, m.snd.rate);
    return 1;
}

void sound_mods_install(void)
{
    mods_manifest_t *man;
    unsigned unedited = 0;

    InitializeCriticalSection(&s_cs);
    if (!g_cfg.mod_sounds)
        return;
    if (snprintf(s_dir, sizeof s_dir, "%s\\%s", g_cfg.mods_dir, G->id) >=
        (int)sizeof s_dir) {
        LOGE("sound mods: '%s\\%s' is too long a path; off", g_cfg.mods_dir,
             G->id);
        return;
    }
    man = mods_manifest_load(s_dir);
    mods_walk(s_dir, ".wav", man, visit, NULL, &unedited);
    mods_manifest_free(man);
    if (s_nmods > 1)
        qsort(s_mods, s_nmods, sizeof *s_mods, mod_cmp);
    s_on = s_nmods != 0;
    LOGI("sound mods: %u replacement(s) under %s (%u exported sound(s) "
         "unedited)", s_nmods, s_dir, unedited);
}

uint32_t sound_mod_rate(const sound_mod_t *m, uint32_t game_rate)
{
    if (!m->rel)
        return m->rate;
    return (uint32_t)((uint64_t)game_rate * m->rate / m->rel);
}

const sound_mod_t *sound_mod_find(const int16_t *pcm, uint32_t bytes,
                                  uint32_t rate)
{
    uint32_t frames = bytes / 2u, fp, slot, k;
    sm_seen_t *e = NULL;
    uint64_t hash;
    int fresh = 0;

    if (!s_on || !pcm || frames < 2u)
        return NULL;
    fp = spot(pcm, frames);
    EnterCriticalSection(&s_cs);
    slot = (uint32_t)(((uintptr_t)pcm >> 1) * 2654435761u) & (SM_SEEN_CAP - 1u);
    for (k = 0; k < SM_SEEN_CAP; k++) {
        sm_seen_t *c = &s_seen[(slot + k) & (SM_SEEN_CAP - 1u)];

        if (!c->used || (c->pcm == pcm && c->bytes == bytes)) {
            e = c;
            break;
        }
    }
    if (!e)                             /* full: the slot this pointer hashes to */
        e = &s_seen[slot];
    if (!e->used || e->pcm != pcm || e->bytes != bytes || e->spot != fp) {
        e->pcm = pcm;
        e->bytes = bytes;
        e->spot = fp;
        e->hash = fnv1a64(pcm, (size_t)frames * 2u);
        e->used = 1;
        s_hashed++;
        fresh = 1;
    }
    hash = e->hash;
    LeaveCriticalSection(&s_cs);

    /* What the game actually plays, for matching against the export's
     * names when a replacement does not take: the first few, once each. */
    if (fresh && s_hashed <= SM_REPORT)
        LOGI("sound mods: game sound %016llx, %u bytes at %u Hz%s",
             (unsigned long long)hash, bytes, rate,
             mod_of(hash) ? " (replaced)" : "");
    if (mod_of(hash))
        s_played_mod++;
    return mod_of(hash);
}
