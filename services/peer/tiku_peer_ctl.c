/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_peer_ctl.c - the process that owns <peer>/ctl and changes the link's
 * speed with the peer: ask, both switch, check at the new speed.  It also
 * sends and receives notices, as signals or as messages.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <tiku.h>
#include "tiku_peer_ctl.h"
#include <interfaces/peer/tiku_peer.h>
#include <kernel/ipc/tiku_ipc.h>
#include <kernel/process/tiku_process.h>
#include <kernel/timers/tiku_timer.h>
#include <string.h>

#if (TIKU_PEER_ENABLE + 0)

#define WAIT_TICKS   ((tiku_clock_time_t)(TIKU_PEER_CTL_WAIT_S * TIKU_CLOCK_SECOND))
#define AGAIN_TICKS  ((tiku_clock_time_t)(TIKU_PEER_CTL_AGAIN_S * TIKU_CLOCK_SECOND))

/** @brief Where this side is in a change of speed. */
enum {
    STEP_IDLE = 0,
    STEP_ASKED,     /* asked the peer; its answer is awaited */
    STEP_TURN,      /* the change is agreed: switch once this side is sent */
    STEP_CHECK,     /* switched as the asker: CHECKED is awaited */
    STEP_CONFIRM,   /* switched as the answerer: CHECK is awaited */
    STEP_BACK       /* the change failed after a switch: to the first speed */
};

/** @brief This side's end of one peer's "ctl" service. */
typedef struct {
    tiku_ipc_endpoint_t ep;
    char     name[32];          /* "<peer>/ctl" */
    uint8_t  present;           /* the peer lists the service */
    uint8_t  open;              /* ep is bound */
    uint8_t  step;
    uint8_t  asking;            /* this side asked for the change under way */
    uint8_t  id;                /* that change's id */
    uint8_t  tries;             /* failed tries toward want in a row */
    uint8_t  out_len;           /* a message waits to be sent */
    uint8_t  out[TIKU_PEER_CTL_MSG];
    uint8_t  notice;            /* topics with a notice to send, a bit each */
    uint8_t  heard;             /* topics the peer signalled, a bit each */
    uint8_t  receipt;           /* a receipt to give; 0: none */
    uint8_t  signal;            /* the signal its receipt is awaited for */
    uint8_t  number;            /* that signal's number bits */
    uint8_t  sent;              /* times it was sent */
    uint8_t  answers;           /* 1: this peer has given a receipt */
    uint8_t  plain;             /* notices to send as messages, it gave none */
    uint8_t  messages;          /* topics to send as one, a bit each */
    uint16_t restarts;          /* the peer's restart count last seen */
    uint16_t failures;
    uint32_t want;              /* the speed asked for; 0: none */
    uint32_t to;                /* the speed of the change under way */
    tiku_clock_time_t at;       /* when the step began */
    tiku_clock_time_t out_at;   /* when the waiting message was made */
    tiku_clock_time_t signal_at;    /* when the signal was first tried */
    tiku_clock_time_t signal_due;   /* when it is to be tried again */
} side_t;

static side_t side[TIKU_PEER_CTL_PEERS];
static struct tiku_timer retry_timer;
static void (*notice_fn)(uint8_t index, uint8_t topic);

TIKU_PROCESS(tiku_peer_ctl_process, "Peer control");

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief The driver's speed call for peer @p i; -1 without one. */
static int
ctl_speed(uint8_t i, uint32_t bits, uint8_t what)
{
    const tiku_peer_t *p = tiku_peer_get(i);

    if (p == (const tiku_peer_t *)0 || p->ops->speed == 0) {
        return -1;
    }
    return p->ops->speed(p->context, bits, what);
}

/** @brief Make the message to send next. */
static void
ctl_put(side_t *s, uint8_t op, uint8_t id, uint8_t result, uint32_t bits)
{
    s->out[0] = TIKU_PEER_CTL_KIND;
    s->out[1] = op;
    s->out[2] = id;
    s->out[3] = result;
    s->out[4] = (uint8_t)bits;
    s->out[5] = (uint8_t)(bits >> 8);
    s->out[6] = (uint8_t)(bits >> 16);
    s->out[7] = (uint8_t)(bits >> 24);
    s->out_len = TIKU_PEER_CTL_MSG;
    s->out_at = tiku_clock_time();
}

