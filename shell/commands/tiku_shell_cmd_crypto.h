/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_crypto.h - "crypto" command: the crypto service at the prompt.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SHELL_CMD_CRYPTO_H_
#define TIKU_SHELL_CMD_CRYPTO_H_

#include <stdint.h>

/**
 * @brief "crypto" command handler.
 *
 * Without arguments it lists the algorithms with the provider of each.
 * "hash [alg] <path>" prints a file's digest, "test" checks each algorithm
 * against a known answer, and "bench" times them.
 */
void tiku_shell_cmd_crypto(uint8_t argc, const char *argv[]);

#endif /* TIKU_SHELL_CMD_CRYPTO_H_ */
