/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_file_pin.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "mbedtls/sha256.h"

#define PIN_READ_CHUNK 4096U

typedef struct {
    bool used;
    uint16_t refs;
    char path[CLAW_UTILS_FILE_PIN_PATH_MAX];
    claw_utils_file_identity_t identity;
} pin_entry_t;

/* Bounded, volatile ownership table. The spinlock guards only short
 * bookkeeping: hashing and file I/O always happen before the lock is taken. */
static pin_entry_t s_pin_entries[CLAW_UTILS_FILE_PIN_MAX_ENTRIES];
static portMUX_TYPE s_pin_lock = portMUX_INITIALIZER_UNLOCKED;

static int pin_find_locked(const char *path)
{
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        if (s_pin_entries[i].used && strcmp(s_pin_entries[i].path, path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int pin_free_slot_locked(void)
{
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        if (!s_pin_entries[i].used) {
            return (int)i;
        }
    }
    return -1;
}

static bool pin_path_is_usable(const char *path)
{
    return path && path[0] == '/' && strlen(path) < CLAW_UTILS_FILE_PIN_PATH_MAX;
}

static esp_err_t pin_digest_buffer(const void *bytes, size_t size, uint8_t out[32])
{
    static const uint8_t empty = 0;
    const unsigned char *input = bytes ? (const unsigned char *)bytes : &empty;

    if (mbedtls_sha256(input, size, out, 0) != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Stream a regular file through SHA-256 without buffering it in RAM. */
static esp_err_t pin_digest_file(FILE *file, claw_utils_file_identity_t *identity)
{
    unsigned char *buffer = malloc(PIN_READ_CHUNK);
    mbedtls_sha256_context ctx;
    uint64_t total = 0;
    esp_err_t err = ESP_OK;

    if (!buffer) {
        return ESP_ERR_NO_MEM;
    }
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts(&ctx, 0) != 0) {
        err = ESP_FAIL;
    }
    while (err == ESP_OK) {
        size_t count = fread(buffer, 1, PIN_READ_CHUNK, file);

        if (count > 0) {
            if (total > CLAW_UTILS_FILE_PIN_MAX_BYTES - count) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            total += count;
            if (mbedtls_sha256_update(&ctx, buffer, count) != 0) {
                err = ESP_FAIL;
                break;
            }
        }
        if (count < PIN_READ_CHUNK) {
            if (ferror(file)) {
                err = ESP_FAIL;
            }
            break;
        }
    }
    if (err == ESP_OK && mbedtls_sha256_finish(&ctx, identity->sha256) != 0) {
        err = ESP_FAIL;
    }
    mbedtls_sha256_free(&ctx);
    free(buffer);
    identity->size = total;
    return err;
}

esp_err_t claw_utils_file_pin_acquire(const char *path,
                                      claw_utils_file_identity_t *out_identity)
{
    claw_utils_file_identity_t identity = {0};
    struct stat before = {0};
    struct stat after = {0};
    FILE *file = NULL;
    esp_err_t err;

    if (!pin_path_is_usable(path)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Reject a full registry before paying for the file read. The check is
     * repeated when the entry is inserted because another task may win the
     * last slot meanwhile. */
    portENTER_CRITICAL(&s_pin_lock);
    bool has_capacity = pin_find_locked(path) >= 0 || pin_free_slot_locked() >= 0;
    portEXIT_CRITICAL(&s_pin_lock);
    if (!has_capacity) {
        return ESP_ERR_NO_MEM;
    }

    if (stat(path, &before) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(before.st_mode) || before.st_size < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((uint64_t)before.st_size > CLAW_UTILS_FILE_PIN_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }

    file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    err = pin_digest_file(file, &identity);
    if (fclose(file) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        return err;
    }

    /* A size change during the read means the pinned digest may describe a
     * torn view; refuse it instead of registering ambiguous bytes. */
    if (stat(path, &after) != 0 || !S_ISREG(after.st_mode) || after.st_size < 0 ||
            (uint64_t)after.st_size != identity.size) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_pin_lock);
    int index = pin_find_locked(path);
    if (index >= 0) {
        pin_entry_t *entry = &s_pin_entries[index];

        if (entry->identity.size != identity.size ||
                memcmp(entry->identity.sha256, identity.sha256,
                       sizeof(identity.sha256)) != 0) {
            err = ESP_ERR_INVALID_STATE;
        } else if (entry->refs == UINT16_MAX) {
            err = ESP_ERR_NO_MEM;
        } else {
            entry->refs++;
        }
    } else {
        index = pin_free_slot_locked();
        if (index < 0) {
            err = ESP_ERR_NO_MEM;
        } else {
            pin_entry_t *entry = &s_pin_entries[index];

            memset(entry, 0, sizeof(*entry));
            memcpy(entry->path, path, strlen(path) + 1);
            entry->identity = identity;
            entry->refs = 1;
            entry->used = true;
        }
    }
    portEXIT_CRITICAL(&s_pin_lock);

    if (err == ESP_OK && out_identity) {
        *out_identity = identity;
    }
    return err;
}

esp_err_t claw_utils_file_pin_verify_bytes(const char *path, const void *bytes,
                                           size_t size)
{
    claw_utils_file_identity_t expected = {0};
    uint8_t digest[32];
    bool pinned = false;
    esp_err_t err;

    if (!pin_path_is_usable(path) || (!bytes && size > 0)) {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&s_pin_lock);
    int index = pin_find_locked(path);
    if (index >= 0) {
        expected = s_pin_entries[index].identity;
        pinned = true;
    }
    portEXIT_CRITICAL(&s_pin_lock);

    /* Non-pinned consumers (Lua/Telegram/legacy paths) keep their existing
     * read behavior; only an accepted pinned reference is verified. */
    if (!pinned) {
        return ESP_OK;
    }
    if ((uint64_t)size != expected.size) {
        return ESP_ERR_INVALID_STATE;
    }
    err = pin_digest_buffer(bytes, size, digest);
    if (err != ESP_OK) {
        return err;
    }
    return memcmp(digest, expected.sha256, sizeof(digest)) == 0
           ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void claw_utils_file_pin_release(const char *path)
{
    if (!pin_path_is_usable(path)) {
        return;
    }

    portENTER_CRITICAL(&s_pin_lock);
    int index = pin_find_locked(path);
    if (index >= 0) {
        pin_entry_t *entry = &s_pin_entries[index];

        if (entry->refs > 1) {
            entry->refs--;
        } else {
            memset(entry, 0, sizeof(*entry));
        }
    }
    portEXIT_CRITICAL(&s_pin_lock);
}

esp_err_t claw_utils_file_pin_check_mutation(const char *path,
                                             bool include_descendants)
{
    bool conflict = false;

    if (!path || path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }
    size_t length = strlen(path);
    /* A path the registry cannot represent cannot be proven unpinned, so the
     * mutation stays blocked instead of silently bypassing the guard. */
    if (length >= CLAW_UTILS_FILE_PIN_PATH_MAX) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_pin_lock);
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        const pin_entry_t *entry = &s_pin_entries[i];

        if (!entry->used) {
            continue;
        }
        if (strcmp(entry->path, path) == 0) {
            conflict = true;
            break;
        }
        /* Root itself contains every absolute pin. Otherwise require a
         * component boundary so "/a/b" does not match "/a/bc". */
        if (include_descendants &&
                (length == 1 || (strncmp(entry->path, path, length) == 0 &&
                                 entry->path[length] == '/'))) {
            conflict = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_pin_lock);
    return conflict ? ESP_ERR_INVALID_STATE : ESP_OK;
}

size_t claw_utils_file_pin_entry_count(void)
{
    size_t count = 0;

    portENTER_CRITICAL(&s_pin_lock);
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        if (s_pin_entries[i].used) {
            count++;
        }
    }
    portEXIT_CRITICAL(&s_pin_lock);
    return count;
}

size_t claw_utils_file_pin_reference_count(void)
{
    size_t count = 0;

    portENTER_CRITICAL(&s_pin_lock);
    for (size_t i = 0; i < CLAW_UTILS_FILE_PIN_MAX_ENTRIES; i++) {
        if (s_pin_entries[i].used) {
            count += s_pin_entries[i].refs;
        }
    }
    portEXIT_CRITICAL(&s_pin_lock);
    return count;
}
