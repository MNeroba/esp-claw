/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_fs.h"
#include "claw_utils_file.h"

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>

#include "ramfs.h"
#include "wear_levelling.h"
#include "esp_vfs_fat.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_board_manager_includes.h"

#define APP_FS_REPAIR_FREE_THRESHOLD (256 * 1024)
#define APP_FS_REPAIR_BACKUP_DIR     "/ramfs/backup"

#define APP_FS_SYSTEM_PARTITION_LABEL   "system"
#define APP_FS_STORAGE_PARTITION_LABEL  "storage"
#define APP_FS_SDCARD_DEVICE_NAME       "fs_sdcard"

#define APP_FS_RAMFS_MAX_FILES          (64)
#define APP_FS_RAMFS_MAX_BYTES          (512 * 1024)

static const char *TAG = "app_fs";

static const char *const s_system_base_path = "/system";
static const char *const s_flash_storage_base_path = "/fatfs";
static const char *const s_ramfs_base_path = "/ramfs";
static const char *const s_recovery_dir_name = ".recovery";

static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;

// Active mount point of the writable storage: the flash fatfs partition by
// default, or the SD card's own mount point (taken from the device handle)
// when an SD card is in use. Exposed through app_fs_storage_base_path().
static char s_storage_base_path[32] = "/fatfs";

// Dot-prefixed by convention so cap_files list_dir hides the seed tree from the LLM.
static esp_err_t build_recovery_path(char *path, size_t path_size)
{
    int len = snprintf(path, path_size, "%s/%s", s_system_base_path, s_recovery_dir_name);
    ESP_RETURN_ON_FALSE(len > 0 && len < (int)path_size, ESP_ERR_INVALID_SIZE, TAG, "Recovery path too long");
    return ESP_OK;
}

static void log_fatfs_info(const char *base_path)
{
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    esp_err_t err = esp_vfs_fat_info(base_path, &total, &free_bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to query FATFS info for %s: %s", base_path, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "FATFS at %s total=%u used=%u",
                 base_path,
                 (unsigned int)total,
                 (unsigned int)(total - free_bytes));
    }
}

/* Resolve transactions left behind by an interrupted publication. The helper
 * validates the ownership journal and only touches directories that prove
 * they belong to this target; ambiguous/foreign directories are retained.
 * Run before seeding so an interrupted seed publication is settled first. */
static void reconcile_staged_transactions(void)
{
    claw_utils_file_txn_scan_report_t report;
    esp_err_t err = claw_utils_file_txn_scan(s_storage_base_path, &report);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Staged transaction scan failed: %s", esp_err_to_name(err));
        return;
    }
    if (report.transactions_found == 0 && report.errors == 0 && !report.truncated) {
        return;
    }
    ESP_LOGW(TAG,
             "Staged transactions: found=%u restored=%u cleaned=%u retained=%u errors=%u truncated=%d",
             (unsigned int)report.transactions_found,
             (unsigned int)report.restored,
             (unsigned int)report.cleaned,
             (unsigned int)report.retained,
             (unsigned int)report.errors,
             report.truncated ? 1 : 0);
}

#define APP_FS_RECOVERY_PATH_MAX 256
#define APP_FS_RECOVERY_BUFFER_SIZE 512
#define APP_FS_RECOVERY_DEPTH_MAX 8

typedef struct {
    char src[APP_FS_RECOVERY_PATH_MAX];
    char dst[APP_FS_RECOVERY_PATH_MAX];
    unsigned char buffer[APP_FS_RECOVERY_BUFFER_SIZE];
} app_fs_recovery_t;

