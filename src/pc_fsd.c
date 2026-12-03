/* pc_fsd.c -- the player's own Hydro.fsd, the PC release's archive, read.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * [paths] pc_hydro_fsd names it. Nothing of it is copied anywhere: what is
 * read is unpacked in memory as it is asked for.
 *
 *   "FSD", 2; then 0x800 entries of 16 bytes: the hash of the upper-case
 *   path (each byte, signed, added shifted 0, 8, 16, 24, 0, ... bits, then
 *   the path's length), its offset, its size and its first block; then
 *   0x8000 32-bit block offsets. A first block of 0 is a file stored whole
 *   at its offset. Otherwise the file is 8 KiB blocks from the table, each
 *   the bytes to the next block's offset: 8 KiB or more is stored, less is
 *   EDL1 (edl.c).
 */
#include "vcthunder.h"
#include "edl.h"
#include "pc_fsd.h"

#include <stdlib.h>
#include <string.h>

#define FSD_ENTRIES 0x800u
#define FSD_BLOCKS  0x8000u
#define FSD_HEAD    (4u + FSD_ENTRIES * 16u + FSD_BLOCKS * 4u)
#define FSD_BLOCK   0x2000u

static HANDLE s_h = INVALID_HANDLE_VALUE;
static uint32_t s_ent[FSD_ENTRIES][4];
static uint32_t *s_blk;
static uint64_t s_size;
static CRITICAL_SECTION s_cs;
static int s_cs_ready;
/* The last block unpacked, as a file is read in order. */
static uint32_t s_cached = 0xffffffffu;
static uint8_t s_block[FSD_BLOCK];
static uint8_t s_packed[FSD_BLOCK];

uint32_t pc_fsd_hash(const char *path)
{
    uint32_t h = 0;
    unsigned sh = 0, n = 0;

    for (; *path; path++, n++) {
        int c = (unsigned char)*path;

        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        if (c == '/')
            c = '\\';
        h += (uint32_t)((int32_t)(int8_t)c << sh);
        sh = sh == 24 ? 0 : sh + 8;
    }
    return h + n;
}

static int read_at(uint64_t off, void *out, DWORD n)
{
    LARGE_INTEGER li;
    DWORD got = 0;

    li.QuadPart = (LONGLONG)off;
    return SetFilePointerEx(s_h, li, NULL, FILE_BEGIN) &&
           ReadFile(s_h, out, n, &got, NULL) && got == n;
}

int pc_fsd_open(const char *path)
{
    char magic[4];
    LARGE_INTEGER sz;

    if (s_h != INVALID_HANDLE_VALUE)
        return 1;
    if (!s_cs_ready) {
        InitializeCriticalSection(&s_cs);
        s_cs_ready = 1;
    }
    if (!path || !path[0])
        return 0;
    s_h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
    if (s_h == INVALID_HANDLE_VALUE) {
        LOGW("pc_hydro_fsd: cannot open %s", path);
        return 0;
    }
    if (!GetFileSizeEx(s_h, &sz) || (uint64_t)sz.QuadPart < FSD_HEAD ||
        !(s_blk = (uint32_t *)malloc(FSD_BLOCKS * 4u)) ||
        !read_at(0, magic, 4) || memcmp(magic, "FSD\x02", 4) ||
        !read_at(4, s_ent, sizeof s_ent) ||
        !read_at(4 + sizeof s_ent, s_blk, FSD_BLOCKS * 4u)) {
        LOGW("pc_hydro_fsd: %s is not the PC release's Hydro.fsd", path);
        CloseHandle(s_h);
        s_h = INVALID_HANDLE_VALUE;
        free(s_blk);
        s_blk = NULL;
        return 0;
    }
    s_size = (uint64_t)sz.QuadPart;
    LOGI("pc_hydro_fsd: %s open", path);
    return 1;
}

static int find(uint32_t hash)
{
    unsigned i;

    for (i = 0; i < FSD_ENTRIES && s_ent[i][0]; i++)
        if (s_ent[i][0] == hash)
            return (int)i;
    return -1;
}

int pc_fsd_size(const char *path, uint32_t *size)
{
    int i;

    if (s_h == INVALID_HANDLE_VALUE || (i = find(pc_fsd_hash(path))) < 0)
        return 0;
    *size = s_ent[i][2];
    return 1;
}

/* Block k unpacked into s_block: its length, or 0. */
static uint32_t block(uint32_t k)
{
    uint32_t a, n;
    long got;

    if (k == s_cached)
        return FSD_BLOCK;
    if (k + 1 >= FSD_BLOCKS)
        return 0;
    a = s_blk[k];
    n = s_blk[k + 1] - a;
    if (s_blk[k + 1] < a || (uint64_t)a + (n < FSD_BLOCK ? n : FSD_BLOCK) > s_size)
        return 0;
    if (n >= FSD_BLOCK) {
        if (!read_at(a, s_block, FSD_BLOCK))
            return 0;
    } else {
        if (!read_at(a, s_packed, n))
            return 0;
        got = edl_unpack(s_packed, n, s_block, FSD_BLOCK);
        if (got <= 0)
            return 0;
        /* A file's last block may be short; the rest reads as zeros. */
        if (got < (long)FSD_BLOCK)
            memset(s_block + got, 0, FSD_BLOCK - (size_t)got);
    }
    s_cached = k;
    return FSD_BLOCK;
}

int pc_fsd_read(const char *path, uint64_t off, void *out, size_t n)
{
    uint8_t *o = (uint8_t *)out;
    uint32_t size, first;
    int i, ok = 1;

    if (s_h == INVALID_HANDLE_VALUE || (i = find(pc_fsd_hash(path))) < 0)
        return 0;
    size = s_ent[i][2];
    first = s_ent[i][3];
    if (off > size || n > size - off)
        return 0;
    EnterCriticalSection(&s_cs);
    if (!first) {
        ok = read_at((uint64_t)s_ent[i][1] + off, out, (DWORD)n);
    } else {
        while (n && ok) {
            uint32_t k = first + (uint32_t)(off / FSD_BLOCK);
            uint32_t at = (uint32_t)(off % FSD_BLOCK);
            size_t take = FSD_BLOCK - at < n ? FSD_BLOCK - at : n;

            if (!block(k)) {
                ok = 0;
                break;
            }
            memcpy(o, s_block + at, take);
            o += take;
            off += take;
            n -= take;
        }
    }
    LeaveCriticalSection(&s_cs);
    return ok;
}
