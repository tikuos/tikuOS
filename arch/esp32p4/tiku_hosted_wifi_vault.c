/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_hosted_wifi_vault.c - encrypted P4X Wi-Fi profile vault in TIKU_DURABLE.
 *
 * Stores one AES-256-GCM authenticated station profile with PBKDF2-HMAC-SHA256
 * key derivation and TRNG salt and nonce in the P4X flash mirror.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_hosted_wifi_arch.h"
#ifndef TIKU_P4_HOSTED_VAULT_HOST_TEST
#include "tiku_trng_arch.h"
#include "tiku_irq_arch.h"
#include <kernel/threads/tiku_thread.h>
#include <hal/tiku_watchdog_hal.h>
#endif
#include <interfaces/wireless/tiku_wireless_ap.h>
#include <hal/tiku_cpu.h>
#include <kernel/memory/tiku_mem.h>
#include <kernel/process/tiku_process.h>
#include <tikukits/crypto/pbkdf2/tiku_kits_crypto_pbkdf2.h>
#include <tikukits/crypto/gcm/tiku_kits_crypto_gcm.h>
#include <string.h>

#ifndef TIKU_P4X_VAULT_PBKDF2_ITERS
#define TIKU_P4X_VAULT_PBKDF2_ITERS 200000u
#endif

#define VAULT_MAGIC 0x50345731u /* "P4W1" */

typedef struct {
    uint8_t mode;
    uint8_t auth;
    uint8_t channel;
    uint8_t reserved;
    char    ssid[TIKU_WIRELESS_SSID_MAX + 1u];
    char    psk[TIKU_WIRELESS_PSK_MAX + 1u];
} vault_profile_t;

typedef struct {
    uint32_t magic;
    uint8_t  version[4];
    uint8_t  salt[16];
    uint8_t  nonce[12];
    uint8_t  ciphertext[sizeof(vault_profile_t)];
    uint8_t  tag[16];
} vault_record_t;

/* Durable vault object committed via tiku_mpu_unlock_nvm()/lock_nvm_status(). */
static TIKU_DURABLE vault_record_t durable_vault;

static vault_profile_t cached;
static uint8_t busy;
static uint8_t unlocked;
static int store_result;
static int storage_ready = 1;

#ifdef TIKU_P4_HOSTED_VAULT_HOST_TEST
extern int tiku_trng_arch_read_bytes(uint8_t *out, size_t length);
/** @brief The host test calls from its only context. */
static int in_kernel_foreground(void) { return 1; }
/** @brief The host test has no watchdog and no other processes. */
static void derive_progress(void *owner) { (void)owner; }
#else
/** @brief Whether the caller is the kernel thread outside an interrupt. */
static int in_kernel_foreground(void)
{
    return !tiku_p4_in_isr() && tiku_thread_in_kernel();
}

/** @brief Key derivation's progress call: kick the watchdog and dispatch one
 *         event of a process other than @p owner, the one that waits. */
static void derive_progress(void *owner)
{
    tiku_watchdog_kick();
    if (owner != NULL) {
        (void)tiku_process_run_except((struct tiku_process *)owner);
        tiku_current_process = (struct tiku_process *)owner;
    }
}
#endif

/** @brief Zero @p len bytes through a volatile pointer, so the compiler keeps
 *         the writes. */
static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0u;
    }
}

/** @brief Whether @p p is a profile the vault stores: a terminated SSID, and
 *         a passphrase that suits its authentication. */
static int valid_profile(const vault_profile_t *p)
{
    size_t sl = strnlen(p->ssid, sizeof p->ssid);
    size_t pl = strnlen(p->psk, sizeof p->psk);

    if (p->mode != 1u || p->reserved != 0u || p->channel != 0u ||
        sl == 0u || sl > TIKU_WIRELESS_SSID_MAX || pl > TIKU_WIRELESS_PSK_MAX) {
        return 0;
    }
    if (p->auth == TIKU_WIRELESS_AUTH_OPEN) {
        return pl == 0u;
    }
    if (p->auth == TIKU_WIRELESS_AUTH_WPA2_PSK) {
        return pl >= 8u;
    }
    if (p->auth == TIKU_WIRELESS_AUTH_WPA3_SAE) {
        return pl >= 1u;
    }
    return 0;
}

