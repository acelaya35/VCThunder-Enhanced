/* pc_fsd.h -- the player's own Hydro.fsd (pc_fsd.c).
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 */
#ifndef VCT_PC_FSD_H
#define VCT_PC_FSD_H

#include <stddef.h>
#include <stdint.h>

/* Opens it once; 1 when it is open. */
int      pc_fsd_open(const char *path);
/* A path's hash, as the archive keys its files ("H:\ART\HT.R2"). */
uint32_t pc_fsd_hash(const char *path);
/* A file's size; 0 when it is not there. */
int      pc_fsd_size(const char *path, uint32_t *size);
/* n bytes of a file from off; 0 on any failure. */
int      pc_fsd_read(const char *path, uint64_t off, void *out, size_t n);

#endif
