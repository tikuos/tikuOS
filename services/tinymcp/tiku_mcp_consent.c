/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 * http://tinymcp.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_mcp_consent.c - which actions ask the owner first, and the one
 * question for consent open at a time.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_mcp_consent.h"

#include <stdio.h>
#include <string.h>

#include "tiku_mcp.h"
#include "tiku_mcp_ask.h"
#include <kernel/timers/tiku_clock.h>
#include <kernel/vfs/tiku_vfs.h>
#include <shell/tiku_shell.h>
#include <shell/tiku_shell_alias.h>
#include <shell/tiku_shell_config.h>
#include <shell/tiku_shell_cwd.h>
#include <shell/tiku_shell_parser.h>

/*---------------------------------------------------------------------------*/
/* WHAT ASKS                                                                 */
/*---------------------------------------------------------------------------*/

/* Writes that ask, by path prefix. */
static const struct {
    const char *prefix;
    const char *desc;
} writes[] = {
    { "/sys/cpu/freq",           "change the CPU clock" },
    { "/sys/mem/layout/stage",   "change the memory layout, which can erase "
                                 "the store" },
    { "/sys/mem/layout/recover", "recover a memory layout over the store" },
};

/** @brief 1 when a relative @p path could name @p want from some directory:
 *         the segments after its last ".." are @p want's last ones. */
static int
could_name(const char *want, const char *path)
{
    char tail[TIKU_SHELL_CWD_SIZE];
    size_t n = 0u, len, k = strlen(want);
    const char *seg;

    while (tiku_vfs_next_segment(&path, &seg, &len)) {
        if (len == 1u && seg[0] == '.') {
            continue;
        }
        if (len == 2u && seg[0] == '.' && seg[1] == '.') {
            n = 0u;
            continue;
        }
        if (n + len + 1u > sizeof tail) {
            return 0;
        }
        tail[n++] = '/';
        memcpy(tail + n, seg, len);
        n += len;
    }
    return n != 0u && n <= k && memcmp(want + k - n, tail, n) == 0;
}

const char *
tiku_mcp_consent_write(const char *path)
{
    char real[TIKU_SHELL_CWD_SIZE];
    unsigned i;

    tiku_shell_cwd_resolve(path, real, sizeof real);
    for (i = 0; i < sizeof writes / sizeof writes[0]; i++) {
        /* An alias body can cd before it writes a relative path. */
        if (strncmp(real, writes[i].prefix, strlen(writes[i].prefix)) == 0 ||
            (path[0] != '/' && could_name(writes[i].prefix, path))) {
            return writes[i].desc;
        }
    }
    return (const char *)0;
}

/** @brief The judge for consent: the phrase for one command, or NULL. */
static const char *
command_desc(uint8_t argc, const char *const *argv, int later)
{
    uint8_t i;

    (void)later;                /* a stored command asks when it is stored */
    if (strcmp(argv[0], "reboot") == 0) {
        return "reboot the board";
    }
    if (strcmp(argv[0], "sleep") == 0 && argc > 1u) {
        return "change the low-power sleep mode";
    }
    if (strcmp(argv[0], "power") == 0) {
        for (i = 1u; i < argc; i++) {
            if (strcmp(argv[i], "off") == 0 || strcmp(argv[i], "down") == 0) {
                return "power a part of the board down";
            }
        }
        return (const char *)0;
    }
    if (strcmp(argv[0], "freq") == 0 && argc > 1u &&
        strcmp(argv[1], "probe") != 0) {
        return "change the CPU clock";
    }
    if (strcmp(argv[0], "layout") == 0 && argc > 1u &&
        (strcmp(argv[1], "stage") == 0 || strcmp(argv[1], "recover") == 0)) {
        return "change the memory layout, which can erase the store";
    }
    if ((strcmp(argv[0], "write") == 0 || strcmp(argv[0], "toggle") == 0) &&
        argc > 1u) {
        return tiku_mcp_consent_write(argv[1]);
    }
    return (const char *)0;
}

const char *
tiku_mcp_consent_line(const char *line)
{
    return tiku_mcp_judge_line(line, command_desc);
}

/*---------------------------------------------------------------------------*/
/* THE COMMANDS IN A LINE                                                    */
/*---------------------------------------------------------------------------*/

/* Alias bodies judged inside one another; the shell runs no more than four. */
#define ALIAS_NEST_MAX 4u

/** @brief Where the command that argv[0] runs or stores starts in @p argv, or
 *         0; @p later is set for a stored one. */
