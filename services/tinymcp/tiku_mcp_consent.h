/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 * http://tinymcp.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_mcp_consent.h - the owner's yes before an agent reboots, sleeps,
 * powers down, retunes the clock or changes the memory layout.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_MCP_CONSENT_H_
#define TIKU_MCP_CONSENT_H_

#include <stddef.h>
#include <stdint.h>

#include <tinymcp.h>

/** What tiku_mcp_consent() returns when the action may go ahead. */
#define TIKU_MCP_CONSENT_GO 100

/** Seconds a question for consent stays open. */
#ifndef TIKU_MCP_CONSENT_TTL_S
#define TIKU_MCP_CONSENT_TTL_S 60u
#endif

/**
 * @brief Judge one command of a line: a phrase or a name to stop at, or NULL
 *        to go on.  @p later is non-zero for a command the line only stores.
 */
typedef const char *(*tiku_mcp_judge_t)(uint8_t argc, const char *const *argv,
                                        int later);

/**
 * @brief Pass @p judge the commands @p line would make the shell run or store.
 *
 * The line is split as the shell splits it, quotes dropped.  An alias stands
 * for the commands of its body, and if, repeat, once, every, on, init add,
 * lp add and alias for the command they are given.
 *
 * @return The first non-NULL answer, or NULL
 */
const char *tiku_mcp_judge_line(const char *line, tiku_mcp_judge_t judge);

/**
 * @brief What writing @p path would do, when that needs the owner's yes.
 *
 * The path is resolved as the shell's write resolves it.  A relative one also
 * counts when its last segments are those of a path that asks.
 *
 * @return A phrase ("change the CPU clock"), or NULL when it needs none
 */
const char *tiku_mcp_consent_write(const char *path);

/**
 * @brief The same for a shell line, over the commands tiku_mcp_judge_line()
 *        finds in it.
 */
const char *tiku_mcp_consent_line(const char *line);

/**
 * @brief Ask the owner before @p action ("w <path> <value>" or "s <line>"),
 *        described by @p desc, for the client of @p stream.
 *
 * A client that can elicit gets an input_required form; any other gets a
 * token, whose write to /sys/mcp/consent grants the same call made again
 * within TIKU_MCP_CONSENT_TTL_S.  The journal records ask and answer.
 *
 * @return TIKU_MCP_CONSENT_GO to act now; else the tool's return code,
 *         TINYMCP_NEED_INPUT or TINYMCP_TOOL_ERROR with the reason in
 *         @p text
 */
int tiku_mcp_consent(tinymcp_t *stream, const char *action, const char *desc,
                     tinymcp_sink_t *text);

/** @brief /sys/mcp/consent: the open question's read, and the token's write. */
int tiku_mcp_consent_read(char *buf, size_t max);
int tiku_mcp_consent_grant(const char *buf, size_t len);

#endif /* TIKU_MCP_CONSENT_H_ */
