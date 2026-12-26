/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs_text.h - text helpers for VFS read handlers.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_VFS_TEXT_H_
#define TIKU_VFS_TEXT_H_

#include <stddef.h>
#include <stdio.h>

/**
 * @brief Append formatted text to a listing of any length.
 *
 * Text past @p max is counted and not stored, so @p at ends as the full
 * length a read handler returns.
 *
 * @param buf  The listing's buffer
 * @param max  Capacity of @p buf in bytes
 * @param at   A size_t variable: the listing's length so far, moved on by
 *             the length of the text
 */
#define TIKU_VFS_PUT(buf, max, at, ...)                                      \
    do {                                                                     \
        int put_ = snprintf(((at) < (max)) ? (buf) + (at) : NULL,            \
                            ((at) < (max)) ? (max) - (at) : 0u,              \
                            __VA_ARGS__);                                    \
        if (put_ > 0) {                                                      \
            (at) += (size_t)put_;                                            \
        }                                                                    \
    } while (0)

/** @brief Room for a 64-bit count in decimal: 20 digits and a NUL. */
#define TIKU_VFS_U64_MAX  21u

/**
 * @brief Render @p value in decimal, to print with "%s".
 *
 * newlib-nano's printf has no "ll" length.  It prints "lu" for "%llu" and
 * takes no argument, so each conversion after it reads the wrong one, and a
 * "%s" follows part of the count as an address.
 *
 * @param text   TIKU_VFS_U64_MAX bytes; the digits end at its last one
 * @param value  The count
 * @return The first digit, inside @p text
 */
static inline const char *
tiku_vfs_u64(char *text, unsigned long long value)
{
    char *p = text + TIKU_VFS_U64_MAX - 1u;

    *p = '\0';
    do {
        *--p = (char)('0' + (int)(value % 10u));
        value /= 10u;
    } while (value != 0u);
    return p;
}

#endif /* TIKU_VFS_TEXT_H_ */
