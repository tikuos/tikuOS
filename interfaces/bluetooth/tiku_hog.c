/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hog.c - Encrypted BLE HID discovery and input delivery.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hog.h"
#include "tiku_bt.h"
#include <string.h>

/*---------------------------------------------------------------------------*/
/* LINKS AND STATE                                                           */
/*---------------------------------------------------------------------------*/

enum { REPORTS = 12, MAP_BYTES = 1024, INPUTS = 48 };
enum phase {
    FREE,
    SECURITY,
    NAME,
    SERVICE,
    CHARACTERISTICS,
    MAP,
    DESCRIPTORS,
    REFERENCE,
    SUBSCRIBE,
    READY,
    FAILED
};
typedef struct {
    uint16_t value, end, cccd, reference;
    uint8_t id, input, subscribed, buttons, mouse, keyboard;
    uint8_t keys[TIKU_HID_KEYS];
} report_t;
typedef struct {
    enum phase phase;
    uint16_t handle, mtu, end, next, map_handle, map_len;
    uint8_t count, current, previous_report, waiting, seen;
    uint32_t deadline;
    uint8_t address[6], type;
    char name[TIKU_BT_SCAN_NAME_MAX + 1];
    report_t reports[REPORTS];
    uint8_t descriptor[MAP_BYTES];
    tiku_hid_map_t map;
} link_t;
static link_t links[TIKU_HOG_LINKS];
static tiku_hog_input_t queue[INPUTS], latest;
static unsigned head, tail, mouse_reports, keyboard_reports;
static uint32_t clock_ms, scan_end, retry_at, connect_until;
static uint8_t chosen[6], chosen_type, connecting, scanning, initialized, scan_index;
static unsigned suppressed;
static unsigned next_bond;
static int background;
static uint32_t revisit_at;
static int storage_ready;
static const char *status = "Bluetooth starting";

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief The little-endian 16-bit value at @p p. */
static uint16_t word(const uint8_t *p)
{
    return p[0] | (uint16_t)p[1] << 8;
}

/** @brief Store the low 16 bits of @p n at @p p, little-endian. */
static void put(uint8_t *p, unsigned n)
{
    p[0] = n;
    p[1] = n >> 8;
}

/** @brief Whether the last poll's time, in ms, has reached @p deadline; correct across its wrap. */
static int due(uint32_t deadline)
{
    return (int32_t)(clock_ms - deadline) >= 0;
}

/*---------------------------------------------------------------------------*/
/* THE INPUT QUEUE                                                           */
/*---------------------------------------------------------------------------*/

/**
 * @brief Queue the pointer's motion with the buttons and keys held on all links.
 *
 * Nothing is queued without motion while the buttons, keys and mouse presence are those last
 * queued.  A full queue is emptied first, so a slow reader loses motion and gets the present keys.
 */
static void emit(int dx, int dy, int wheel)
{
    tiku_hog_input_t next = {0};
    for (unsigned i = 0; i < TIKU_HOG_LINKS; i++) {
        const link_t *l = &links[i];
        if (!l->phase || l->phase == FAILED)
            continue;
        for (unsigned j = 0; j < l->count; j++) {
            const report_t *r = &l->reports[j];
            if (!r->subscribed)
                continue;
            next.connected |= r->mouse;
            next.buttons |= r->buttons;
            for (unsigned b = 0; b < sizeof next.keys; b++)
                next.keys[b] |= r->keys[b];
        }
    }
    if (!dx && !dy && !wheel && !memcmp(&latest, &next, sizeof next))
        return;
    latest = next;
    next.dx = dx;
    next.dy = dy;
    next.wheel = wheel;
    if (head - tail >= INPUTS)
        tail = head;
    queue[head++ % INPUTS] = next;
}

int tiku_hog_read(tiku_hog_input_t *out)
{
    if (!out || head == tail)
        return 0;
    *out = queue[tail++ % INPUTS];
    return 1;
}

/*---------------------------------------------------------------------------*/
/* REPORT DISCOVERY                                                          */
/*---------------------------------------------------------------------------*/

/** @brief End @p l's discovery with @p reason as the status, releasing the keys it held. */
static void fail(link_t *l, const char *reason)
{
    l->phase = FAILED;
    l->waiting = 0;
    status = reason;
    emit(0, 0, 0);
}

/** @brief Go on to the next report's descriptors.  After the last, fail a link with no subscribed
 *         report; else save its name, and in its bond whether it is a keyboard, and be READY. */
