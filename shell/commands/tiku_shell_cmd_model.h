/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_model.h - "model" command: int8 models from /data.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_SHELL_CMD_MODEL_H_
#define TIKU_SHELL_CMD_MODEL_H_

#include <stdint.h>

/**
 * @brief "model" command handler.
 *
 * "info <model>" prints the shapes and the memory of a .tkm file in /data.
 * "run <model> <input> [times]" runs it on a file of int8 values and prints
 * its outputs and the time of a run.
 */
void tiku_shell_cmd_model(uint8_t argc, const char *argv[]);

#endif /* TIKU_SHELL_CMD_MODEL_H_ */
