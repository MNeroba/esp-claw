/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Transient, in-RAM protection for file bytes that an accepted consumer still
 * needs (STO-03). A pin binds a resolved absolute path to the exact size and
 * SHA-256 of its bytes at acceptance. Mutating a pinned path must conflict
 * instead of replacing the pinned bytes, and a consumer verifies the bytes it
 * read against the pin before using them.
 *
 * The registry is deliberately bounded and volatile: it is not a durable
 * ownership manifest, does not survive reboot, starts no task and creates no
 * DATA file. Callers must treat unknown or ambiguous state as a conflict: a
 * corrupt request description leaves its pins in place rather than dropping
 * them, and a full registry rejects the new acquisition explicitly.
 *
 * The number of pinned paths concurrently protected is bounded by
 * CLAW_UTILS_FILE_PIN_MAX_ENTRIES; acquisition beyond that fails with
 * ESP_ERR_NO_MEM instead of silently accepting unprotected bytes. */
#define CLAW_UTILS_FILE_PIN_MAX_ENTRIES 16U
#define CLAW_UTILS_FILE_PIN_PATH_MAX    256U
/* Refuse to hash or carry larger files. The registry guards attachment-sized
 * objects; an unbounded read would stall the accepting task. */
#define CLAW_UTILS_FILE_PIN_MAX_BYTES   (1024U * 1024U)

typedef struct {
    uint64_t size;
    uint8_t sha256[32];
} claw_utils_file_identity_t;

/**
 * @brief Pin the current bytes of path, or share an existing identical pin.
 *
 *         Reads and hashes the file before registering it, so the stored
 *         identity describes the bytes at acquisition time. A second caller of
 *         the same path increments the reference count only when the bytes are
 *         still identical.
 *
 * @param[in]  path          Resolved absolute regular-file path.
 * @param[out] out_identity  Optional copy of the pinned identity.
 *
 * @return
 *         - ESP_OK on success (new pin or identical existing pin)
 *         - ESP_ERR_INVALID_ARG for a NULL/relative/too-long path or a
 *           non-regular file
 *         - ESP_ERR_NOT_FOUND when the file is absent
 *         - ESP_ERR_INVALID_SIZE when the file exceeds the pin byte cap
 *         - ESP_ERR_INVALID_STATE when the same path is already pinned with
 *           different bytes, or the file changed while it was read
 *         - ESP_ERR_NO_MEM when the bounded registry is full or cannot hash
 *         - ESP_FAIL on a filesystem or digest failure
 */
esp_err_t claw_utils_file_pin_acquire(const char *path,
                                      claw_utils_file_identity_t *out_identity);

/**
 * @brief Verify an in-RAM read against the pin for path.
 *
 *         Returns ESP_OK when the path is not pinned (the caller is not a
 *         pinned consumer) or when size and SHA-256 match. No filesystem I/O
 *         is performed, so the consumed bytes are the verified bytes.
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE on mismatch,
 *         ESP_ERR_NO_MEM, or ESP_FAIL when the digest cannot be computed.
 */
esp_err_t claw_utils_file_pin_verify_bytes(const char *path, const void *bytes,
                                           size_t size);

/**
 * @brief Drop one reference for path. An unknown path is ignored.
 */
void claw_utils_file_pin_release(const char *path);

/**
 * @brief Decide whether a mutation of path must conflict with a pin.
 *
 * @param[in] path                Resolved absolute path about to be mutated.
 * @param[in] include_descendants Also conflict when a pinned path lies below
 *                                path (recursive directory deletion/rename).
 *
 * @return
 *         - ESP_OK when the mutation may proceed
 *         - ESP_ERR_INVALID_ARG for a NULL or non-absolute path
 *         - ESP_ERR_INVALID_STATE when path is pinned, contains a pin, or is
 *           too long for the registry to prove unpinned (fail closed)
 */
esp_err_t claw_utils_file_pin_check_mutation(const char *path,
                                             bool include_descendants);

/** Number of occupied registry entries (diagnostics and host tests). */
size_t claw_utils_file_pin_entry_count(void);

/** Sum of reference counts across entries (diagnostics and host tests). */
size_t claw_utils_file_pin_reference_count(void);

#ifdef __cplusplus
}
#endif