/** @brief The change holds on both sides: this side keeps that speed. */
static void
ctl_done(side_t *s)
{
    s->want = s->to;
    s->tries = 0u;
    s->step = STEP_IDLE;
    s->at = tiku_clock_time();
}

/** @brief The change failed; after a switch, back to the first speed.  The
 *         asker gives its speed up after TIKU_PEER_CTL_TRIES failures. */
static void
ctl_fail(side_t *s, uint8_t switched)
{
    if (s->asking != 0u && ++s->tries >= TIKU_PEER_CTL_TRIES) {
        s->want = 0u;
    }
    if (s->failures != 0xFFFFu) {
        s->failures++;
    }
    s->step = (switched != 0u) ? STEP_BACK : STEP_IDLE;
    s->at = tiku_clock_time();
}

/** @brief Ticks the answerer waits after its answer before it switches: the
 *         answer and the asker's acknowledgement, 2,000 bits, at @p bits. */
static tiku_clock_time_t
ctl_turn(uint32_t bits)
{
    uint32_t t = 2u;

    if (bits != 0u) {
        t += (2000u * (uint32_t)TIKU_CLOCK_SECOND + bits - 1u) / bits;
    }
    return (tiku_clock_time_t)t;
}

/*---------------------------------------------------------------------------*/
/* NOTICES                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief A peer's byte: a receipt ends the wait for it, and a notice is
 *         kept with its receipt for the process. */
static void
ctl_signalled(uint8_t index, uint8_t code)
{
    side_t *s;
    uint8_t topic = code & TIKU_PEER_CTL_SIG_TOPIC;

    if (index >= TIKU_PEER_CTL_PEERS || topic < 1u || topic > 8u) {
        return;
    }
    s = &side[index];
    if ((code & TIKU_PEER_CTL_SIG_RECEIPT) == 0u) {
        s->receipt = (uint8_t)(code | TIKU_PEER_CTL_SIG_RECEIPT);
        s->heard |= (uint8_t)(1u << (topic - 1u));
    } else if (code == (s->signal | TIKU_PEER_CTL_SIG_RECEIPT)) {
        s->signal = 0u;
        s->answers = 1u;
    }
    tiku_process_poll(&tiku_peer_ctl_process);
}

/** @brief The driver's signal call for peer @p i; -1 without one. */
static int
ctl_signal(uint8_t i, uint8_t code)
{
    const tiku_peer_t *p = tiku_peer_get(i);

    return (p->ops->signal != 0) ? p->ops->signal(p->context, code) : -1;
}

/** @brief Take the signal in hand back: @return its topic's bit, 0 for
 *         none. */
static uint8_t
ctl_unsignal(side_t *s)
{
    uint8_t topic = s->signal & TIKU_PEER_CTL_SIG_TOPIC;

    s->signal = 0u;
    return (topic != 0u) ? (uint8_t)(1u << (topic - 1u)) : 0u;
}

/** @brief Take the lowest topic off the set at @p topics, which has one. */
static uint8_t
ctl_topic(uint8_t *topics)
{
    uint8_t t = 1u;

    while ((*topics & (1u << (t - 1u))) == 0u) {
        t++;
    }
    *topics &= (uint8_t)~(1u << (t - 1u));
    return t;
}

/**
 * @brief Send the signal in hand when it is due, and give up on it when
 *        TIKU_PEER_CTL_SIG_WAIT has passed: its notice becomes a message, and
 *        so do TIKU_PEER_CTL_SIG_AGAIN after it when the peer never gave one.
 */
static void
ctl_signal_step(side_t *s, uint8_t i)
{
    tiku_clock_time_t now = tiku_clock_time();
    tiku_clock_time_t end =
        (tiku_clock_time_t)(s->signal_at + TIKU_PEER_CTL_SIG_WAIT);
    int rc = -1;

    if (TIKU_CLOCK_LT(now, s->signal_due)) {
        return;
    }
    if (TIKU_CLOCK_LT(now, end)) {
        rc = ctl_signal(i, s->signal);
    }
    if (rc < 0) {
        s->messages |= ctl_unsignal(s);
        s->plain = (s->answers == 0u) ? TIKU_PEER_CTL_SIG_AGAIN : 0u;
        return;
    }
    s->signal_due = (tiku_clock_time_t)(now + 1u);
    if (rc == 0) {
        s->signal_due = (tiku_clock_time_t)
            (now + (TIKU_PEER_CTL_SIG_TICKS << s->sent));
        s->sent++;
    }
    if (TIKU_CLOCK_LT(end, s->signal_due)) {
        s->signal_due = end;
    }
}