/** @brief Derive the 256-bit record key from a passphrase of 12 to 128
 *         characters with PBKDF2-SHA256; other processes run during it.
 *  @return TIKU_DRV_OK, TIKU_DRV_ERR_INVALID for the length, or
 *          TIKU_DRV_ERR_IO */
static int derive_key(const char *pass, const uint8_t salt[16], uint8_t key[32])
{
    size_t n = pass ? strnlen(pass, 129u) : 0u;
    if (n < 12u || n > 128u) {
        return TIKU_DRV_ERR_INVALID;
    }
    return tiku_kits_crypto_pbkdf2_sha256((const uint8_t *)pass, n,
                                          salt, 16u,
                                          TIKU_P4X_VAULT_PBKDF2_ITERS,
                                          key, derive_progress,
                                          TIKU_THIS()) == TIKU_KITS_CRYPTO_OK
           ? TIKU_DRV_OK : TIKU_DRV_ERR_IO;
}

/** @brief Whether @p v carries the magic and version of a stored record; its
 *         tag is not checked. */
static int record_present(const vault_record_t *v)
{
    return v->magic == VAULT_MAGIC && memcmp(v->version, "P4W1", 4u) == 0;
}

/** @brief Write @p next over the durable record. When the flush to flash
 *         fails, the copy in SRAM returns to the record before it.
 *  @return TIKU_DRV_OK, or TIKU_DRV_ERR_IO */
static int commit_record(const vault_record_t *next)
{
    vault_record_t backup;
    uint16_t saved;
    tiku_mem_err_t status;

    if (!storage_ready) {
        return TIKU_DRV_ERR_IO;
    }
    memcpy(&backup, &durable_vault, sizeof backup);

    tiku_atomic_enter();
    saved = tiku_mpu_unlock_nvm();
    tiku_mem_arch_nvm_write((uint8_t *)&durable_vault,
                            (const uint8_t *)next,
                            (tiku_mem_arch_size_t)sizeof durable_vault);
    status = tiku_mpu_lock_nvm_status(saved);
    if (status != TIKU_MEM_OK) {
        /* Restore SRAM working copy to the prior committed image on flush failure. */
        saved = tiku_mpu_unlock_nvm();
        tiku_mem_arch_nvm_write((uint8_t *)&durable_vault,
                                (const uint8_t *)&backup,
                                (tiku_mem_arch_size_t)sizeof durable_vault);
        tiku_mpu_arch_lock_nvm(saved);
    }
    tiku_atomic_exit();
    wipe_bytes(&backup, sizeof backup);
    return status == TIKU_MEM_OK ? TIKU_DRV_OK : TIKU_DRV_ERR_IO;
}

void tiku_p4_hosted_wifi_vault_remember(const char *ssid, const char *psk,
                                        tiku_wireless_auth_t auth)
{
    size_t slen, plen;
    uint8_t keep_unlocked = 0u;

    if (!ssid) {
        wipe_bytes(&cached, sizeof cached);
        unlocked = 0u;
        return;
    }
    slen = strnlen(ssid, TIKU_WIRELESS_SSID_MAX + 1u);
    plen = psk ? strnlen(psk, TIKU_WIRELESS_PSK_MAX + 1u) : 0u;
    if (slen == 0u || slen > TIKU_WIRELESS_SSID_MAX || plen > TIKU_WIRELESS_PSK_MAX) {
        wipe_bytes(&cached, sizeof cached);
        unlocked = 0u;
        return;
    }
    if (unlocked && cached.mode == 1u && cached.auth == (uint8_t)auth &&
        strlen(cached.ssid) == slen && memcmp(cached.ssid, ssid, slen) == 0 &&
        strlen(cached.psk) == plen &&
        (plen == 0u || memcmp(cached.psk, psk, plen) == 0)) {
        keep_unlocked = 1u;
    }
    wipe_bytes(&cached, sizeof cached);
    cached.mode = 1u;
    cached.auth = (uint8_t)auth;
    cached.channel = 0u;
    cached.reserved = 0u;
    memcpy(cached.ssid, ssid, slen);
    if (plen > 0u) {
        memcpy(cached.psk, psk, plen);
    }
    unlocked = keep_unlocked;
}