static void next_report(link_t *l)
{
    if (++l->current < l->count) {
        l->phase = DESCRIPTORS;
        l->next = l->reports[l->current].value + 1u;
        return;
    }
    int subscribed = 0, keyboard = 0;
    for (unsigned j = 0; j < l->count; j++) {
        if (l->reports[j].subscribed) {
            subscribed = 1;
            keyboard |= l->reports[j].keyboard;
        }
    }
    if (!subscribed) {
        fail(l, "No supported input reports");
        return;
    }
    int slot = tiku_bt_peer_bond(l->type, l->address);
    if (slot >= 0) {
        tiku_bt_bond_record_t bond;
        if (!tiku_bt_bond_load(slot, &bond) && bond.magic == TIKU_BT_BOND_MAGIC) {
            uint32_t flags = bond.flags & ~TIKU_BT_BOND_F_KEYBOARD;
            if (keyboard) flags |= TIKU_BT_BOND_F_KEYBOARD;
            if (flags != bond.flags) {
                bond.flags = flags;
                (void)tiku_bt_bond_save(slot, &bond);
            }
        }
        tiku_hog_save_name(slot, l->name);
    }
    l->phase = READY;
    status = "Input connected";
    emit(0, 0, 0);
}

/** @brief The HID service's characteristics are read: go on to the report map, or fail with no map
 *         or no input report. */
static void complete_chars(link_t *l)
{
    if (!l->count || !l->map_handle) {
        fail(l, "No HID report map");
        return;
    }
    l->phase = MAP;
}

/** @brief The current report's descriptors are read: go on to its report reference, or pass over a
 *         report that cannot notify or has no reference. */
static void complete_descriptors(link_t *l)
{
    report_t *r = &l->reports[l->current];
    if (r->cccd && r->reference)
        l->phase = REFERENCE;
    else
        next_report(l);
}

/**
 * @brief The ATT client's receiver, for a link of the table once it is encrypted.
 *
 * A notification of a subscribed report is decoded and queued.  Any other packet is matched with
 * the request the link waits for, and its answer or error moves the discovery on or fails it.
 */
