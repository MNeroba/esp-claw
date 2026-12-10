/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * Private, fixed-format ownership journal for one staged file transaction.
 *
 * The record is evidence that this transaction directory was created by the
 * claw_utils publication helper for the exact target basename and that the
 * sizes below were observed before publication.  A record is only trusted
 * when its magic, version, phase, flags, target name and CRC all validate and
 * the caller has independently established that the directory entries are
 * limited to the expected names.  The journal is not a content checksum and
 * is not cryptographic proof against a hostile writer on the same filesystem.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_UTILS_TXN_DIR_SUFFIX       ".claw-txn"
#define CLAW_UTILS_TXN_JOURNAL_NAME     "journal"
#define CLAW_UTILS_TXN_STAGE_NAME       "new"
#define CLAW_UTILS_TXN_BACKUP_NAME      "old"

#define CLAW_UTILS_TXN_JOURNAL_MAGIC    "CLWTXNJ1"
#define CLAW_UTILS_TXN_JOURNAL_VERSION  1u
#define CLAW_UTILS_TXN_JOURNAL_NAME_MAX 255u

/* Conservative boot reconciliation bounds.  They may be overridden by a
 * platform build, but every bound must stay finite. */
#ifndef CLAW_UTILS_TXN_SCAN_DEPTH_MAX
#define CLAW_UTILS_TXN_SCAN_DEPTH_MAX 8
#endif
#ifndef CLAW_UTILS_TXN_SCAN_ENTRIES_MAX
#define CLAW_UTILS_TXN_SCAN_ENTRIES_MAX 4096
#endif
#ifndef CLAW_UTILS_TXN_SCAN_TXN_MAX
#define CLAW_UTILS_TXN_SCAN_TXN_MAX 256
#endif
#ifndef CLAW_UTILS_TXN_SCAN_PENDING_BYTES
#define CLAW_UTILS_TXN_SCAN_PENDING_BYTES 32768
#endif

/* Bits in the journal flags byte.  Unknown bits make the record invalid. */
#define CLAW_UTILS_TXN_FLAG_CREATE_ONLY 0x01u

typedef enum {
    CLAW_UTILS_TXN_PHASE_STAGING = 1,   /* Directory acquired, stage may be written. */
    CLAW_UTILS_TXN_PHASE_PREPARED = 2,  /* Stage closed and sized, publication may start. */
    CLAW_UTILS_TXN_PHASE_BACKED_UP = 3, /* Original moved to "old", target absent. */
    CLAW_UTILS_TXN_PHASE_COMMITTED = 4, /* Stage moved to target and verified. */
} claw_utils_file_txn_phase_t;

typedef struct {
    uint8_t phase;
    uint8_t flags;
    uint16_t name_len;
    uint64_t old_size;
    uint64_t new_size;
    char target_name[CLAW_UTILS_TXN_JOURNAL_NAME_MAX + 1];
} claw_utils_file_txn_journal_t;

enum {
    CLAW_UTILS_TXN_JOURNAL_OFF_MAGIC     = 0,
    CLAW_UTILS_TXN_JOURNAL_OFF_VERSION   = 8,
    CLAW_UTILS_TXN_JOURNAL_OFF_PHASE     = 10,
    CLAW_UTILS_TXN_JOURNAL_OFF_FLAGS     = 11,
    CLAW_UTILS_TXN_JOURNAL_OFF_NAME_LEN  = 12,
    CLAW_UTILS_TXN_JOURNAL_OFF_RESERVED  = 14,
    CLAW_UTILS_TXN_JOURNAL_OFF_OLD_SIZE  = 16,
    CLAW_UTILS_TXN_JOURNAL_OFF_NEW_SIZE  = 24,
    CLAW_UTILS_TXN_JOURNAL_OFF_TARGET    = 32,
    CLAW_UTILS_TXN_JOURNAL_OFF_CRC       =
        CLAW_UTILS_TXN_JOURNAL_OFF_TARGET + (int)CLAW_UTILS_TXN_JOURNAL_NAME_MAX,
    CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE   =
        CLAW_UTILS_TXN_JOURNAL_OFF_CRC + 4,
};

static inline uint16_t claw_utils_txn_get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t claw_utils_txn_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t claw_utils_txn_get_u64(const uint8_t *p)
{
    return (uint64_t)claw_utils_txn_get_u32(p) |
           ((uint64_t)claw_utils_txn_get_u32(p + 4) << 32);
}

static inline void claw_utils_txn_put_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static inline void claw_utils_txn_put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static inline void claw_utils_txn_put_u64(uint8_t *p, uint64_t value)
{
    claw_utils_txn_put_u32(p, (uint32_t)value);
    claw_utils_txn_put_u32(p + 4, (uint32_t)(value >> 32));
}

/* Tableless CRC-32 (IEEE 802.3), covered bytes are everything before the CRC. */
static inline uint32_t claw_utils_txn_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

