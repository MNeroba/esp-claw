/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdio.h>
#include <string.h>

#include "claw_utils_time.h"
#include "claw_web_image_path.h"
#include "esp_log.h"

static const char *TAG = "http_attachments";

/* Temporary Web Chat uploads that never became history references are retained
 * for a day, then collected only after positive identity verification. */
#define ATTACHMENT_MANIFEST_TTL_SECONDS       (24U * 60U * 60U)
#define ATTACHMENT_MANIFEST_STARTUP_DELETE_LIMIT 2U

static esp_err_t attachment_manifest_save_logged(const char *operation)
{
    esp_err_t err = claw_attachment_manifest_save(
        http_server_ctx()->attachment_manifest);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot persist attachment manifest after %s: %s",
                 operation, esp_err_to_name(err));
    }
    return err;
}

esp_err_t http_server_attachment_manifest_start(void)
{
    http_server_ctx_t *ctx = http_server_ctx();
    claw_attachment_manifest_config_t config = {
        .data_root = ctx->storage_base_path,
    };
    claw_attachment_manifest_reconcile_report_t reconcile;
    claw_attachment_manifest_cleanup_report_t cleanup;
    int64_t now_ms;
    esp_err_t err;

    if (ctx->attachment_manifest) return ESP_OK;
    err = claw_attachment_manifest_create(&config, &ctx->attachment_manifest);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Durable attachment ownership unavailable: %s",
                 esp_err_to_name(err));
        return err;
    }
    err = claw_attachment_manifest_load(ctx->attachment_manifest);
    if (err != ESP_OK) {
        /* A corrupt/partial manifest was moved aside or the handle is
         * read-only; unrelated HTTP features must still start. New attachment
         * acceptance will fail closed if the manifest cannot be saved. */
        ESP_LOGW(TAG, "Attachment manifest load needs attention: %s",
                 esp_err_to_name(err));
    }

    memset(&reconcile, 0, sizeof(reconcile));
    if (claw_attachment_manifest_reconcile(ctx->attachment_manifest,
                                           &reconcile) == ESP_OK) {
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
    {
        size_t promoted = 0;
        size_t total = claw_attachment_manifest_count(ctx->attachment_manifest);
        int64_t now = claw_utils_time_now_ms();

        for (size_t i = 0; i < total; i++) {
            const claw_attachment_manifest_record_t *record =
                claw_attachment_manifest_get(ctx->attachment_manifest, i);

            if (!record || !record->temporary || !record->referenced ||
                    strcmp(record->owner,
                           CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM) != 0) {
                continue;
            }
            if (claw_attachment_manifest_mark_accepted(
                    ctx->attachment_manifest, record->path, now) == ESP_OK) {
                promoted++;
            }
        }
        if (promoted > 0) {
            ESP_LOGI(TAG, "Promoted %u interrupted temporary records to accepted",
                     (unsigned)promoted);
            if (claw_attachment_manifest_save(ctx->attachment_manifest) != ESP_OK) {
                ESP_LOGW(TAG, "Cannot persist startup acceptance promotion");
            }
        }
    }

    /* Startup is the existing maintenance point: no writer task is created.
     * Preview the bounded batch, then perform at most the same small number of
     * deletions while the HTTP server has not started yet. */
    now_ms = claw_utils_time_now_ms();
    memset(&cleanup, 0, sizeof(cleanup));
    if (claw_attachment_manifest_cleanup(
            ctx->attachment_manifest, now_ms, ATTACHMENT_MANIFEST_TTL_SECONDS,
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
        err = claw_attachment_manifest_cleanup(
            ctx->attachment_manifest, now_ms, ATTACHMENT_MANIFEST_TTL_SECONDS,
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
    http_server_ctx_t *ctx = http_server_ctx();

    if (!ctx->attachment_manifest) return;
    claw_attachment_manifest_delete(ctx->attachment_manifest);
    ctx->attachment_manifest = NULL;
}

http_attachment_read_t http_server_attachment_verify_read(const char *relative_path)
{
    claw_attachment_manifest_handle_t manifest =
        http_server_ctx()->attachment_manifest;
    claw_attachment_manifest_status_t status;

    if (!manifest || !relative_path) return HTTP_ATTACHMENT_READ_NOT_TRACKED;
    if (claw_attachment_manifest_verify_path(manifest, relative_path, &status,
                                             NULL) != ESP_OK) {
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
    claw_attachment_manifest_handle_t manifest =
        http_server_ctx()->attachment_manifest;
    int64_t now_ms = claw_utils_time_now_ms();
    esp_err_t failure = ESP_OK;

    if (!manifest) return ESP_ERR_INVALID_STATE;
    if (!paths || !identities || count == 0 ||
            count > CLAW_WEB_IMAGE_MAX_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        claw_attachment_manifest_record_t record = {0};
        esp_err_t err;

        if (!paths[i] || !claw_web_image_relative_path_valid(paths[i])) {
            failure = ESP_ERR_INVALID_ARG;
            goto rollback;
        }
        snprintf(record.path, sizeof(record.path), "%s", paths[i]);
        record.size = identities[i].size;
        memcpy(record.sha256, identities[i].sha256, sizeof(record.sha256));
        snprintf(record.owner, sizeof(record.owner), "%s",
                 CLAW_ATTACHMENT_MANIFEST_OWNER_WEBIM);
        snprintf(record.owner_ref, sizeof(record.owner_ref), "%s",
                 session ? session : "");
        snprintf(record.message_ref, sizeof(record.message_ref), "%s",
                 message_id ? message_id : "");
        record.created_at_ms = now_ms;
        record.last_seen_ms = now_ms;
        record.temporary = true;
        record.referenced = true;
        err = claw_attachment_manifest_add(manifest, &record);
        if (err != ESP_OK) {
            failure = err;
            goto rollback;
        }
    }
    failure = claw_attachment_manifest_save(manifest);
    if (failure != ESP_OK) goto rollback;
    return ESP_OK;

rollback:
    /* Never leave a partially added batch in RAM when its publication or a
     * later record failed. The on-disk manifest is unchanged until save. */
    (void)claw_attachment_manifest_reload(manifest);
    return failure;
}

void http_server_attachment_track_accepted(const char *const *paths, size_t count)
{
    claw_attachment_manifest_handle_t manifest =
        http_server_ctx()->attachment_manifest;
    int64_t now_ms = claw_utils_time_now_ms();

    if (!manifest || !paths || count == 0) return;
    for (size_t i = 0; i < count; i++) {
        if (!paths[i]) continue;
        if (claw_attachment_manifest_mark_accepted(manifest, paths[i], now_ms) !=
                ESP_OK) {
            ESP_LOGW(TAG, "Accepted attachment is not in the manifest: %s",
                     paths[i]);
        }
    }
    (void)attachment_manifest_save_logged("queue acceptance");
}

void http_server_attachment_track_unreferenced(const char *const *paths,
                                               size_t count)
{
    claw_attachment_manifest_handle_t manifest =
        http_server_ctx()->attachment_manifest;
    int64_t now_ms = claw_utils_time_now_ms();

    if (!manifest || !paths || count == 0) return;
    for (size_t i = 0; i < count; i++) {
        if (!paths[i]) continue;
        (void)claw_attachment_manifest_mark_unreferenced(manifest, paths[i],
                                                         now_ms);
    }
    (void)attachment_manifest_save_logged("failed queue");
}

void http_server_attachment_forget_session(const char *session)
{
    claw_attachment_manifest_handle_t manifest =
        http_server_ctx()->attachment_manifest;
    size_t before;

    if (!manifest || !session || !session[0]) return;
    before = claw_attachment_manifest_count(manifest);
    if (claw_attachment_manifest_remove_owner_ref(manifest, session) != ESP_OK) {
        return;
    }
    if (claw_attachment_manifest_count(manifest) != before) {
        (void)attachment_manifest_save_logged("session deletion");
    }
}

size_t http_server_attachment_record_count(void)
{
    return claw_attachment_manifest_count(
        http_server_ctx()->attachment_manifest);
}