static void received(uint16_t connection, const uint8_t *p, uint16_t n)
{
    link_t *l = NULL;
    for (unsigned i = 0; i < TIKU_HOG_LINKS; i++)
        if (links[i].phase && links[i].handle == connection)
            l = &links[i];
    if (!l || !n || !tiku_bt_link_encrypted(connection))
        return;
    if (p[0] == 0x1b && n >= 3) {
        for (unsigned j = 0; j < l->count; j++) {
            report_t *r = &l->reports[j];
            if (r->subscribed && r->value == word(p + 1)) {
                tiku_hid_input_t in;
                if (tiku_hid_decode(&l->map, r->id, p + 3, n - 3, &in))
                    return;
                mouse_reports += in.mouse;
                keyboard_reports += in.keyboard;
                r->buttons = in.buttons;
                memcpy(r->keys, in.keys, sizeof r->keys);
                emit(in.dx, in.dy, in.wheel);
                return;
            }
        }
        return;
    }
    if (!l->waiting)
        return;
    uint8_t request = l->waiting;
    if (p[0] == 1) {
        if (n != 5 || p[1] != request)
            return;
        l->waiting = 0;
        if (l->phase == NAME) {
            l->phase = SERVICE;
            return;
        }
        if (p[4] == 10 && l->phase == CHARACTERISTICS) {
            complete_chars(l);
            return;
        }
        if (p[4] == 10 && l->phase == DESCRIPTORS) {
            complete_descriptors(l);
            return;
        }
        if (l->phase == MAP && l->map_len && (p[4] == 7 || p[4] == 11))
            goto map_done;
        fail(l, l->phase == SERVICE ? "Device has no HID service" : "Device refused HID discovery");
        return;
    }
    if (p[0] != request + 1)
        return;
    l->waiting = 0;
    if (l->phase == NAME) {
        if (n >= 5 && p[1] >= 3 && p[1] <= n - 2) {
            unsigned len = p[1] - 2;
            if (len > TIKU_BT_SCAN_NAME_MAX)
                len = TIKU_BT_SCAN_NAME_MAX;
            for (unsigned i = 0; i < len; i++)
                l->name[i] = p[i + 4] >= 32 ? p[i + 4] : ' ';
            l->name[len] = 0;
        }
        l->phase = SERVICE;
    } else if (l->phase == SERVICE && n >= 5) {
        l->next = word(p + 1);
        l->end = word(p + 3);
        if (!l->next || l->end < l->next)
            goto malformed;
        l->phase = CHARACTERISTICS;
    } else if (l->phase == CHARACTERISTICS && n >= 2) {
        unsigned stride = p[1];
        if ((stride != 7 && stride != 21) || n < 2 + stride || (n - 2) % stride)
            goto malformed;
        for (unsigned i = 2; i < n; i += stride) {
            unsigned decl = word(p + i), value = word(p + i + 3),
                     uuid = stride == 7 ? word(p + i + 5) : 0;
            if (decl < l->next || value <= decl || value > l->end)
                goto malformed;
            if (l->previous_report)
                l->reports[l->previous_report - 1].end = decl - 1;
            l->previous_report = 0;
            if (uuid == 0x2a4b)
                l->map_handle = value;
            if (uuid == 0x2a4d && (p[i + 2] & 16)) {
                if (l->count == REPORTS)
                    goto malformed;
                report_t *r = &l->reports[l->count++];
                r->value = value;
                r->end = l->end;
                l->previous_report = l->count;
            }
            if (value == l->end) {
                complete_chars(l);
                return;
            }
            l->next = value + 1;
        }
    } else if (l->phase == MAP && n >= 1) {
        if (n - 1u > sizeof l->descriptor - l->map_len)
            goto malformed;
        memcpy(l->descriptor + l->map_len, p + 1, n - 1);
        l->map_len += n - 1;
        if (n == l->mtu)
            return;
    map_done:
        if (tiku_hid_parse(&l->map, l->descriptor, l->map_len))
            goto malformed;
        l->current = 0;
        l->next = l->reports[0].value + 1;
        l->phase = DESCRIPTORS;
    } else if (l->phase == DESCRIPTORS && n >= 2) {
        unsigned stride = p[1] == 1 ? 4 : p[1] == 2 ? 18 : 0;
        report_t *r = &l->reports[l->current];
        if (!stride || n < 2 + stride || (n - 2) % stride)
            goto malformed;
        for (unsigned i = 2; i < n; i += stride) {
            unsigned h = word(p + i);
            if (h < l->next || h > r->end)
                goto malformed;
            unsigned uuid = stride == 4 ? word(p + i + 2) : 0;
            if (uuid == 0x2902)
                r->cccd = h;
            if (uuid == 0x2908)
                r->reference = h;
            if (h == r->end) {
                complete_descriptors(l);
                return;
            }
            l->next = h + 1;
        }
    } else if (l->phase == REFERENCE && n == 3) {
        report_t *r = &l->reports[l->current];
        r->id = p[1];
        for (unsigned i = 0; i < l->map.formats_used; i++) {
            tiku_hid_format_t *f = &l->map.formats[i];
            if (f->id == r->id && p[2] == 1 && (f->mouse || f->keyboard)) {
                r->mouse = f->mouse;
                r->keyboard = f->keyboard;
                l->phase = SUBSCRIBE;
                return;
            }
        }
        next_report(l);
    } else if (l->phase == SUBSCRIBE && n == 1) {
        l->reports[l->current].subscribed = 1;
        next_report(l);
    } else
        goto malformed;
    return;
malformed:
    fail(l, "Unsupported HID report or attribute layout");
}

/**
 * @brief Send the ATT request of @p l's phase when none is outstanding, once a poll.
 *
 * Discovery starts when the link is encrypted.  The link fails at its deadline, which each request
 * sent sets 10 s ahead; a request the stack is too busy to take is tried at the next poll.
 */
static void advance(link_t *l)
{
    uint8_t p[9] = {0};
    unsigned n = 0;
    if (l->phase == FAILED || l->phase == READY)
        return;
    if (due(l->deadline)) {
        fail(l, "Bluetooth input timed out");
        return;
    }
    if (l->waiting)
        return;
    if (l->phase == SECURITY) {
        if (!tiku_bt_link_encrypted(l->handle))
            return;
        l->phase = NAME;
        status = "Reading input reports";
    }
    report_t *r = &l->reports[l->current];
    switch (l->phase) {
    case NAME:
        p[0] = 8;
        put(p + 1, 1);
        put(p + 3, 65535);
        put(p + 5, 0x2a00);
        n = 7;
        break;
    case SERVICE:
        p[0] = 6;
        put(p + 1, 1);
        put(p + 3, 65535);
        put(p + 5, 0x2800);
        put(p + 7, 0x1812);
        n = 9;
        break;
    case CHARACTERISTICS:
        p[0] = 8;
        put(p + 1, l->next);
        put(p + 3, l->end);
        put(p + 5, 0x2803);
        n = 7;
        break;
    case MAP:
        p[0] = l->map_len ? 12 : 10;
        put(p + 1, l->map_handle);
        put(p + 3, l->map_len);
        n = l->map_len ? 5 : 3;
        break;
    case DESCRIPTORS:
        if (l->next <= r->value || l->next > r->end) {
            complete_descriptors(l);
            return;
        }
        p[0] = 4;
        put(p + 1, l->next);
        put(p + 3, r->end);
        n = 5;
        break;
    case REFERENCE:
        p[0] = 10;
        put(p + 1, r->reference);
        n = 3;
        break;
    case SUBSCRIBE:
        p[0] = 18;
        put(p + 1, r->cccd);
        p[3] = 1;
        n = 5;
        break;
    default:
        return;
    }
    l->waiting = p[0];
    int rc = tiku_bt_client_request(l->handle, p, n);
    if (rc == TIKU_BT_ERR_BUSY)
        l->waiting = 0;
    else if (rc)
        fail(l, "Could not send HID request");
    else
        l->deadline = clock_ms + 10000;
}