/** @brief Give the receipt owed, hand on what the peer signalled, and move
 *         this side's notices: one signal at a time, or as messages. */
static void
ctl_notices(side_t *s, uint8_t i, const tiku_peer_status_t *st)
{
    if (s->receipt != 0u && ctl_signal(i, s->receipt) != 1) {
        s->receipt = 0u;
    }
    while (s->heard != 0u) {
        uint8_t t = ctl_topic(&s->heard);

        if (notice_fn != 0) {
            notice_fn(i, t);
        }
    }
    if (s->notice != 0u &&
        (s->plain != 0u || st->state != TIKU_PEER_READY)) {
        s->messages |= s->notice;
        s->notice = 0u;
        if (s->plain != 0u) {
            s->plain--;
        }
    }
    if (s->signal == 0u && s->notice != 0u) {
        s->number = (uint8_t)((s->number + 0x10u) & TIKU_PEER_CTL_SIG_NUMBER);
        s->signal = (uint8_t)(s->number | ctl_topic(&s->notice));
        s->sent = 0u;
        s->signal_at = s->signal_due = tiku_clock_time();
    }
    if (s->signal != 0u) {
        ctl_signal_step(s, i);
    }
    if (s->messages != 0u && s->out_len == 0u) {
        ctl_put(s, TIKU_PEER_CTL_NOTICE, ctl_topic(&s->messages), 0u, 0UL);
    }
}

/*---------------------------------------------------------------------------*/
/* MESSAGES IN                                                               */
/*---------------------------------------------------------------------------*/

/** @brief Act on one message from peer @p i. */
static void
ctl_take(side_t *s, uint8_t i, const uint8_t *d)
{
    const tiku_peer_t *p = tiku_peer_get(i);
    uint32_t bits = (uint32_t)d[4] | ((uint32_t)d[5] << 8) |
                    ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 24);
    uint8_t op = d[1], id = d[2];

    if (op == TIKU_PEER_CTL_NOTICE) {
        if (notice_fn != 0) {
            notice_fn(i, id);
        }
        return;
    }
    if (op == TIKU_PEER_CTL_ASK) {
        /* Asked while asking: the supervisor's change goes first. */
        if (s->step == STEP_ASKED &&
            (p->flags & TIKU_PEER_F_SUPERVISOR) == 0u) {
            s->step = STEP_IDLE;
        }
        if (s->step != STEP_IDLE) {
            ctl_put(s, TIKU_PEER_CTL_ANSWER, id, TIKU_PEER_CTL_BUSY, bits);
        } else if (ctl_speed(i, bits, TIKU_PEER_SPEED_CHECK) != 0) {
            ctl_put(s, TIKU_PEER_CTL_ANSWER, id, TIKU_PEER_CTL_NO, bits);
        } else {
            ctl_put(s, TIKU_PEER_CTL_ANSWER, id, TIKU_PEER_CTL_YES, bits);
            s->asking = 0u;
            s->id = id;
            s->to = bits;
            s->step = STEP_TURN;
            s->at = tiku_clock_time();
        }
        return;
    }
    if (s->id != id || s->to != bits) {
        return;
    }
    if (op == TIKU_PEER_CTL_ANSWER && s->step == STEP_ASKED && s->asking) {
        if (d[3] == TIKU_PEER_CTL_YES) {
            s->step = STEP_TURN;
            s->at = tiku_clock_time();
        } else {
            ctl_fail(s, 0u);
        }
    } else if (op == TIKU_PEER_CTL_CHECK && s->step == STEP_CONFIRM &&
               s->asking == 0u) {
        ctl_put(s, TIKU_PEER_CTL_CHECKED, id, 0u, bits);
        ctl_done(s);
    } else if (op == TIKU_PEER_CTL_CHECKED && s->step == STEP_CHECK &&
               s->asking) {
        ctl_done(s);
    }
}

/*---------------------------------------------------------------------------*/
/* THE PROCESS                                                               */
/*---------------------------------------------------------------------------*/

