/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdio.h>
#include <string.h>

#include "claw_utils_attachment_store.h"
#include "claw_utils_time.h"
#include "claw_web_image_path.h"
#include "esp_log.h"

static const char *TAG = "http_attachments";

/* Temporary Web Chat uploads that never became history references are retained
 * for a day, then collected only after positive identity verification. */
#define ATTACHMENT_MANIFEST_TTL_SECONDS       (24U * 60U * 60U)
#define ATTACHMENT_MANIFEST_STARTUP_DELETE_LIMIT 2U

static void attachment_manifest_log_save_error(const char *operation,
                                               esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot persist attachment manifest after %s: %s",
                 operation, esp_err_to_name(err));
    }
}

esp_err_t http_server_attachment_manifest_start(void)
{
    http_server_ctx_t *ctx = http_server_ctx();
    claw_attachment_manifest_reconcile_report_t reconcile;
    claw_attachment_manifest_cleanup_report_t cleanup;
    int64_t now_ms;
    size_t promoted = 0;
    esp_err_t err;

    err = claw_attachment_store_open(ctx->storage_base_path);
    if (err != ESP_OK && !claw_attachment_store_is_open()) {
        ESP_LOGW(TAG, "Durable attachment ownership unavailable: %s",
                 esp_err_to_name(err));
        return err;
    }
    if (err != ESP_OK) {
        /* A corrupt/partial manifest was moved aside or the handle is
         * read-only; unrelated HTTP features must still start. New attachment
         * acceptance will fail closed if the manifest cannot be saved. */
        ESP_LOGW(TAG, "Attachment manifest load needs attention: %s",
                 esp_err_to_name(err));
    }

    memset(&reconcile, 0, sizeof(reconcile));
    if (claw_attachment_store_reconcile(&reconcile) == ESP_OK) {
        ESP_LOGI(TAG,
                 "Attachment manifest: found=%u available=%u missing=%u changed=%u owner_unknown=%u invalid=%u",
                 (unsigned)reconcile.found, (unsigned)reconcile.available,
                 (unsigned)reconcile.missing, (unsigned)reconcile.changed,
                 (unsigned)reconcile.owner_unknown, (unsigned)reconcile.invalid);
    }

    /* A queued-acceptance promotion may have been interrupted after its
     * temporary/referenced record was published. The in-RAM queue is gone, so
     * promote only positively owned records to accepted (file retained) rather
     * than leaving eternal TTL-ineligible temporaries. Unknown owners stay
     * exactly as loaded. */
    now_ms = claw_utils_time_now_ms();
    err = claw_attachment_store_promote_interrupted_webim(now_ms, &promoted);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot persist startup acceptance promotion: %s",
                 esp_err_to_name(err));
    } else if (promoted > 0) {
        ESP_LOGI(TAG, "Promoted %u interrupted temporary records to accepted",
                 (unsigned)promoted);
    }

    /* Startup is the existing maintenance point: no writer task is created.
     * Preview the bounded batch, then perform at most the same small number of
     * deletions while the HTTP server has not started yet. */
    memset(&cleanup, 0, sizeof(cleanup));
    if (claw_attachment_store_cleanup(
            now_ms, ATTACHMENT_MANIFEST_TTL_SECONDS,
            ATTACHMENT_MANIFEST_STARTUP_DELETE_LIMIT, true, &cleanup) == ESP_OK &&
            (cleanup.eligible || cleanup.retained_unknown_owner ||
             cleanup.retained_referenced || cleanup.retained_unverified)) {
        ESP_LOGI(TAG,
                 "Attachment cleanup preview: eligible=%u referenced=%u unknown_owner=%u unverified=%u limited=%d",
                 (unsigned)cleanup.eligible, (unsigned)cleanup.retained_referenced,
                 (unsigned)cleanup.retained_unknown_owner,
                 (unsigned)cleanup.retained_unverified, cleanup.limited ? 1 : 0);
    }
    if (cleanup.eligible > 0) {
        memset(&cleanup, 0, sizeof(cleanup));
        err = claw_attachment_store_cleanup(
            now_ms, ATTACHMENT_MANIFEST_TTL_SECONDS,
            ATTACHMENT_MANIFEST_STARTUP_DELETE_LIMIT, false, &cleanup);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Attachment cleanup failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Attachment cleanup removed=%u retained_unverified=%u limited=%d",
                     (unsigned)cleanup.deleted,
                     (unsigned)cleanup.retained_unverified,
                     cleanup.limited ? 1 : 0);
        }
    }
    return ESP_OK;
}

void http_server_attachment_manifest_stop(void)
{
    claw_attachment_store_close();
}

http_attachment_read_t http_server_attachment_verify_read(const char *relative_path)
{
    claw_attachment_manifest_status_t status;

    if (!relative_path) return HTTP_ATTACHMENT_READ_NOT_TRACKED;
    if (claw_attachment_store_verify_relative(relative_path, &status) != ESP_OK) {
        return HTTP_ATTACHMENT_READ_INVALID;
    }
    switch (status) {
    case CLAW_ATTACHMENT_MANIFEST_OK:
        return HTTP_ATTACHMENT_READ_OK;
    case CLAW_ATTACHMENT_MANIFEST_NOT_TRACKED:
        return HTTP_ATTACHMENT_READ_NOT_TRACKED;
    case CLAW_ATTACHMENT_MANIFEST_MISSING:
        return HTTP_ATTACHMENT_READ_MISSING;
    case CLAW_ATTACHMENT_MANIFEST_CHANGED:
        return HTTP_ATTACHMENT_READ_CHANGED;
    case CLAW_ATTACHMENT_MANIFEST_INVALID:
    default:
        return HTTP_ATTACHMENT_READ_INVALID;
    }
}

esp_err_t http_server_attachment_track_temporary(
    const char *session, const char *message_id, const char *const *paths,
    const claw_utils_file_identity_t *identities, size_t count)
{
    int64_t now_ms = claw_utils_time_now_ms();
    esp_err_t err;

    if (!paths || !identities || count == 0 ||
            count > CLAW_WEB_IMAGE_MAX_COUNT ||
            count > CLAW_ATTACHMENT_STORE_MAX_BATCH) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        if (!paths[i] || !claw_web_image_relative_path_valid(paths[i])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    err = claw_attachment_store_track_relative_batch(
        paths, identities, count, CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM,
        session, message_id, true, true, now_ms);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot record Web Chat attachment ownership: %s",
                 esp_err_to_name(err));
    }
    return err;
}

void http_server_attachment_track_accepted(const char *const *paths, size_t count)
{
    esp_err_t err;

    if (!paths || count == 0) return;
    err = claw_attachment_store_mark_accepted_relative_batch(
        paths, count, claw_utils_time_now_ms());
    attachment_manifest_log_save_error("queue acceptance", err);
}

void http_server_attachment_track_unreferenced(const char *const *paths,
                                               size_t count)
{
    esp_err_t err;

    if (!paths || count == 0) return;
    err = claw_attachment_store_mark_unreferenced_relative_batch(
        paths, count, claw_utils_time_now_ms());
    attachment_manifest_log_save_error("failed queue", err);
}

void http_server_attachment_forget_session(const char *session)
{
    esp_err_t err;

    if (!session || !session[0]) return;
    err = claw_attachment_store_forget_owner_ref(session);
    attachment_manifest_log_save_error("session deletion", err);
}

size_t http_server_attachment_record_count(void)
{
    return claw_attachment_store_count();
}
