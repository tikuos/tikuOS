# crypto.mk - the crypto service without its random generator, which needs an
# entropy source.  The crypto kit calls these files, so every build that
# lists the kit's hashes, MACs or AES takes them too.
#
# SPDX-License-Identifier: Apache-2.0
KCRYPTO_SRCS := kernel/crypto/tiku_crypto.c kernel/crypto/tiku_crypto_mac.c \
    $(wildcard kernel/crypto/sw/*.c)