/** @brief Take a change one step on: a timeout, a switch, or a new ask. */
static void
ctl_step(side_t *s, uint8_t i, const tiku_peer_status_t *st)
{
    tiku_clock_time_t now = tiku_clock_time();
    tiku_clock_time_t t = (tiku_clock_time_t)(now - s->at);
    int rc;

    switch (s->step) {
    case STEP_ASKED:
        if (t >= WAIT_TICKS) {
            ctl_fail(s, 0u);
        }
        break;
    case STEP_TURN:
        /* The answerer lets its answer, and the asker's receipt of it, go
         * at the old speed. */
        if (s->out_len != 0u || (s->asking == 0u && t < ctl_turn(st->speed))) {
            break;
        }
        rc = ctl_speed(i, s->to, TIKU_PEER_SPEED_SET);
        if (rc == 0) {
            s->at = now;
            if (s->asking != 0u) {
                ctl_put(s, TIKU_PEER_CTL_CHECK, s->id, 0u, s->to);
                s->step = STEP_CHECK;
            } else {
                s->step = STEP_CONFIRM;
            }
        } else if (rc < 0 || t >= WAIT_TICKS) {
            ctl_fail(s, 0u);
        }
        break;
    case STEP_CHECK:
        if (t >= WAIT_TICKS) {
            ctl_fail(s, 1u);
        }
        break;
    case STEP_CONFIRM:
        if (t >= (tiku_clock_time_t)(WAIT_TICKS + TIKU_CLOCK_SECOND)) {
            ctl_fail(s, 1u);
        }
        break;
    case STEP_BACK:
        if (ctl_speed(i, 0u, TIKU_PEER_SPEED_START) == 0 || t >= WAIT_TICKS) {
            s->step = STEP_IDLE;
            s->at = now;
        }
        break;
    default:
        /* Idle: ask again for the speed wanted, when the link has another. */
        if (s->want != 0u && s->want != st->speed && st->speed != 0u &&
            st->state == TIKU_PEER_READY && s->out_len == 0u &&
            t >= AGAIN_TICKS) {
            s->id++;
            s->asking = 1u;
            s->to = s->want;
            s->step = STEP_ASKED;
            s->at = now;
            ctl_put(s, TIKU_PEER_CTL_ASK, s->id, 0u, s->to);
        }
        break;
    }
}

/**
 * @brief Move what can move for peer @p i.
 * @return Ticks until it is to be looked at again: 0 when nothing waits, 1
 *         while a change is under way or something waits to be sent, a second
 *         while the endpoint is not open, the time to a signal's repeat, and
 *         AGAIN_TICKS while a speed is wanted, since the link may fall back
 *         to its first one and need asking again
 */
static tiku_clock_time_t
side_work(uint8_t i)
{
    side_t *s = &side[i];
    tiku_ipc_received_t m;
    tiku_peer_status_t st;
    tiku_ipc_err_t rc;

    if (s->present == 0u) {
        return 0u;
    }
    if (s->open == 0u) {
        if (tiku_ipc_open(s->name, &s->ep) != TIKU_IPC_OK) {
            return TIKU_CLOCK_SECOND;
        }
        s->open = 1u;
    }
    if (tiku_peer_status(i, &st) != TIKU_PEER_OK) {
        return 0u;
    }
    /* A new instance of the peer knows nothing of a change under way. */
    if (st.restarts != s->restarts) {
        s->restarts = st.restarts;
        s->out_len = 0u;
        s->tries = 0u;
        s->notice |= ctl_unsignal(s);
        s->answers = s->plain = 0u;
        if (s->step != STEP_BACK) {
            s->step = STEP_IDLE;
        }
    }
    for (;;) {
        if (s->out_len != 0u) {
            rc = tiku_ipc_send(s->ep, s->out, s->out_len);
            if (rc == TIKU_IPC_AGAIN &&
                (tiku_clock_time_t)(tiku_clock_time() - s->out_at) < WAIT_TICKS) {
                break;
            }
            s->out_len = 0u;
        }
        if (tiku_ipc_receive(s->ep, &m) != TIKU_IPC_OK) {
            break;
        }
        if (m.is_buffer) {
            (void)tiku_ipc_ack(s->ep, m.submission, TIKU_IPC_UNSUPPORTED);
            continue;
        }
        if (m.length == TIKU_PEER_CTL_MSG && m.data[0] == TIKU_PEER_CTL_KIND) {
            ctl_take(s, i, m.data);
        }
    }
    ctl_step(s, i, &st);
    ctl_notices(s, i, &st);
    if (s->out_len != 0u) {
        rc = tiku_ipc_send(s->ep, s->out, s->out_len);
        if (rc != TIKU_IPC_AGAIN) {
            s->out_len = 0u;
        }
    }
    if (s->step != STEP_IDLE || s->out_len != 0u || s->messages != 0u ||
        s->receipt != 0u) {
        return 1u;
    }
    if (s->signal != 0u) {
        tiku_clock_time_t now = tiku_clock_time();

        return TIKU_CLOCK_LT(now, s->signal_due)
               ? (tiku_clock_time_t)(s->signal_due - now) : 1u;
    }
    return (s->want != 0u && s->tries < TIKU_PEER_CTL_TRIES) ? AGAIN_TICKS : 0u;
}