void tiku_p4_hosted_wifi_vault_clear_cache(void)
{
    wipe_bytes(&cached, sizeof cached);
    unlocked = 0u;
}

int tiku_p4_hosted_wifi_vault_storage_ready(void)
{
    return storage_ready;
}

void tiku_p4_hosted_wifi_vault_set_storage_ready(int ready)
{
    storage_ready = ready ? 1 : 0;
}

void tiku_p4_hosted_wifi_vault_reset_runtime(void)
{
    wipe_bytes(&cached, sizeof cached);
    busy = 0u;
    unlocked = 0u;
    store_result = TIKU_DRV_OK;
}

int tiku_p4_hosted_wifi_vault_forget(void)
{
    vault_record_t empty;
    int rc;

    if (!in_kernel_foreground() || busy) {
        return TIKU_DRV_ERR_TIMEOUT;
    }
    busy = 1u;
    memset(&empty, 0, sizeof empty);
    rc = record_present(&durable_vault) ? commit_record(&empty) : TIKU_DRV_OK;
    if (rc == TIKU_DRV_OK) {
        wipe_bytes(&cached, sizeof cached);
        unlocked = 0u;
    }
    store_result = rc;
    busy = 0u;
    return rc;
}

int tiku_wireless_save_profile(void)
{
    return TIKU_DRV_ERR_INVALID;
}

int tiku_wireless_save_encrypted(const char *passphrase)
{
    tiku_wireless_status_t st;
    vault_record_t next;
    uint8_t key[32];
    tiku_kits_crypto_gcm_ctx_t gcm;
    size_t plen;
    int rc;

    if (!in_kernel_foreground() || busy || !valid_profile(&cached) || !passphrase) {
        return TIKU_DRV_ERR_INVALID;
    }
    plen = strnlen(passphrase, 129u);
    if (plen < 12u || plen > 128u) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (tiku_wireless_status(&st) != TIKU_DRV_OK ||
        st.link_state != TIKU_WIRELESS_LINK_JOINED ||
        st.joined_ssid_len != strlen(cached.ssid) ||
        memcmp(st.joined_ssid, cached.ssid, st.joined_ssid_len) != 0) {
        return TIKU_DRV_ERR_INVALID;
    }

    busy = 1u;
    memset(&next, 0, sizeof next);
    memset(key, 0, sizeof key);
    memset(&gcm, 0, sizeof gcm);

    next.magic = VAULT_MAGIC;
    memcpy(next.version, "P4W1", 4u);
    rc = (tiku_trng_arch_read_bytes(next.salt, sizeof next.salt) == 0 &&
          tiku_trng_arch_read_bytes(next.nonce, sizeof next.nonce) == 0)
         ? TIKU_DRV_OK : TIKU_DRV_ERR_IO;
    if (rc == TIKU_DRV_OK) {
        rc = derive_key(passphrase, next.salt, key);
    }
    if (rc == TIKU_DRV_OK) {
        if (tiku_kits_crypto_gcm_init256(&gcm, key) != TIKU_KITS_CRYPTO_OK ||
            tiku_kits_crypto_gcm_encrypt(&gcm, next.nonce,
                                         next.version, 32u,
                                         (const uint8_t *)&cached,
                                         (uint16_t)sizeof cached,
                                         next.ciphertext, next.tag) != TIKU_KITS_CRYPTO_OK) {
            rc = TIKU_DRV_ERR_IO;
        }
    }
    if (rc == TIKU_DRV_OK) {
        rc = commit_record(&next);
    }

    wipe_bytes(key, sizeof key);
    wipe_bytes(&gcm, sizeof gcm);
    wipe_bytes(&next, sizeof next);
    store_result = rc;
    unlocked = (rc == TIKU_DRV_OK) ? 1u : 0u;
    busy = 0u;
    return rc;
}

