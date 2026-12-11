/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

/*
 * Private, fixed-format ownership journal for one two-file staged transaction.
 *
 * The record names both targets (same directory), records the sizes observed
 * before publication, a CRC of each staged replacement and, in v2, a CRC of
 * each prior file.  It is evidence that this transaction directory was
 * created by the claw_utils pair publication helper for exactly these two
 * names.  A record is trusted only when magic, version, phase, flags, both
 * names, sizes and CRCs validate and the directory contains only the expected
 * entries.
 *
 * Format history:
 *   v1, 570 bytes -- prior/new sizes, staged CRCs, no prior-content CRC.
 *       A v1 backup can therefore be checked by size only, which cannot prove
 *       that it still holds the recorded prior bytes.  v1 records are still
 *       decoded, but recovery never trusts a size-only backup: it resolves
 *       only states that need no prior-content proof (staging cleanup, a
 *       fully verified new pair with no backup, a proven-absent prior pair),
 *       and it never restores or deletes a v1 backup.  Everything else stays
 *       RETAINED for an operator.
 *   v2, 578 bytes -- the v1 prefix is unchanged; prior CRCs are inserted
 *       before the moved record CRC.  Recovery must verify size AND prior CRC
 *       before a backup is restored or deleted, and same-size old/new target
 *       content is distinguished with old_crc and new_crc instead of "not
 *       equal to the new CRC".  A CRC read failure is never a state: it is an
 *       error and the transaction is retained.
 *
 * The prior CRC is not cryptographic proof against a hostile writer on the
 * same filesystem.  It closes the accidental/stale-backup gap that a size
 * check leaves open.  Publishing still has to compute the prior CRC by
 * reading each existing target once before the first rename.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp_err.h"
#include "claw_utils_file.h"
#include "claw_utils_file_txn_journal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_UTILS_PAIR_TXN_DIR_SUFFIX   CLAW_UTILS_FILE_PAIR_TXN_SUFFIX
#define CLAW_UTILS_PAIR_TXN_JOURNAL_NAME "journal"
#define CLAW_UTILS_PAIR_TXN_STAGE0_NAME  "new.0"
#define CLAW_UTILS_PAIR_TXN_STAGE1_NAME  "new.1"
#define CLAW_UTILS_PAIR_TXN_BACKUP0_NAME "old.0"
#define CLAW_UTILS_PAIR_TXN_BACKUP1_NAME "old.1"

#define CLAW_UTILS_PAIR_TXN_JOURNAL_MAGIC      "CLWPAIR1"
#define CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION_V1 1u
#define CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION    2u

/* Fixed stack buffer used to hash one file.  Hashing is streaming, so the
 * helper/recovery footprint does not depend on the file size. */
#define CLAW_UTILS_PAIR_CRC_CHUNK_SIZE 256u

/* Bits in the journal flags byte.  Unknown bits make the record invalid. */
#define CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED  0x01u
#define CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED 0x02u
#define CLAW_UTILS_PAIR_FLAG_KNOWN_MASK \
    (CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED | CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED)

typedef enum {
    /* Directory acquired; both stage files may still be written. */
    CLAW_UTILS_PAIR_PHASE_STAGING = 1,
    /* Both stages closed and sized; nothing has been renamed yet. */
    CLAW_UTILS_PAIR_PHASE_PREPARED = 2,
    /* First target moved to old.0 (or absent before); target may be missing. */
    CLAW_UTILS_PAIR_PHASE_FIRST_BACKED_UP = 3,
    /* First stage published at the first target; second target untouched. */
    CLAW_UTILS_PAIR_PHASE_FIRST_PUBLISHED = 4,
    /* Second target moved to old.1 (or absent before); target may be missing. */
    CLAW_UTILS_PAIR_PHASE_SECOND_BACKED_UP = 5,
    /* Both stages published and verified. */
    CLAW_UTILS_PAIR_PHASE_COMMITTED = 6,
} claw_utils_file_pair_phase_t;

typedef struct {
    uint8_t version;   /* 1: legacy, prior CRCs unavailable; 2: prior CRCs valid */
    uint8_t phase;
    uint8_t flags;
    uint16_t first_name_len;
    uint16_t second_name_len;
    uint64_t old_size[2];
    uint64_t new_size[2];
    uint32_t old_crc[2];  /* always zero for a v1 record */
    uint32_t new_crc[2];
    char first_name[CLAW_UTILS_TXN_JOURNAL_NAME_MAX + 1];
    char second_name[CLAW_UTILS_TXN_JOURNAL_NAME_MAX + 1];
} claw_utils_file_pair_journal_t;