static uint8_t
inner_at(uint8_t argc, const char *const *argv, int *later)
{
    const char *kind = argc > 2u ? argv[2] : "";
    uint8_t at = 0u;
    int stored = 1;

    if (strcmp(argv[0], "if") == 0) {
        at = 4u;                        /* if <path> <op> <value> */
        stored = 0;
    } else if (strcmp(argv[0], "repeat") == 0) {
        at = 2u;                        /* repeat <count> */
        stored = 0;
    } else if (strcmp(argv[0], "once") == 0 || strcmp(argv[0], "every") == 0 ||
               strcmp(argv[0], "alias") == 0) {
        at = 2u;                        /* once <seconds>, alias <name> */
    } else if (strcmp(argv[0], "on") == 0 && argc > 1u) {
        /* on changed <path>, or on <path> <op> <value> [wake] */
        at = strcmp(argv[1], "changed") == 0 ? 3u : 4u;
        if (argc > at + 1u && strcmp(argv[at], "wake") == 0) {
            at++;
        }
    } else if (argc > 1u && strcmp(argv[1], "add") == 0) {
        if (strcmp(argv[0], "init") == 0) {
            at = 4u;                    /* init add <seq> <name> */
        } else if (strcmp(argv[0], "lp") == 0) {
            at = strcmp(kind, "timer") == 0 ? 5u
                 : strcmp(kind, "i2c") == 0 ? 10u : 8u;
        }
    }
    if (at == 0u || argc <= at) {
        return 0u;
    }
    if (stored) {
        *later = 1;
    }
    return at;
}

/** @brief Join argv[at..argc) with single spaces, in place in the line they
 *         were split from; each lies past the end of the one before. */
static char *
join(char *text, uint8_t argc, const char *const *argv, uint8_t at)
{
    char *out = text + (argv[at] - text);
    size_t n = strlen(out), len;

    while (++at < argc) {
        len = strlen(argv[at]);
        out[n++] = ' ';
        memmove(out + n, argv[at], len + 1u);
        n += len;
    }
    return out;
}

static const char *judge_body(char *body, tiku_mcp_judge_t judge, int later,
                              unsigned depth);

#if TIKU_SHELL_ALIASES_ENABLE
/** @brief Judge the body of the alias @p name, when there is one. */
static const char *
judge_alias(const char *name, tiku_mcp_judge_t judge, int later,
            unsigned depth)
{
    char copy[TIKU_SHELL_ALIAS_BODY_MAX + 1];
    const char *body = tiku_shell_alias_lookup(name);

    if (body == (const char *)0 || depth >= ALIAS_NEST_MAX) {
        return (const char *)0;
    }
    (void)strncpy(copy, body, sizeof copy - 1u);
    copy[sizeof copy - 1u] = 0;
    return judge_body(copy, judge, later, depth + 1u);
}
#endif

/** @brief Judge the command in @p text, then each command inside it; @p text
 *         is split as the shell splits it. */
static const char *
judge_command(char *text, tiku_mcp_judge_t judge, int later, unsigned depth)
{
    const char *argv[TIKU_SHELL_MAX_ARGS];
    const char *found;
    uint8_t argc, at;

    for (;;) {
        argc = tiku_shell_parser_split(text, argv);
        if (argc == 0u || argc > TIKU_SHELL_MAX_ARGS) {
            return (const char *)0;     /* the shell runs neither */
        }
        found = judge(argc, argv, later);
#if TIKU_SHELL_ALIASES_ENABLE
        if (found == (const char *)0) {
            found = judge_alias(argv[0], judge, later, depth);
        }
#endif
        if (found != (const char *)0) {
            return found;
        }
        at = inner_at(argc, argv, &later);
        if (at == 0u) {
            return (const char *)0;
        }
        text = join(text, argc, argv, at);
        if (strcmp(argv[0], "alias") == 0) {
            return judge_body(text, judge, later, depth);
        }
    }
}

/** @brief Judge each ';'-separated command of an alias body. */
static const char *
judge_body(char *body, tiku_mcp_judge_t judge, int later, unsigned depth)
{
    const char *found = (const char *)0;
    char *next;

    while (body != (char *)0 && found == (const char *)0) {
        next = strchr(body, ';');
        if (next != (char *)0) {
            *next++ = 0;
        }
        found = judge_command(body, judge, later, depth);
        body = next;
    }
    return found;
}

const char *
tiku_mcp_judge_line(const char *line, tiku_mcp_judge_t judge)
{
    char buf[TIKU_SHELL_LINE_SIZE];

    (void)strncpy(buf, line, sizeof buf - 1u);
    buf[sizeof buf - 1u] = 0;
    return judge_command(buf, judge, 0, 0u);
}

/*---------------------------------------------------------------------------*/
/* THE OPEN QUESTION                                                         */
/*---------------------------------------------------------------------------*/

#define ACTION_MAX (TIKU_SHELL_LINE_SIZE + 8u)

static struct {
    char          action[ACTION_MAX];      /* "w <path> <value>" or "s <line>" */
    char          client[TINYMCP_CLIENT_MAX];
    char          state[12];               /* "c<nonce>": the form's state */
    const char   *desc;
    unsigned long token;                   /* the handshake era's code */
    unsigned long since;                   /* seconds when it was asked */
    uint8_t       used;
    uint8_t       granted;                 /* the token came back */
} pending;

static unsigned long serial;               /* questions asked since boot */