/* The seed is on read-only SYSTEM. Never expose a partial file in DATA. */
static esp_err_t copy_missing_seed(app_fs_recovery_t *ctx)
{
    FILE *src = fopen(ctx->src, "rb");
    if (!src) return ESP_FAIL;
    claw_utils_file_txn_t txn = NULL;
    esp_err_t err = ESP_FAIL;
    struct stat st;
    if (fstat(fileno(src), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) goto done;
    const uintmax_t expected = (uintmax_t)st.st_size;
    uintmax_t copied = 0;

    err = claw_utils_file_txn_begin_new(ctx->dst, &txn);
    if (err != ESP_OK) goto done;
    for (;;) {
        size_t n = fread(ctx->buffer, 1, sizeof(ctx->buffer), src);
        if (ferror(src) || n > expected - copied || (!n && !feof(src))) {
            err = ESP_FAIL;
            break;
        }
        err = claw_utils_file_txn_write(txn, ctx->buffer, n);
        if (err != ESP_OK) break;
        copied += n;
        if (feof(src)) break;
    }
    if (err == ESP_OK && (copied != expected || fstat(fileno(src), &st) != 0 ||
            !S_ISREG(st.st_mode) || st.st_size < 0 || (uintmax_t)st.st_size != expected)) {
        err = ESP_FAIL;
    }

done:
    if (fclose(src) != 0 && err == ESP_OK) err = ESP_FAIL;
    if (err == ESP_OK) return claw_utils_file_txn_commit(txn);
    claw_utils_file_txn_abort(txn);
    return err;
}

static esp_err_t recover_seed_tree(app_fs_recovery_t *ctx, unsigned depth);

static esp_err_t recover_seed_entry(app_fs_recovery_t *ctx, unsigned depth)
{
    struct stat st;
    if (stat(ctx->src, &st) != 0) return ESP_FAIL;
    const bool is_dir = S_ISDIR(st.st_mode);
    if (!is_dir && !S_ISREG(st.st_mode)) return ESP_FAIL;

    const bool exists = stat(ctx->dst, &st) == 0;
    if (!exists && errno != ENOENT) return ESP_FAIL;
    if (exists && (is_dir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))) {
        /* An existing name of a different type is a conflict, not a seed. */
        return ESP_ERR_INVALID_STATE;
    }
    if (is_dir) {
        if (depth >= APP_FS_RECOVERY_DEPTH_MAX) return ESP_ERR_INVALID_SIZE;
        if (!exists && mkdir(ctx->dst, 0777) != 0) {
            if (errno != EEXIST || stat(ctx->dst, &st) != 0 || !S_ISDIR(st.st_mode)) return ESP_FAIL;
        }
        return recover_seed_tree(ctx, depth + 1);
    }
    if (exists) return ESP_OK;  /* Preserve all existing regular files. */
    esp_err_t err = copy_missing_seed(ctx);
    if (err == ESP_OK) ESP_LOGW(TAG, "recovered %s -> %s", ctx->src, ctx->dst);
    return err;
}

static esp_err_t recover_seed_tree(app_fs_recovery_t *ctx, unsigned depth)
{
    DIR *dir = opendir(ctx->src);
    if (!dir) {
        /* The top-level seed directory is optional, but I/O and nested
         * traversal errors must not be reported as a successful recovery. */
        if (depth == 0 && errno == ENOENT) return ESP_OK;
        ESP_LOGW(TAG, "recovery source unavailable: %s (%s)", ctx->src, strerror(errno));
        return ESP_FAIL;
    }
    const size_t src_len = strlen(ctx->src);
    const size_t dst_len = strlen(ctx->dst);
    esp_err_t result = ESP_OK;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno != 0) {
                ESP_LOGW(TAG, "recovery enumeration failed: %s (%s)", ctx->src, strerror(errno));
                if (result == ESP_OK) result = ESP_FAIL;
            }
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        const int sn = snprintf(ctx->src + src_len, sizeof(ctx->src) - src_len, "/%s", entry->d_name);
        const int dn = snprintf(ctx->dst + dst_len, sizeof(ctx->dst) - dst_len, "/%s", entry->d_name);
        esp_err_t err;
        if (sn < 0 || dn < 0 || (size_t)sn >= sizeof(ctx->src) - src_len ||
                (size_t)dn >= sizeof(ctx->dst) - dst_len) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            err = recover_seed_entry(ctx, depth);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "seed recovery incomplete: %s (%s)", ctx->dst, esp_err_to_name(err));
            if (result == ESP_OK) result = err;
        }
        ctx->src[src_len] = '\0';
        ctx->dst[dst_len] = '\0';
    }
    if (closedir(dir) != 0 && result == ESP_OK) result = ESP_FAIL;
    return result;
}

/* Restore missing SYSTEM seeds into the active DATA mount. Use one heap
 * workspace for the bounded traversal; never adopt a retained transaction. */