static inline bool claw_utils_txn_phase_is_valid(uint8_t phase)
{
    return phase >= (uint8_t)CLAW_UTILS_TXN_PHASE_STAGING &&
           phase <= (uint8_t)CLAW_UTILS_TXN_PHASE_COMMITTED;
}

static inline bool claw_utils_file_txn_journal_encode(
    uint8_t phase, uint8_t flags, const char *target_name,
    uint64_t old_size, uint64_t new_size,
    uint8_t *out, size_t out_size)
{
    if (!target_name || !out || out_size != (size_t)CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE ||
        !claw_utils_txn_phase_is_valid(phase) ||
        (flags & (uint8_t)~CLAW_UTILS_TXN_FLAG_CREATE_ONLY) != 0) {
        return false;
    }
    size_t name_len = 0;
    while (name_len <= CLAW_UTILS_TXN_JOURNAL_NAME_MAX && target_name[name_len]) {
        ++name_len;
    }
    if (name_len == 0 || name_len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return false;
    }

    memset(out, 0, out_size);
    memcpy(out + CLAW_UTILS_TXN_JOURNAL_OFF_MAGIC, CLAW_UTILS_TXN_JOURNAL_MAGIC, 8);
    claw_utils_txn_put_u16(out + CLAW_UTILS_TXN_JOURNAL_OFF_VERSION,
                           (uint16_t)CLAW_UTILS_TXN_JOURNAL_VERSION);
    out[CLAW_UTILS_TXN_JOURNAL_OFF_PHASE] = phase;
    out[CLAW_UTILS_TXN_JOURNAL_OFF_FLAGS] = flags;
    claw_utils_txn_put_u16(out + CLAW_UTILS_TXN_JOURNAL_OFF_NAME_LEN, (uint16_t)name_len);
    claw_utils_txn_put_u64(out + CLAW_UTILS_TXN_JOURNAL_OFF_OLD_SIZE, old_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_TXN_JOURNAL_OFF_NEW_SIZE, new_size);
    memcpy(out + CLAW_UTILS_TXN_JOURNAL_OFF_TARGET, target_name, name_len);
    claw_utils_txn_put_u32(out + CLAW_UTILS_TXN_JOURNAL_OFF_CRC,
                           claw_utils_txn_crc32(out, (size_t)CLAW_UTILS_TXN_JOURNAL_OFF_CRC));
    return true;
}

static inline bool claw_utils_file_txn_journal_decode(
    const uint8_t *buf, size_t len, claw_utils_file_txn_journal_t *out)
{
    if (!buf || !out || len != (size_t)CLAW_UTILS_TXN_JOURNAL_RECORD_SIZE) {
        return false;
    }
    if (memcmp(buf + CLAW_UTILS_TXN_JOURNAL_OFF_MAGIC,
               CLAW_UTILS_TXN_JOURNAL_MAGIC, 8) != 0) {
        return false;
    }
    if (claw_utils_txn_get_u16(buf + CLAW_UTILS_TXN_JOURNAL_OFF_VERSION) !=
        CLAW_UTILS_TXN_JOURNAL_VERSION) {
        return false;
    }
    if (claw_utils_txn_get_u16(buf + CLAW_UTILS_TXN_JOURNAL_OFF_RESERVED) != 0) {
        return false;
    }
    const uint8_t phase = buf[CLAW_UTILS_TXN_JOURNAL_OFF_PHASE];
    const uint8_t flags = buf[CLAW_UTILS_TXN_JOURNAL_OFF_FLAGS];
    if (!claw_utils_txn_phase_is_valid(phase) ||
        (flags & (uint8_t)~CLAW_UTILS_TXN_FLAG_CREATE_ONLY) != 0) {
        return false;
    }
    const uint16_t name_len = claw_utils_txn_get_u16(buf + CLAW_UTILS_TXN_JOURNAL_OFF_NAME_LEN);
    if (name_len == 0 || name_len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return false;
    }
    const uint32_t expected_crc = claw_utils_txn_crc32(buf, (size_t)CLAW_UTILS_TXN_JOURNAL_OFF_CRC);
    if (claw_utils_txn_get_u32(buf + CLAW_UTILS_TXN_JOURNAL_OFF_CRC) != expected_crc) {
        return false;
    }
    const uint8_t *name = buf + CLAW_UTILS_TXN_JOURNAL_OFF_TARGET;
    if (memchr(name, '\0', name_len) != NULL) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->phase = phase;
    out->flags = flags;
    out->name_len = name_len;
    out->old_size = claw_utils_txn_get_u64(buf + CLAW_UTILS_TXN_JOURNAL_OFF_OLD_SIZE);
    out->new_size = claw_utils_txn_get_u64(buf + CLAW_UTILS_TXN_JOURNAL_OFF_NEW_SIZE);
    memcpy(out->target_name, name, name_len);
    out->target_name[name_len] = '\0';
    return true;
}

#ifdef __cplusplus
}
#endif
