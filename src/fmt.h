/* fmt.h -- bounded formatting where a shortened result is acceptable.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * snprintf into a fixed buffer is the house idiom, and GCC's
 * -Wformat-truncation is what catches the call that can silently cut a path
 * short and so name a different file. Such calls check snprintf's return
 * value and refuse. Text a person only reads -- a message, a label -- loses
 * nothing that matters when a long name shortens it; text_fmt() says so at
 * the call, which keeps the warning meaningful for the calls that must not
 * truncate.
 */
#ifndef VCT_FMT_H
#define VCT_FMT_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __MINGW_PRINTF_FORMAT
#define VCT_FMT_PRINTF __MINGW_PRINTF_FORMAT
#else
#define VCT_FMT_PRINTF printf
#endif

/* snprintf for text whose end may be cut off at `cap` bytes. */
static inline void text_fmt(char *dst, size_t cap, const char *fmt, ...)
    __attribute__((format(VCT_FMT_PRINTF, 3, 4)));

static inline void text_fmt(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;

    if (!cap)
        return;
    va_start(ap, fmt);
    vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
}

#endif /* VCT_FMT_H */
