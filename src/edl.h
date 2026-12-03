/* edl.h -- EDL1, the packing of the PC release's Hydro.fsd blocks (edl.c).
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 */
#ifndef VCT_EDL_H
#define VCT_EDL_H

#include <stddef.h>
#include <stdint.h>

/* Unpacks one EDL1 stream of n bytes into dst (cap bytes). Returns the
 * bytes written, or -1 for a stream that is not EDL1 or does not read. */
long edl_unpack(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);

#endif