static esp_err_t recover_missing_files(const char *src_dir, const char *dst_dir)
{
    if (!src_dir || !dst_dir || !src_dir[0] || !dst_dir[0]) return ESP_ERR_INVALID_ARG;
    const size_t src_len = strlen(src_dir), dst_len = strlen(dst_dir);
    if (src_len >= APP_FS_RECOVERY_PATH_MAX || dst_len >= APP_FS_RECOVERY_PATH_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    app_fs_recovery_t *ctx = malloc(sizeof(*ctx));
    if (!ctx) return ESP_ERR_NO_MEM;
    memcpy(ctx->src, src_dir, src_len + 1);
    memcpy(ctx->dst, dst_dir, dst_len + 1);
    esp_err_t result = recover_seed_tree(ctx, 0);
    free(ctx);
    return result;
}

#if defined(CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT)
// Return the mount point of the SD card that the board manager mounted, or NULL
// when there is no usable SD card. The mount point is taken from the device
// handle (board_devices.yaml decides where the card lives) rather than assumed.
// Hot-plug is out of scope, so the handle is sampled once at boot.
static const char *storage_sdcard_mount_point(void)
{
    dev_fs_fat_handle_t *handle = NULL;
    esp_err_t err = esp_board_device_get_handle(APP_FS_SDCARD_DEVICE_NAME, (void **)&handle);
    if (err != ESP_OK || handle == NULL) {
        ESP_LOGI(TAG, "No SD card device, using flash fatfs");
        return NULL;
    }

    if (!handle->mount_point || !handle->mount_point[0] || handle->card == NULL) {
        ESP_LOGW(TAG, "SD card device present but not mounted, using flash fatfs");
        return NULL;
    }

    return handle->mount_point;
}
#endif  /* CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT */

static esp_err_t app_fs_init_system(void)
{
    esp_vfs_fat_mount_config_t mount_config = {
        .max_files = 8,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
    };

    esp_err_t err = esp_vfs_fat_spiflash_mount_ro(s_system_base_path,
                                                  APP_FS_SYSTEM_PARTITION_LABEL,
                                                  &mount_config);
    ESP_RETURN_ON_ERROR(err, TAG, "Failed to mount system FATFS: %s", esp_err_to_name(err));

    log_fatfs_info(s_system_base_path);
    return ESP_OK;
}

static esp_err_t app_fs_init_storage(void)
{
    char recovery_path[64];
    ESP_RETURN_ON_ERROR(build_recovery_path(recovery_path, sizeof(recovery_path)), TAG, "Failed to build recovery path");

#if defined(CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT)
    // 1. Prefer an SD card that the board manager already mounted. The active
    //    storage path becomes the card's own mount point (from the handle), so
    //    the rest of the app follows it via app_fs_storage_base_path(). The
    //    flash fatfs partition is left unmounted in this case. Only available
    //    when the board manager was built with fs_fat (SD card) support.
    const char *sd_mount = storage_sdcard_mount_point();
    if (sd_mount) {
        strlcpy(s_storage_base_path, sd_mount, sizeof(s_storage_base_path));
        ESP_LOGI(TAG, "Using SD card at '%s' as fatfs storage", s_storage_base_path);
        reconcile_staged_transactions();
        esp_err_t rec = recover_missing_files(recovery_path, s_storage_base_path);
        if (rec != ESP_OK) {
            ESP_LOGW(TAG, "Recovery into SD card incomplete: %s", esp_err_to_name(rec));
        }
        log_fatfs_info(s_storage_base_path);
        return ESP_OK;
    }
#endif  /* CONFIG_ESP_BOARD_DEV_FS_FAT_SUPPORT */

    // 2. No usable SD card: mount the flash fatfs partition. A mount failure
    //    is reported to the caller; never automatically format DATA.
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    strlcpy(s_storage_base_path, s_flash_storage_base_path, sizeof(s_storage_base_path));
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(s_flash_storage_base_path,
                                                     APP_FS_STORAGE_PARTITION_LABEL,
                                                     &mount_config,
                                                     &s_wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flash fatfs mount failed: %s", esp_err_to_name(err));
        return err;
    }

    // 3. Resolve interrupted staged publications before restoring missing
    //    seeds, so a retained seed transaction cannot block a later run.
    reconcile_staged_transactions();

    // 4. Restore any files present under /system/.recovery but missing from the
    //    fatfs partition (covers both a freshly formatted partition and partial
    //    data loss). Existing files are kept as-is.
    esp_err_t rec = recover_missing_files(recovery_path, s_storage_base_path);
    if (rec != ESP_OK) {
        ESP_LOGW(TAG, "Recovery into flash fatfs incomplete: %s", esp_err_to_name(rec));
    }

    log_fatfs_info(s_storage_base_path);
    return ESP_OK;
}

const char *app_fs_storage_base_path(void)
{
    return s_storage_base_path;
}

const char *app_fs_system_base_path(void)
{
    return s_system_base_path;
}

esp_err_t app_fs_get_storage_space(void *ctx,
                                   uint64_t *total_bytes,
                                   uint64_t *free_bytes)
{
    (void)ctx;
    ESP_RETURN_ON_FALSE(total_bytes && free_bytes, ESP_ERR_INVALID_ARG, TAG,
                        "space output is NULL");
    return esp_vfs_fat_info(s_storage_base_path, total_bytes, free_bytes);
}

static esp_err_t app_fs_init_ramfs(void)
{
    ramfs_config_t config = {
        .base_path = s_ramfs_base_path,
        .max_files = APP_FS_RAMFS_MAX_FILES,
        .max_bytes = APP_FS_RAMFS_MAX_BYTES,
        .caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
    };
    ESP_RETURN_ON_ERROR(ramfs_register(&config), TAG,
                        "Failed to mount RAMFS at %s", s_ramfs_base_path);

    ESP_LOGI(TAG, "RAMFS mounted at %s max_files=%u max_bytes=%u",
             s_ramfs_base_path,
             (unsigned int)APP_FS_RAMFS_MAX_FILES,
             (unsigned int)APP_FS_RAMFS_MAX_BYTES);

    return ESP_OK;
}

esp_err_t app_fs_init(void)
{
    ESP_RETURN_ON_ERROR(app_fs_init_system(), TAG, "Failed to mount system FATFS");
    ESP_RETURN_ON_ERROR(app_fs_init_storage(), TAG, "Failed to mount storage FATFS");
#ifdef CONFIG_SPIRAM
    ESP_RETURN_ON_ERROR(app_fs_init_ramfs(), TAG, "Failed to mount RAMFS");
#endif
    return ESP_OK;
}
