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