/* The form: one checkbox. */
static const char schema[] =
    "{\"type\":\"object\",\"properties\":{\"confirm\":{\"type\":\"boolean\","
    "\"title\":\"Allow it\"}},\"required\":[\"confirm\"]}";
static char message[160];

/** @brief Drop the question once its time has passed. */
static void
expire(void)
{
    if (pending.used &&
        tiku_clock_seconds() - pending.since > TIKU_MCP_CONSENT_TTL_S) {
        pending.used = 0u;
    }
}

/** @brief A journal entry "<verb>: <desc>" under @p who. */
static void
journal_consent(const char *who, const char *verb, const char *desc)
{
    char line[TIKU_MCP_JOURNAL_TEXT];

    (void)snprintf(line, sizeof line, "%s: %s", verb, desc);
    tiku_mcp_journal(who, line);
}

/** @brief Open a new question for @p action from @p who. */
static void
open_question(const char *action, const char *desc, const char *who)
{
    serial++;
    (void)strncpy(pending.action, action, sizeof pending.action - 1u);
    pending.action[sizeof pending.action - 1u] = 0;
    (void)strncpy(pending.client, who, sizeof pending.client - 1u);
    pending.client[sizeof pending.client - 1u] = 0;
    (void)snprintf(pending.state, sizeof pending.state, "c%lu", serial);
    /* Six digits from the clock and the count: a code the person relays,
     * not a secret from the client, which reads it in the refusal. */
    pending.token = (((unsigned long)tiku_clock_time() * 2654435761ul) ^
                     (serial * 40503ul)) % 900000ul + 100000ul;
    pending.desc = desc;
    pending.since = tiku_clock_seconds();
    pending.granted = 0u;
    pending.used = 1u;
}

int
tiku_mcp_consent(tinymcp_t *stream, const char *action, const char *desc,
                 tinymcp_sink_t *text)
{
    const char *who = tinymcp_client(stream)[0] ? tinymcp_client(stream)
                                                : "agent";
    int same;

    expire();
    same = pending.used && strcmp(pending.action, action) == 0 &&
           strcmp(pending.client, who) == 0;
    if (tinymcp_client_elicits(stream)) {
        char state[sizeof pending.state];
        int act = tinymcp_input_action(stream, "confirm");

        if (same && tinymcp_request_state(stream, state, sizeof state) >= 0 &&
            strcmp(state, pending.state) == 0) {
            if (act == TINYMCP_INPUT_ACCEPT &&
                tinymcp_input_bool(stream, "confirm", "confirm") == 1) {
                pending.used = 0u;
                journal_consent(who, "allowed", desc);
                return TIKU_MCP_CONSENT_GO;
            }
            if (act == TINYMCP_INPUT_DECLINE || act == TINYMCP_INPUT_CANCEL) {
                pending.used = 0u;
                journal_consent(who, "refused", desc);
                (void)tinymcp_sink_puts(text, "the owner said no; nothing "
                                              "was done");
                return TINYMCP_TOOL_ERROR;
            }
        }
        open_question(action, desc, who);
        (void)snprintf(message, sizeof message, "%s asks to %s.  Allow it?",
                       who, desc);
        (void)tinymcp_elicit(stream, "confirm", message, schema,
                             pending.state);
        journal_consent(who, "asked consent", desc);
        return TINYMCP_NEED_INPUT;
    }
    if (same && pending.granted) {
        pending.used = 0u;
        journal_consent(who, "allowed", desc);
        return TIKU_MCP_CONSENT_GO;
    }
    open_question(action, desc, who);
    {
        char line[200];

        (void)snprintf(line, sizeof line,
                       "%s needs the owner's yes, and this client cannot ask "
                       "through MCP.  Ask the person; with their yes, write "
                       "%lu to /sys/mcp/consent and make the same call again "
                       "within %u s.", desc, pending.token,
                       (unsigned)TIKU_MCP_CONSENT_TTL_S);
        (void)tinymcp_sink_puts(text, line);
    }
    journal_consent(who, "asked consent", desc);
    return TINYMCP_TOOL_ERROR;
}

int
tiku_mcp_consent_read(char *buf, size_t max)
{
    expire();
    if (!pending.used) {
        return snprintf(buf, max, "none\n");
    }
    return snprintf(buf, max, "%s asks to %s%s\n", pending.client,
                    pending.desc, pending.granted ? " (allowed)" : "");
}

int
tiku_mcp_consent_grant(const char *buf, size_t len)
{
    unsigned long token = 0ul;
    size_t i;

    expire();
    if (len > 0u && buf[len - 1u] == '\n') {
        len--;
    }
    for (i = 0u; i < len; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            return TIKU_VFS_EINVAL;
        }
        token = token * 10ul + (unsigned long)(buf[i] - '0');
    }
    if (len == 0u || !pending.used || token != pending.token) {
        return TIKU_VFS_EINVAL;
    }
    pending.granted = 1u;
    journal_consent(tiku_mcp_actor(), "granted", pending.desc);
    return 0;
}
