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

/** Number of horizontal stripes in the generated diagnostic image. */
#define HTTP_SERVER_LLM_TEST_STRIPE_COUNT 3

typedef struct {
    uint8_t red;
    uint8_t green;
    uint8_t blue;
} http_server_llm_test_color_t;

/**
 * @brief Build a small PNG with randomly chosen, distinct, high-contrast stripes.
 *
 * The image is generated in RAM (palette PNG, zlib stored blocks, no external
 * dependency). The chosen colors are returned so the caller can compare them
 * with the model answer.
 *
 * @param[out] out_png        Allocated PNG bytes; caller frees with free().
 * @param[out] out_png_size   PNG size in bytes.
 * @param[out] out_colors     Stripe colors from top to bottom.
 * @return ESP_OK, ESP_ERR_INVALID_ARG or ESP_ERR_NO_MEM.
 */
esp_err_t http_server_llm_test_image_build(uint8_t **out_png,
                                           size_t *out_png_size,
                                           http_server_llm_test_color_t
                                           out_colors[HTTP_SERVER_LLM_TEST_STRIPE_COUNT]);

/**
 * @brief Check whether an answer lists exactly the expected colors, in order.
 *
 * Accepts an optional lowercase/uppercase `#RRGGBB` notation with optional
 * whitespace around the `#` and separators between values. Requires exactly
 * three colors so prose that repeats the values does not pass.
 */
bool http_server_llm_test_image_answer_matches(const char *answer,
                                               const http_server_llm_test_color_t
                                               expected[HTTP_SERVER_LLM_TEST_STRIPE_COUNT]);