int tiku_wireless_unlock_profile(const char *passphrase)
{
    tiku_wireless_status_t st;
    vault_record_t copy;
    vault_profile_t plain;
    uint8_t key[32];
    tiku_kits_crypto_gcm_ctx_t gcm;
    int rc;

    if (!in_kernel_foreground() || busy) {
        return TIKU_DRV_ERR_TIMEOUT;
    }
    if (tiku_wireless_status(&st) != TIKU_DRV_OK || st.up) {
        return TIKU_DRV_ERR_INVALID;
    }

    busy = 1u;
    memcpy(&copy, &durable_vault, sizeof copy);
    memset(&plain, 0, sizeof plain);
    memset(key, 0, sizeof key);
    memset(&gcm, 0, sizeof gcm);

    if (!record_present(&copy)) {
        rc = TIKU_DRV_ERR_INVALID;
    } else {
        rc = derive_key(passphrase, copy.salt, key);
    }
    if (rc == TIKU_DRV_OK) {
        if (tiku_kits_crypto_gcm_init256(&gcm, key) != TIKU_KITS_CRYPTO_OK ||
            tiku_kits_crypto_gcm_decrypt(&gcm, copy.nonce,
                                         copy.version, 32u,
                                         copy.ciphertext,
                                         (uint16_t)sizeof plain,
                                         copy.tag,
                                         (uint8_t *)&plain) != TIKU_KITS_CRYPTO_OK ||
            !valid_profile(&plain)) {
            rc = TIKU_DRV_ERR_INVALID;
        }
    }
    if (rc == TIKU_DRV_OK) {
        rc = tiku_wireless_power(1u);
    }
    busy = 0u;

    if (rc == TIKU_DRV_OK) {
        rc = tiku_wireless_connect_auth(plain.ssid, plain.psk,
                                        (tiku_wireless_auth_t)plain.auth);
    }
    if (rc == TIKU_DRV_OK) {
        cached = plain;
        unlocked = 1u;
    } else {
        (void)tiku_wireless_power(0u);
        wipe_bytes(&cached, sizeof cached);
        unlocked = 0u;
    }

    wipe_bytes(key, sizeof key);
    wipe_bytes(&gcm, sizeof gcm);
    wipe_bytes(&plain, sizeof plain);
    wipe_bytes(&copy, sizeof copy);
    return rc;
}

int tiku_wireless_saved_profile(tiku_wireless_saved_profile_t *out)
{
    vault_record_t copy;
    int present;

    if (!in_kernel_foreground() || !out) {
        return TIKU_DRV_ERR_INVALID;
    }
    if (busy) {
        return TIKU_DRV_ERR_TIMEOUT;
    }
    memset(out, 0, sizeof *out);
    memcpy(&copy, &durable_vault, sizeof copy);
    present = record_present(&copy);
    out->valid = present ? 1u : 0u;
    out->last_store_result = store_result;
    if (present && unlocked) {
        memcpy(out->ssid, cached.ssid, sizeof out->ssid);
        out->auth = cached.psk[0] ? cached.auth : TIKU_WIRELESS_AUTH_OPEN;
        out->access_point = 0u;
        out->channel = 0u;
    }
    wipe_bytes(&copy, sizeof copy);
    return TIKU_DRV_OK;
}