enum {
    CLAW_UTILS_PAIR_JOURNAL_OFF_MAGIC      = 0,
    CLAW_UTILS_PAIR_JOURNAL_OFF_VERSION    = 8,
    CLAW_UTILS_PAIR_JOURNAL_OFF_PHASE      = 10,
    CLAW_UTILS_PAIR_JOURNAL_OFF_FLAGS      = 11,
    CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_LEN  = 12,
    CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_LEN = 14,
    CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_SIZE  = 16,
    CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_SIZE  = 24,
    CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_SIZE  = 32,
    CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_SIZE  = 40,
    CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_CRC   = 48,
    CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_CRC   = 52,
    CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_NAME = 56,
    CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME =
        CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_NAME + (int)CLAW_UTILS_TXN_JOURNAL_NAME_MAX,
    /* v1 record CRC lives where v2 starts its prior-CRC block. */
    CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC =
        CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME + (int)CLAW_UTILS_TXN_JOURNAL_NAME_MAX,
    CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_CRC = CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC,
    CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_CRC = CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_CRC + 4,
    CLAW_UTILS_PAIR_JOURNAL_OFF_CRC      = CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_CRC + 4,
    CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE =
        CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC + 4,
    CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE =
        CLAW_UTILS_PAIR_JOURNAL_OFF_CRC + 4,
};

/* The wire layout is consumed by hosts and firmware with a fixed journal file
 * size check for each version; changing any of these values requires a new
 * version, not a silent in-place change. */
_Static_assert(CLAW_UTILS_TXN_JOURNAL_NAME_MAX == 255u,
               "pair journal layout assumes the shared 255-byte name bound");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME == 311,
               "pair journal v1 name layout changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC == 566,
               "pair journal v1 CRC offset changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_CRC == 566,
               "pair journal v2 prior CRC offset changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_CRC == 570,
               "pair journal v2 prior CRC offset changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_OFF_CRC == 574,
               "pair journal v2 record CRC offset changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE == 570,
               "pair journal v1 record size changed");
_Static_assert(CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE == 578,
               "pair journal v2 record size changed");

static inline bool claw_utils_pair_phase_is_valid(uint8_t phase)
{
    return phase >= (uint8_t)CLAW_UTILS_PAIR_PHASE_STAGING &&
           phase <= (uint8_t)CLAW_UTILS_PAIR_PHASE_COMMITTED;
}

/* A decoded v2 record carries prior-content CRCs.  v1 records never do, so a
 * caller must not treat old_size as proof of the backup content. */
static inline bool claw_utils_file_pair_journal_has_old_crc(
    const claw_utils_file_pair_journal_t *journal)
{
    return journal && journal->version >= CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION;
}

/* Incremental CRC-32 (IEEE 802.3): start with 0xFFFFFFFF, feed every byte,
 * then complement the result.  A torn or padded journal record cannot decode
 * because the stored CRC covers every byte before it. */
static inline uint32_t claw_utils_pair_crc_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return crc;
}

static inline uint32_t claw_utils_pair_crc32(const void *data, size_t len)
{
    return ~claw_utils_pair_crc_update(0xFFFFFFFFu, data, len);
}

static inline bool claw_utils_pair_name_valid(const char *name)
{
    if (!name || !name[0]) {
        return false;
    }
    const size_t len = strlen(name);
    if (len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return false;
    }
    return !(strcmp(name, ".") == 0 || strcmp(name, "..") == 0);
}

typedef struct {
    const char *first_name;
    const char *second_name;
    size_t first_name_len;
    size_t second_name_len;
} claw_utils_pair_names_t;

/* Both targets must be distinct regular-file names in the same directory.
 * The transaction directory name is derived from the first target name, so it
 * must also fit the shared journal name bound. */
