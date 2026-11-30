/* mods_files.c -- what is in <mods_dir>\<title>, and which of it is edited.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * `extract` (asset_extract.c) writes the game's assets there with a
 * manifest.txt naming each file's size and time as written. A file still at
 * that size and time is the game's own data again, and loading it would
 * change nothing but the startup time, so only files that differ, or that
 * the manifest does not name (added by hand), count as mods. Both loaders,
 * sound_mods.c and tex_mods.c, walk the folder through here.
 */
#include "vcthunder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char    *rel;
    uint64_t size, mtime;
} mf_entry_t;

struct mods_manifest {
    mf_entry_t *e;
    size_t      n;
    char       *text;
};

static int ent_cmp(const void *a, const void *b)
{
    return _stricmp(((const mf_entry_t *)a)->rel, ((const mf_entry_t *)b)->rel);
}

mods_manifest_t *mods_manifest_load(const char *root)
{
    char path[MAX_PATH];
    mods_manifest_t *m;
    FILE *f;
    long n;
    char *line, *next;
    size_t cap = 0;

    if (snprintf(path, sizeof path, "%s\\manifest.txt", root) >= (int)sizeof path)
        return NULL;
    f = fopen(path, "rb");
    if (!f)
        return NULL;
    m = (mods_manifest_t *)calloc(1, sizeof *m);
    if (!m || fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 ||
        fseek(f, 0, SEEK_SET) || !(m->text = (char *)malloc((size_t)n + 1)) ||
        fread(m->text, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        mods_manifest_free(m);
        return NULL;
    }
    fclose(f);
    m->text[n] = '\0';
    for (line = m->text; line && *line; line = next) {
        char *field[5];
        int k;

        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        if (line[0] == '#')
            continue;
        /* kind key size mtime rel */
        field[0] = line;
        for (k = 1; k < 5; k++) {
            char *tab = strchr(field[k - 1], '\t');
            if (!tab)
                break;
            *tab = '\0';
            field[k] = tab + 1;
        }
        if (k < 5)
            continue;
        field[4][strcspn(field[4], "\r")] = '\0';
        if (m->n == cap) {
            mf_entry_t *g;
            cap = cap ? cap * 2 : 1024;
            g = (mf_entry_t *)realloc(m->e, cap * sizeof *g);
            if (!g)
                break;
            m->e = g;
        }
        m->e[m->n].rel = field[4];
        m->e[m->n].size = strtoull(field[2], NULL, 10);
        m->e[m->n].mtime = strtoull(field[3], NULL, 10);
        m->n++;
    }
    if (m->n > 1)
        qsort(m->e, m->n, sizeof *m->e, ent_cmp);
    return m;
}

void mods_manifest_free(mods_manifest_t *m)
{
    if (!m)
        return;
    free(m->e);
    free(m->text);
    free(m);
}

int mods_edited(const mods_manifest_t *m, const char *rel, uint64_t size,
                uint64_t mtime)
{
    size_t lo = 0, hi;

    if (!m)
        return 1;
    hi = m->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = _stricmp(m->e[mid].rel, rel);

        if (!c)
            return m->e[mid].size != size || m->e[mid].mtime != mtime;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 1;                           /* not exported: added by hand      */
}

static unsigned walk(const char *root, const char *rel, const char *ext,
                     const mods_manifest_t *man, mods_visit_fn fn, void *ctx,
                     unsigned depth, unsigned *skipped)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    unsigned found = 0;
    size_t extn = strlen(ext);

    if (depth > 8 ||
        snprintf(pat, sizeof pat, "%s%s%s\\*", root, *rel ? "\\" : "", rel) >=
            (int)sizeof pat)
        return 0;
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        char sub[MAX_PATH], full[MAX_PATH];
        size_t len = strlen(fd.cFileName);

        if (fd.cFileName[0] == '.')
            continue;
        if (snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "\\" : "",
                     fd.cFileName) >= (int)sizeof sub ||
            snprintf(full, sizeof full, "%s\\%s", root, sub) >= (int)sizeof full)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            found += walk(root, sub, ext, man, fn, ctx, depth + 1, skipped);
            continue;
        }
        if (len <= extn || _stricmp(fd.cFileName + len - extn, ext))
            continue;
        {
            uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
            uint64_t mtime = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 |
                             fd.ftLastWriteTime.dwLowDateTime;

            if (!mods_edited(man, sub, size, mtime)) {
                (*skipped)++;
                continue;
            }
        }
        found += fn(ctx, full, fd.cFileName) ? 1u : 0u;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

unsigned mods_walk(const char *root, const char *ext,
                   const mods_manifest_t *man, mods_visit_fn fn, void *ctx,
                   unsigned *unedited)
{
    unsigned skipped = 0, n = walk(root, "", ext, man, fn, ctx, 0, &skipped);

    if (unedited)
        *unedited = skipped;
    return n;
}