/*---------------------------------------------------------------------------*/
/* PUBLIC API                                                                */
/*---------------------------------------------------------------------------*/

void tiku_hog_init(int bond_store_ready)
{
    storage_ready = bond_store_ready;
    tiku_bt_client_receiver(received);
    tiku_bt_set_io_capability(TIKU_BT_IO_DISPLAY_YESNO);
    initialized = 1;
    status = "Ready to scan";
}

unsigned tiku_hog_mouse_reports(void)
{
    return mouse_reports;
}
int tiku_hog_keyboard_paired(void)
{
    for (unsigned slot = 0; slot < TIKU_BT_BOND_MAX; slot++) {
        tiku_bt_bond_record_t bond;
        if (!tiku_bt_bond_load(slot, &bond) && bond.magic == TIKU_BT_BOND_MAGIC &&
            (bond.flags & TIKU_BT_BOND_F_KEYBOARD)) return 1;
    }
    return 0;
}

unsigned tiku_hog_keyboard_reports(void)
{
    return keyboard_reports;
}
const char *tiku_hog_status(void)
{
    return status;
}

int tiku_hog_scan(void)
{
    if (!initialized || connecting)
        return -1;
    if (!tiku_bt_is_scanning() && tiku_bt_scan_start(1, 80, 48))
        return -1;
    background = 0;
    scanning = 1;
    scan_index = 0;
    revisit_at = clock_ms + 1000;
    scan_end = clock_ms + 12000;
    status = "Scanning";
    return 0;
}

int tiku_hog_connect(uint8_t type, const uint8_t address[6])
{
    if (!storage_ready) {
        status = "Pairing storage unavailable";
        return -1;
    }
    if (!initialized || connecting || !address || tiku_bt_connection_count() >= TIKU_HOG_LINKS)
        return -1;
    for (unsigned i = 0; i < TIKU_HOG_LINKS; i++)
        if (links[i].phase == SECURITY) {
            status = "Finish pairing the first device";
            return -1;
        }
    if (tiku_bt_is_scanning() && tiku_bt_scan_stop())
        return -1;
    scanning = 0;
    int slot = tiku_bt_peer_bond(type, address);
    if (slot >= 0)
        suppressed &= ~(1u << slot);
    memcpy(chosen, address, 6);
    chosen_type = type;
    if (tiku_bt_connect_to(chosen, type)) {
        status = "Could not connect";
        return -1;
    }
    connecting = 1;
    connect_until = clock_ms + 15000;
    status = "Connecting";
    return 0;
}

int tiku_hog_disconnect(uint16_t handle)
{
    tiku_bt_connection_t active[TIKU_HOG_LINKS];
    unsigned n = tiku_bt_connections(active, TIKU_HOG_LINKS);
    for (unsigned i = 0; i < n; i++) {
        if (active[i].handle != handle)
            continue;
        int slot = tiku_bt_peer_bond(active[i].peer_addr_type, active[i].peer_addr);
        int rc = tiku_bt_disconnect(handle);
        if (!rc && slot >= 0)
            suppressed |= 1u << slot;
        return rc;
    }
    return -1;
}

int tiku_hog_forget(unsigned slot)
{
    tiku_bt_connection_t active[TIKU_HOG_LINKS];
    if (slot >= TIKU_BT_BOND_MAX)
        return -1;
    unsigned n = tiku_bt_connections(active, TIKU_HOG_LINKS);
    for (unsigned i = 0; i < n; i++)
        if (tiku_bt_peer_bond(active[i].peer_addr_type, active[i].peer_addr) == (int)slot &&
            tiku_bt_disconnect(active[i].handle))
            return -1;
    int rc = tiku_hog_clear_name(slot);
    if (!rc)
        rc = tiku_bt_bond_clear(slot);
    status = rc ? "Could not forget device" : "Device forgotten";
    return rc;
}