static inline esp_err_t claw_utils_pair_validate_paths(const char *first_path,
                                                       const char *second_path,
                                                       claw_utils_pair_names_t *out_names)
{
    if (!first_path || !second_path || !first_path[0] || !second_path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *first_name = strrchr(first_path, '/');
    first_name = first_name ? first_name + 1 : first_path;
    const char *second_name = strrchr(second_path, '/');
    second_name = second_name ? second_name + 1 : second_path;
    if (!claw_utils_pair_name_valid(first_name) || !claw_utils_pair_name_valid(second_name) ||
        strcmp(first_name, second_name) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t first_parent = (size_t)(first_name - first_path);
    const size_t second_parent = (size_t)(second_name - second_path);
    if (first_parent != second_parent ||
        memcmp(first_path, second_path, first_parent) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* "<first_name>.claw-pair" must remain a legal directory entry. */
    if (strlen(first_name) + (sizeof(CLAW_UTILS_PAIR_TXN_DIR_SUFFIX) - 1) >
        CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (out_names) {
        out_names->first_name = first_name;
        out_names->second_name = second_name;
        out_names->first_name_len = strlen(first_name);
        out_names->second_name_len = strlen(second_name);
    }
    return ESP_OK;
}

static inline bool claw_utils_pair_journal_layout_valid(
    uint8_t phase, uint8_t flags,
    const char *first_name, const char *second_name,
    uint64_t old0_size, uint64_t old1_size)
{
    if (!first_name || !second_name ||
        !claw_utils_pair_phase_is_valid(phase) ||
        (flags & (uint8_t)~CLAW_UTILS_PAIR_FLAG_KNOWN_MASK) != 0 ||
        !claw_utils_pair_name_valid(first_name) ||
        !claw_utils_pair_name_valid(second_name) ||
        strcmp(first_name, second_name) == 0) {
        return false;
    }
    /* A target that did not exist has no prior size and no prior CRC. */
    if ((flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) == 0 && old0_size != 0) {
        return false;
    }
    if ((flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) == 0 && old1_size != 0) {
        return false;
    }
    return true;
}

/* Encode a current (v2) record, including the CRC of each prior file.  Callers
 * with no prior file pass zeroes for that member and clear its flag bit. */
static inline bool claw_utils_file_pair_journal_encode(
    uint8_t phase, uint8_t flags,
    const char *first_name, const char *second_name,
    uint64_t old0_size, uint32_t old0_crc,
    uint64_t new0_size, uint32_t new0_crc,
    uint64_t old1_size, uint32_t old1_crc,
    uint64_t new1_size, uint32_t new1_crc,
    uint8_t *out, size_t out_size)
{
    if (!out || out_size != (size_t)CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE ||
        !claw_utils_pair_journal_layout_valid(phase, flags, first_name, second_name,
                                              old0_size, old1_size)) {
        return false;
    }
    if (((flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) == 0 && old0_crc != 0) ||
        ((flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) == 0 && old1_crc != 0)) {
        return false;
    }
    const size_t first_len = strlen(first_name);
    const size_t second_len = strlen(second_name);

    memset(out, 0, out_size);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_MAGIC, CLAW_UTILS_PAIR_TXN_JOURNAL_MAGIC, 8);
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_VERSION,
                           (uint16_t)CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION);
    out[CLAW_UTILS_PAIR_JOURNAL_OFF_PHASE] = phase;
    out[CLAW_UTILS_PAIR_JOURNAL_OFF_FLAGS] = flags;
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_LEN, (uint16_t)first_len);
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_LEN, (uint16_t)second_len);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_SIZE, old0_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_SIZE, new0_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_SIZE, old1_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_SIZE, new1_size);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_CRC, new0_crc);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_CRC, new1_crc);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_CRC, old0_crc);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_CRC, old1_crc);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_NAME, first_name, first_len);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME, second_name, second_len);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_CRC,
                           claw_utils_pair_crc32(out, (size_t)CLAW_UTILS_PAIR_JOURNAL_OFF_CRC));
    return true;
}

/* Encode the legacy v1 layout.  Only host tests and migration fixtures need
 * this; the production helper always writes v2.  Recovery treats the produced
 * record conservatively because it has no prior-content CRC. */
static inline bool claw_utils_file_pair_journal_encode_v1(
    uint8_t phase, uint8_t flags,
    const char *first_name, const char *second_name,
    uint64_t old0_size, uint64_t new0_size, uint32_t new0_crc,
    uint64_t old1_size, uint64_t new1_size, uint32_t new1_crc,
    uint8_t *out, size_t out_size)
{
    if (!out || out_size != (size_t)CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE ||
        !claw_utils_pair_journal_layout_valid(phase, flags, first_name, second_name,
                                              old0_size, old1_size)) {
        return false;
    }
    const size_t first_len = strlen(first_name);
    const size_t second_len = strlen(second_name);

    memset(out, 0, out_size);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_MAGIC, CLAW_UTILS_PAIR_TXN_JOURNAL_MAGIC, 8);
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_VERSION,
                           (uint16_t)CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION_V1);
    out[CLAW_UTILS_PAIR_JOURNAL_OFF_PHASE] = phase;
    out[CLAW_UTILS_PAIR_JOURNAL_OFF_FLAGS] = flags;
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_LEN, (uint16_t)first_len);
    claw_utils_txn_put_u16(out + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_LEN, (uint16_t)second_len);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_SIZE, old0_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_SIZE, new0_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_SIZE, old1_size);
    claw_utils_txn_put_u64(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_SIZE, new1_size);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_CRC, new0_crc);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_CRC, new1_crc);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_NAME, first_name, first_len);
    memcpy(out + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME, second_name, second_len);
    claw_utils_txn_put_u32(out + CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC,
                           claw_utils_pair_crc32(out, (size_t)CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC));
    return true;
}

