# crypto.mk - the crypto service without its random generator, which needs an
# entropy source, and the keys made with it.  The crypto kit calls these
# files, so every build that lists one of the kit's takes them too.
#
# SPDX-License-Identifier: Apache-2.0
KCRYPTO_SRCS := kernel/crypto/tiku_crypto.c kernel/crypto/tiku_crypto_mac.c \
    kernel/crypto/tiku_crypto_ec.c kernel/crypto/tiku_crypto_x25519.c \
    kernel/crypto/tiku_crypto_rsa.c \
    $(wildcard kernel/crypto/sw/*.c)
