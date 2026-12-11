/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_memory_internal.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Grow geometrically, but never past limit + 1 bytes (content plus the
 * terminator). A single oversized append is rejected before any allocation so
 * a bad caller cannot force an allocation beyond the declared bound. */
static esp_err_t claw_memory_text_buffer_reserve(claw_memory_text_buffer_t *buffer,
                                                 size_t extra)
{
    size_t needed;
    size_t capacity;
    char *grown;

    if (!buffer) {
        return ESP_ERR_INVALID_ARG;
    }
    if (buffer->error != ESP_OK) {
        return buffer->error;
    }
    if (extra > buffer->limit - buffer->length) {
        buffer->error = ESP_ERR_INVALID_SIZE;
        return buffer->error;
    }

    needed = buffer->length + extra + 1;
    if (needed <= buffer->capacity) {
        return ESP_OK;
    }

    capacity = buffer->capacity ? buffer->capacity : 64;
    while (capacity < needed) {
        if (capacity > buffer->limit / 2) {
            capacity = buffer->limit + 1;
            break;
        }
        capacity *= 2;
    }
    if (capacity < needed) {
        capacity = needed;
    }

    grown = realloc(buffer->data, capacity);
    if (!grown) {
        buffer->error = ESP_ERR_NO_MEM;
        return buffer->error;
    }
    buffer->data = grown;
    buffer->capacity = capacity;
    return ESP_OK;
}

void claw_memory_text_buffer_init(claw_memory_text_buffer_t *buffer, size_t limit)
{
    if (!buffer) {
        return;
    }
    memset(buffer, 0, sizeof(*buffer));
    buffer->error = ESP_OK;
    /* The terminator is stored in addition to limit, so SIZE_MAX cannot be
     * represented and is rejected as a programming error. */
    buffer->limit = limit == SIZE_MAX ? SIZE_MAX - 1 : limit;
}

void claw_memory_text_buffer_reset(claw_memory_text_buffer_t *buffer)
{
    if (!buffer) {
        return;
    }
    buffer->length = 0;
    buffer->error = ESP_OK;
    if (buffer->data && buffer->capacity > 0) {
        buffer->data[0] = '\0';
    }
}

void claw_memory_text_buffer_free(claw_memory_text_buffer_t *buffer)
{
    if (!buffer) {
        return;
    }
    free(buffer->data);
    memset(buffer, 0, sizeof(*buffer));
}

esp_err_t claw_memory_text_buffer_append(claw_memory_text_buffer_t *buffer,
                                         const char *text,
                                         size_t length)
{
    esp_err_t err;

    if (!buffer || (!text && length != 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (buffer->error != ESP_OK) {
        return buffer->error;
    }
    if (length == 0) {
        return ESP_OK;
    }

    err = claw_memory_text_buffer_reserve(buffer, length);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return ESP_OK;
}

esp_err_t claw_memory_text_buffer_append_cstr(claw_memory_text_buffer_t *buffer,
                                              const char *text)
{
    if (!text) {
        return ESP_ERR_INVALID_ARG;
    }
    return claw_memory_text_buffer_append(buffer, text, strlen(text));
}

esp_err_t claw_memory_text_buffer_appendf(claw_memory_text_buffer_t *buffer,
                                          const char *format,
                                          ...)
{
    va_list args;
    va_list copy;
    esp_err_t err;
    int needed;
    int written;

    if (!buffer || !format) {
        return ESP_ERR_INVALID_ARG;
    }
    if (buffer->error != ESP_OK) {
        return buffer->error;
    }

    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        buffer->error = ESP_FAIL;
        va_end(args);
        return buffer->error;
    }

    err = claw_memory_text_buffer_reserve(buffer, (size_t)needed);
    if (err != ESP_OK) {
        va_end(args);
        return err;
    }

    written = vsnprintf(buffer->data + buffer->length,
                        buffer->capacity - buffer->length,
                        format,
                        args);
    va_end(args);
    if (written != needed) {
        buffer->error = ESP_FAIL;
        buffer->data[buffer->length] = '\0';
        return buffer->error;
    }
    buffer->length += (size_t)written;
    return ESP_OK;
}

char *claw_memory_text_buffer_take(claw_memory_text_buffer_t *buffer)
{
    char *data;

    if (!buffer) {
        return NULL;
    }
    if (buffer->error != ESP_OK) {
        return NULL;
    }
    if (!buffer->data) {
        data = calloc(1, 1);
        if (!data) {
            buffer->error = ESP_ERR_NO_MEM;
            return NULL;
        }
        buffer->data = data;
        buffer->capacity = 1;
    }

    data = buffer->data;
    memset(buffer, 0, sizeof(*buffer));
    buffer->error = ESP_OK;
    return data;
}