/** @brief Work every peer, then come back when the first of them asks. */
static void
ctl_service(void)
{
    tiku_clock_time_t w, soonest = 0u;
    uint8_t i;

    for (i = 0; i < TIKU_PEER_CTL_PEERS; i++) {
        w = side_work(i);
        if (w != 0u && (soonest == 0u || w < soonest)) {
            soonest = w;
        }
    }
    tiku_timer_stop(&retry_timer);
    if (soonest != 0u) {
        tiku_timer_set_event(&retry_timer, soonest);
    }
}

TIKU_PROCESS_THREAD(tiku_peer_ctl_process, ev, data)
{
    (void)ev;
    (void)data;

    TIKU_PROCESS_BEGIN();
    for (;;) {
        ctl_service();
        TIKU_PROCESS_WAIT_EVENT();
    }
    TIKU_PROCESS_END();
}

/*---------------------------------------------------------------------------*/
/* CALLS                                                                     */
/*---------------------------------------------------------------------------*/

int
tiku_peer_set_speed(uint8_t index, uint32_t bits)
{
    side_t *s;

    if (index >= TIKU_PEER_CTL_PEERS || side[index].present == 0u) {
        return TIKU_PEER_ERR_NAME;
    }
    if (ctl_speed(index, bits, TIKU_PEER_SPEED_CHECK) != 0) {
        return TIKU_PEER_ERR_DRIVER;
    }
    s = &side[index];
    s->want = bits;
    s->tries = 0u;
    s->at = (tiku_clock_time_t)(tiku_clock_time() - AGAIN_TICKS);
    tiku_process_poll(&tiku_peer_ctl_process);
    return TIKU_PEER_OK;
}

uint32_t
tiku_peer_speed_wanted(uint8_t index)
{
    tiku_peer_status_t st;

    if (index < TIKU_PEER_CTL_PEERS && side[index].want != 0u) {
        return side[index].want;
    }
    return (tiku_peer_status(index, &st) == TIKU_PEER_OK) ? st.speed : 0u;
}

void
tiku_peer_ctl_notice(uint8_t topic)
{
    uint8_t i;

    if (topic < 1u || topic > 8u) {
        return;
    }
    for (i = 0; i < TIKU_PEER_CTL_PEERS; i++) {
        if (side[i].present != 0u) {
            side[i].notice |= (uint8_t)(1u << (topic - 1u));
        }
    }
    tiku_process_poll(&tiku_peer_ctl_process);
}

void
tiku_peer_ctl_on_notice(void (*fn)(uint8_t index, uint8_t topic))
{
    notice_fn = fn;
}

uint16_t
tiku_peer_ctl_failures(uint8_t index)
{
    return (index < TIKU_PEER_CTL_PEERS) ? side[index].failures : 0u;
}

void
tiku_peer_ctl_start(void)
{
    uint8_t i, any = 0u;

    for (i = 0; i < tiku_peer_count && i < TIKU_PEER_CTL_PEERS; i++) {
        const tiku_peer_t *p = tiku_peer_get(i);
        size_t n = strlen(p->name);

        if (tiku_peer_service(i, "ctl") < 0 || n + 5u > sizeof(side[i].name)) {
            continue;
        }
        memcpy(side[i].name, p->name, n);
        memcpy(side[i].name + n, "/ctl", 5u);
        side[i].present = 1u;
        any = 1u;
    }
    if (any != 0u && !tiku_process_is_running(&tiku_peer_ctl_process)) {
        tiku_peer_on_signal(ctl_signalled);
        (void)tiku_process_register("Peer control", &tiku_peer_ctl_process);
        tiku_process_start(&tiku_peer_ctl_process, (tiku_event_data_t)0);
    }
}

#endif /* TIKU_PEER_ENABLE */