/* Decode a v1 or v2 record.  The exact record length must match the version:
 * a v1 journal padded or truncated to another size is corrupt, not a newer
 * record.  v1 output leaves old_crc[] zero and version == 1 so callers can
 * enforce the conservative policy. */
static inline bool claw_utils_file_pair_journal_decode(
    const uint8_t *buf, size_t len, claw_utils_file_pair_journal_t *out)
{
    if (!buf || !out) {
        return false;
    }
    if (memcmp(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_MAGIC,
               CLAW_UTILS_PAIR_TXN_JOURNAL_MAGIC, 8) != 0) {
        return false;
    }
    const uint16_t version =
        claw_utils_txn_get_u16(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_VERSION);
    size_t crc_offset;
    if (version == CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION &&
        len == (size_t)CLAW_UTILS_PAIR_JOURNAL_RECORD_SIZE) {
        crc_offset = (size_t)CLAW_UTILS_PAIR_JOURNAL_OFF_CRC;
    } else if (version == CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION_V1 &&
               len == (size_t)CLAW_UTILS_PAIR_JOURNAL_V1_RECORD_SIZE) {
        crc_offset = (size_t)CLAW_UTILS_PAIR_JOURNAL_OFF_V1_CRC;
    } else {
        return false;
    }

    const uint8_t phase = buf[CLAW_UTILS_PAIR_JOURNAL_OFF_PHASE];
    const uint8_t flags = buf[CLAW_UTILS_PAIR_JOURNAL_OFF_FLAGS];
    const uint16_t first_len = claw_utils_txn_get_u16(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_LEN);
    const uint16_t second_len = claw_utils_txn_get_u16(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_LEN);
    if (!claw_utils_pair_phase_is_valid(phase) ||
        (flags & (uint8_t)~CLAW_UTILS_PAIR_FLAG_KNOWN_MASK) != 0 ||
        first_len == 0 || first_len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX ||
        second_len == 0 || second_len > CLAW_UTILS_TXN_JOURNAL_NAME_MAX) {
        return false;
    }
    const uint32_t expected_crc = claw_utils_pair_crc32(buf, crc_offset);
    if (claw_utils_txn_get_u32(buf + crc_offset) != expected_crc) {
        return false;
    }

    const uint8_t *first = buf + CLAW_UTILS_PAIR_JOURNAL_OFF_FIRST_NAME;
    const uint8_t *second = buf + CLAW_UTILS_PAIR_JOURNAL_OFF_SECOND_NAME;
    if (memchr(first, '\0', first_len) != NULL || memchr(second, '\0', second_len) != NULL) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->version = (uint8_t)version;
    out->phase = phase;
    out->flags = flags;
    out->old_size[0] = claw_utils_txn_get_u64(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_SIZE);
    out->new_size[0] = claw_utils_txn_get_u64(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_SIZE);
    out->old_size[1] = claw_utils_txn_get_u64(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_SIZE);
    out->new_size[1] = claw_utils_txn_get_u64(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_SIZE);
    out->new_crc[0] = claw_utils_txn_get_u32(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW0_CRC);
    out->new_crc[1] = claw_utils_txn_get_u32(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_NEW1_CRC);
    if (version == CLAW_UTILS_PAIR_TXN_JOURNAL_VERSION) {
        out->old_crc[0] = claw_utils_txn_get_u32(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD0_CRC);
        out->old_crc[1] = claw_utils_txn_get_u32(buf + CLAW_UTILS_PAIR_JOURNAL_OFF_OLD1_CRC);
    }
    memcpy(out->first_name, first, first_len);
    out->first_name[first_len] = '\0';
    memcpy(out->second_name, second, second_len);
    out->second_name[second_len] = '\0';
    out->first_name_len = first_len;
    out->second_name_len = second_len;

    if (strcmp(out->first_name, out->second_name) == 0) {
        return false;
    }
    /* Reasonable record invariants: absent prior members cannot claim bytes. */
    if (((flags & CLAW_UTILS_PAIR_FLAG_FIRST_EXISTED) == 0 &&
         (out->old_size[0] != 0 || out->old_crc[0] != 0)) ||
        ((flags & CLAW_UTILS_PAIR_FLAG_SECOND_EXISTED) == 0 &&
         (out->old_size[1] != 0 || out->old_crc[1] != 0))) {
        return false;
    }
    return true;
}

#ifdef __cplusplus
}
#endif