void tiku_hog_poll(uint32_t now)
{
    if (!initialized)
        return;
    clock_ms = now;
    tiku_bt_connection_t active[TIKU_HOG_LINKS];
    unsigned n = tiku_bt_connections(active, TIKU_HOG_LINKS);
    for (unsigned j = 0; j < TIKU_HOG_LINKS; j++)
        links[j].seen = 0;
    for (unsigned i = 0; i < n; i++) {
        tiku_bt_connection_t *a = &active[i];
        if (a->role)
            continue;
        link_t *l = NULL, *empty = NULL;
        for (unsigned j = 0; j < TIKU_HOG_LINKS; j++) {
            if (!links[j].phase)
                empty = &links[j];
            else if (links[j].handle == a->handle)
                l = &links[j];
        }
        int matches =
            connecting && chosen_type == a->peer_addr_type && !memcmp(chosen, a->peer_addr, 6);
        if (!matches && connecting && !l) {
            int slot = tiku_bt_peer_bond(chosen_type, chosen);
            matches = slot >= 0 && slot == tiku_bt_peer_bond(a->peer_addr_type, a->peer_addr);
        }
        if (!l && empty && matches) {
            l = empty;
            memset(l, 0, sizeof *l);
            l->handle = a->handle;
            memcpy(l->address, a->peer_addr, 6);
            l->type = a->peer_addr_type;
            l->phase = SECURITY;
            l->deadline = now + 90000;
            connecting = 0;
            status = "Securing input device";
            tiku_bt_secure_link(l->handle);
        }
        if (l) {
            l->seen = 1;
            l->mtu = a->att_mtu;
            advance(l);
        }
    }
    for (unsigned j = 0; j < TIKU_HOG_LINKS; j++)
        if (links[j].phase && !links[j].seen) {
            memset(&links[j], 0, sizeof links[j]);
            emit(0, 0, 0);
            status = "Device disconnected";
        }
    if (connecting && due(connect_until)) {
        tiku_bt_cancel_connect();
        connecting = 0;
        status = "Connection timed out";
        retry_at = now + 20000;
    }
    if (scanning && due(scan_end)) {
        tiku_bt_scan_stop();
        scanning = 0;
        status = "Scan complete";
        retry_at = now + 20000;
        if (background) {
            unsigned slot = next_bond % TIKU_BT_BOND_MAX;
            tiku_bt_bond_record_t b;
            if (!(suppressed & (1u << slot)) && !tiku_bt_bond_load(slot, &b) &&
                b.magic == TIKU_BT_BOND_MAGIC && !tiku_hog_connect(b.peer_addr_type, b.peer_addr))
                connect_until = now + 4500;
            next_bond++;
        }
    }
    if (background && scanning && scan_index < tiku_bt_scan_count()) {
        tiku_bt_scan_entry_t results[TIKU_BT_SCAN_MAX];
        unsigned count = tiku_bt_scan_results(results, TIKU_BT_SCAN_MAX);
        if (scan_index >= count)
            return;
        tiku_bt_scan_entry_t e = results[scan_index++];
        int slot = tiku_bt_peer_bond(e.addr_type, e.addr);
        if (slot >= 0 && !(suppressed & (1u << slot))) {
            for (unsigned i = 0; i < n; i++)
                if (active[i].peer_addr_type == e.addr_type &&
                    !memcmp(e.addr, active[i].peer_addr, 6))
                    return;
            tiku_hog_connect(e.addr_type, e.addr);
        }
    } else if (background && scanning && due(revisit_at)) {
        scan_index = 0;
        revisit_at = now + 1000;
    } else if (!scanning && !connecting && n < TIKU_HOG_LINKS && due(retry_at)) {
        for (unsigned i = 0; i < TIKU_HOG_LINKS; i++)
            if (links[i].phase > FREE && links[i].phase < READY)
                return;
        retry_at = now + 20000;
        unsigned skip = suppressed;
        for (unsigned i = 0; i < n; i++) {
            int slot = tiku_bt_peer_bond(active[i].peer_addr_type, active[i].peer_addr);
            if (slot >= 0)
                skip |= 1u << slot;
        }
        for (unsigned slot = 0; slot < TIKU_BT_BOND_MAX; slot++) {
            unsigned target = (next_bond + slot) % TIKU_BT_BOND_MAX;
            if (skip & (1u << target))
                continue;
            tiku_bt_bond_record_t b;
            if (!tiku_bt_bond_load(target, &b) && b.magic == TIKU_BT_BOND_MAGIC) {
                if (!tiku_hog_scan()) {
                    background = 1;
                    next_bond = target;
                }
                break;
            }
        }
    }
}
