/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hid_report.c - HID report map parser and input decoder.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hid_report.h"
#include <string.h>

typedef struct {
    uint32_t page, width, count;
    uint8_t id, signed_value;
} globals_t;
typedef struct {
    uint32_t usages[32], count, first, last;
    int range;
} locals_t;

/** @brief The index of report @p id's format, added when new; -1 with TIKU_HID_REPORT_IDS used. */
static int format(tiku_hid_map_t *m, unsigned id)
{
    unsigned i;
    for (i = 0; i < m->formats_used; i++)
        if (m->formats[i].id == id)
            return (int)i;
    if (i == TIKU_HID_REPORT_IDS)
        return -1;
    m->formats[i].id = id;
    m->formats_used++;
    return (int)i;
}

/**
 * @brief Add an Input item's fields to the report g.id, after the bits it has.
 *
 * Constant fields, and usage pages other than 1 (desktop), 7 (keyboard) and 9 (buttons), take their
 * bits and make no field.
 *
 * @return 0, or -1 for a width outside 1..32, a report over 4096 bits, a bad usage range or a full
 *         table
 */
static int add_input(tiku_hid_map_t *m, globals_t g, const locals_t *l, unsigned flags)
{
    if (g.width > 32 || !g.width || !g.count || g.count > 4096 / g.width)
        return -1;
    int idx = format(m, g.id);
    if (idx < 0)
        return -1;
    tiku_hid_format_t *f = &m->formats[idx];
    unsigned begin = f->bits;
    if (begin + g.count * g.width > 4096)
        return -1;
    f->bits += g.count * g.width;
    if ((flags & 1) || (g.page != 1 && g.page != 7 && g.page != 9))
        return 0;
    for (unsigned i = 0; i < g.count;) {
        unsigned usage = 0, last = 0, count = 1;
        if (l->range) {
            if (l->last < l->first || l->last > 65535)
                return -1;
            usage = l->first;
            last = l->last;
            count = g.count;
        } else if (l->count) {
            usage = l->usages[i < l->count ? i : l->count - 1];
            last = usage;
        }
        if (m->fields_used == TIKU_HID_FIELDS)
            return -1;
        unsigned j = m->fields_used++;
        m->owner[j] = idx;
        m->fields[j] = (tiku_hid_field_t){
            begin + i * g.width, count, g.page, usage, last, g.width, flags, g.signed_value};
        if (g.page == 7)
            f->keyboard = 1;
        if (g.page == 9 || (g.page == 1 && (flags & 4) &&
                            ((usage <= 0x31 && last >= 0x30) || (usage <= 0x38 && last >= 0x38))))
            f->mouse = 1;
        i += count;
    }
    return 0;
}

int tiku_hid_parse(tiku_hid_map_t *m, const uint8_t *p, size_t n)
{
    globals_t g = {0}, stack[4];
    locals_t l = {0};
    unsigned depth = 0;
    if (!m || !p)
        return -1;
    memset(m, 0, sizeof *m);
    while (n) {
        unsigned tag = *p++, size = tag & 3;
        n--;
        if (tag == 0xfe) {
            if (n < 2 || p[0] > n - 2)
                return -1;
            size = 2 + p[0];
            n -= size;
            p += size;
            continue;
        }
        if (size == 3)
            size = 4;
        if (size > n)
            return -1;
        uint32_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v |= (uint32_t)p[i] << (8 * i);
        p += size;
        n -= size;
        switch (tag & 0xfc) {
        case 0x04:
            g.page = v;
            break;
        case 0x14:
            g.signed_value = size && (v >> (size * 8 - 1));
            break;
        case 0x74:
            g.width = v;
            break;
        case 0x84:
            if (!v || v > 255)
                return -1;
            g.id = v;
            break;
        case 0x94:
            g.count = v;
            break;
        case 0xa4:
            if (depth == 4)
                return -1;
            stack[depth++] = g;
            break;
        case 0xb4:
            if (!depth)
                return -1;
            g = stack[--depth];
            break;
        case 0x08:
            if (l.count == 32 || v > 65535)
                return -1;
            l.usages[l.count++] = v;
            break;
        case 0x18:
            l.first = v;
            l.range = 1;
            break;
        case 0x28:
            l.last = v;
            break;
        case 0x80:
            if (add_input(m, g, &l, v))
                return -1;
            break;
        }
        if (!(tag & 0x0c))
            memset(&l, 0, sizeof l);
    }
    return depth || !m->formats_used ? -1 : 0;
}

int tiku_hid_decode(const tiku_hid_map_t *m, unsigned id, const uint8_t *p, size_t n,
                    tiku_hid_input_t *out)
{
    unsigned idx;
    if (!m || !p || !out)
        return -1;
    for (idx = 0; idx < m->formats_used && m->formats[idx].id != id; idx++) {
    }
    if (idx == m->formats_used || n < (m->formats[idx].bits + 7u) / 8u)
        return -1;
    memset(out, 0, sizeof *out);
    out->mouse = m->formats[idx].mouse;
    out->keyboard = m->formats[idx].keyboard;
    for (unsigned i = 0; i < m->fields_used; i++) {
        if (m->owner[i] != idx)
            continue;
        const tiku_hid_field_t *f = &m->fields[i];
        for (unsigned j = 0; j < f->count; j++) {
            unsigned bit = f->bit + j * f->width;
            uint32_t v = 0;
            for (unsigned b = 0; b < f->width; b++)
                v |= (uint32_t)((p[(bit + b) / 8] >> ((bit + b) % 8)) & 1) << b;
            unsigned usage = f->usage + j;
            if (usage > f->last)
                usage = f->last;
            if (!(f->flags & 2))
                usage = v;
            if (f->page == 7 && v && usage < 256) {
                if (usage <= 3)
                    return -1;
                out->keys[usage / 8] |= 1u << (usage % 8);
            } else if (f->page == 9 && v && usage && usage <= 8) {
                out->buttons |= 1u << (usage - 1);
            } else if (f->page == 1 && (f->flags & 4)) {
                if (f->signed_value && f->width < 32 && (v & (1u << (f->width - 1))))
                    v |= UINT32_MAX << f->width;
                int32_t signed_v = (int32_t)v;
                int delta = signed_v < -32767 ? -32767 : signed_v > 32767 ? 32767 : signed_v;
                if (usage == 0x30)
                    out->dx = delta;
                else if (usage == 0x31)
                    out->dy = delta;
                else if (usage == 0x38)
                    out->wheel = delta;
            }
        }
    }
    return 0;
}
