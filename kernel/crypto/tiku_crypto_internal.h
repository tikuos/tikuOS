/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crypto_internal.h - what the files of kernel/crypto share.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CRYPTO_INTERNAL_H_
#define TIKU_CRYPTO_INTERNAL_H_

#include "tiku_crypto.h"

/**
 * @brief Keep the engine on for @p len bytes of hashing with @p alg, when
 *        they cost less there than in software.
 * @return 1 for a hold that tiku_crypto_release() ends, or 0
 */
int tiku_crypto_hash_hold(tiku_crypto_hash_alg_t alg, size_t len);

#endif /* TIKU_CRYPTO_INTERNAL_H_ */
