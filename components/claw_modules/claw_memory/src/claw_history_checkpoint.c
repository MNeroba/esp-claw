/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_history_checkpoint.h"
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mbedtls/sha256.h"

#define USER_RECORD 1U
#define FINAL_RECORD 2U
#define CSM2_HEADER_SIZE 48U
#define CSM3_HEADER_SIZE 52U
#define PATH_SIZE 256U

static void put32(unsigned char *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(n >> (8U * i));
}
static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static bool slot_path(const char *base, int slot, char out[PATH_SIZE])
{
    int n = base ? snprintf(out, PATH_SIZE, "%s.sum%d", base, slot) : -1;
    return n > 0 && (size_t)n < PATH_SIZE && (slot == 0 || slot == 1);
}

bool claw_checkpoint_text_valid(const char *text)
{
    if (!text) return false;
    size_t n = strnlen(text, CLAW_CHECKPOINT_TEXT_MAX + 1);
    if (!n || n > CLAW_CHECKPOINT_TEXT_MAX) return false;
    const unsigned char *p = (const unsigned char *)text;
    bool visible = false;
    for (size_t i = 0; i < n;) {
        unsigned c = p[i++];
        if (c < 0x80) {
            if ((c < 32 && c != '\t' && c != '\n' && c != '\r') || c == 127) return false;
            if (c > 32) visible = true;
            continue;
        }
        unsigned more, cp;
        if (c >= 0xc2 && c <= 0xdf) { more = 1; cp = c & 31U; }
        else if (c >= 0xe0 && c <= 0xef) { more = 2; cp = c & 15U; }
        else if (c >= 0xf0 && c <= 0xf4) { more = 3; cp = c & 7U; }
        else return false;
        if (more > n - i) return false;
        for (unsigned j = 0; j < more; ++j) {
            c = p[i++];
            if ((c & 0xc0U) != 0x80U) return false;
            cp = (cp << 6) | (c & 63U);
        }
        if ((more == 2 && cp < 0x800U) || (more == 3 && cp < 0x10000U) ||
            (cp >= 0xd800U && cp <= 0xdfffU) || cp > 0x10ffffU) return false;
        visible = true;
    }
    return visible;
}

static bool digest_parts(const void *a, size_t na, const void *b, size_t nb, unsigned char out[32])
{
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0 &&
              mbedtls_sha256_update(&ctx, a, na) == 0 &&
              mbedtls_sha256_update(&ctx, b, nb) == 0 &&
              mbedtls_sha256_finish(&ctx, out) == 0;
    mbedtls_sha256_free(&ctx);
    return ok;
}

/* Sum the indexed raw bytes in [base, covered) without reading the history
 * file. A malformed entry makes the checkout window unusable. */
static bool window_bytes(const claw_memory_session_index_entry_t *entries,
                         size_t base, size_t covered, size_t *out)
{
    if (!entries || !out || base > covered) return false;
    size_t total = 0;
    for (size_t i = base; i < covered; ++i) {
        if (entries[i].length < 2 || entries[i].length > SIZE_MAX - total) return false;
        total += entries[i].length;
    }
    *out = total;
    return true;
}

bool claw_checkpoint_hash_range(FILE *data, const claw_memory_session_index_entry_t *entries,
                                size_t base, size_t covered, unsigned char out[32])
{
    if (!data || !entries || !out || base >= covered) return false;
    mbedtls_sha256_context ctx;
    unsigned char buffer[512], header[10];
    size_t total = 0;
    uint64_t previous_end = 0;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
    for (size_t i = base; ok && i < covered; ++i) {
        const claw_memory_session_index_entry_t *e = &entries[i];
        if (e->length < 2 || e->length > CLAW_CHECKPOINT_MAX_WINDOW_BYTES - total ||
            e->offset < previous_end || e->offset > (uint32_t)LONG_MAX ||
            fseek(data, (long)e->offset, SEEK_SET) != 0) { ok = false; break; }
        previous_end = (uint64_t)e->offset + e->length;
        total += e->length;
        put32(header, e->offset); put32(header + 4, e->length);
        header[8] = e->record_type; header[9] = e->backend_format;
        ok = mbedtls_sha256_update(&ctx, header, sizeof(header)) == 0;
        size_t left = e->length;
        while (ok && left) {
            size_t n = left < sizeof(buffer) ? left : sizeof(buffer);
            ok = fread(buffer, 1, n, data) == n &&
                 (left != n || buffer[n - 1] == '\n') &&
                 mbedtls_sha256_update(&ctx, buffer, n) == 0;
            left -= n;
        }
    }
    if (ok) ok = mbedtls_sha256_finish(&ctx, out) == 0;
    mbedtls_sha256_free(&ctx);
    return ok;
}

/* Exclude the newest `keep` visible messages, then admit complete turns from
 * `floor` while both the new bytes and the whole verified window fit. */
static size_t plan_end(const claw_memory_session_index_entry_t *entries, size_t count,
                       size_t floor, size_t keep)
{
    size_t visible = 0, end = floor;
    for (size_t i = count; i > floor;) {
        --i;
        if (entries[i].record_type == USER_RECORD || entries[i].record_type == FINAL_RECORD) ++visible;
        if (visible >= keep && claw_history_turn_boundary(entries, i, USER_RECORD, FINAL_RECORD)) {
            end = i;
            break;
        }
    }
    return end;
}

static size_t plan_advance(const claw_memory_session_index_entry_t *entries,
                           size_t floor, size_t end, size_t delta_limit,
                           size_t window_limit, size_t *inout_window)
{
    size_t used = 0, window = *inout_window, cut = floor;
    if (window > window_limit) return cut;
    for (size_t i = floor; i < end; ++i) {
        if (entries[i].length > delta_limit - used ||
            entries[i].length > window_limit - window) break;
        used += entries[i].length;
        window += entries[i].length;
        if (claw_history_turn_boundary(entries, i + 1, USER_RECORD, FINAL_RECORD)) cut = i + 1;
    }
    *inout_window = window;
    return cut;
}

/* Move the window start forward while keeping at most half of the ceiling.
 * That bounds re-read cost and still leaves room for many incremental steps.
 * The newest complete turn is always kept whole. */
static size_t plan_rebase(const claw_memory_session_index_entry_t *entries,
                          size_t base, size_t covered, size_t window_limit)
{
    size_t target = window_limit / 2U;
    size_t bytes = 0, chosen = covered;
    for (size_t i = covered; i > base;) {
        --i;
        if (entries[i].length > target - bytes) break;
        bytes += entries[i].length;
        if (claw_history_turn_boundary(entries, i, USER_RECORD, FINAL_RECORD)) chosen = i;
    }
    return chosen;
}

void claw_checkpoint_plan(const claw_memory_session_index_entry_t *entries, size_t count,
                          size_t base, size_t covered, size_t keep,
                          size_t delta_limit, size_t window_limit,
                          claw_checkpoint_plan_t *out)
{
    claw_checkpoint_plan_t invalid = {
        .status = CLAW_CHECKPOINT_PLAN_INVALID,
        .base = base, .covered = covered,
    };
    if (!out) return;
    *out = invalid;
    if (!entries || !count || base > covered || covered >= count ||
        !delta_limit || !window_limit ||
        !claw_history_turn_boundary(entries, covered, USER_RECORD, FINAL_RECORD) ||
        (base && !claw_history_turn_boundary(entries, base, USER_RECORD, FINAL_RECORD))) {
        return;
    }
    size_t window = 0;
    if (!window_bytes(entries, base, covered, &window) || window > window_limit) return;
    const size_t initial_window = window;
    const size_t end = plan_end(entries, count, covered, keep ? keep : 1);
    size_t cut = plan_advance(entries, covered, end, delta_limit, window_limit, &window);
    if (cut > covered) {
        *out = (claw_checkpoint_plan_t){
            .status = CLAW_CHECKPOINT_PLAN_ADVANCE,
            .base = base, .covered = cut,
            .window_bytes = window, .delta_bytes = window - initial_window,
        };
        return;
    }
    if (end > covered) {
        size_t new_base = plan_rebase(entries, base, covered, window_limit);
        if (new_base > base) {
            size_t rebased = 0;
            if (window_bytes(entries, new_base, covered, &rebased) &&
                rebased <= window_limit) {
                size_t advanced = rebased;
                size_t rebased_cut =
                    plan_advance(entries, covered, end, delta_limit, window_limit, &advanced);
                if (rebased_cut > covered) {
                    *out = (claw_checkpoint_plan_t){
                        .status = CLAW_CHECKPOINT_PLAN_REBASE,
                        .base = new_base, .covered = rebased_cut,
                        .window_bytes = advanced, .delta_bytes = advanced - rebased,
                    };
                    return;
                }
            }
        }
    }
    out->status = end > covered ? CLAW_CHECKPOINT_PLAN_BOUNDED : CLAW_CHECKPOINT_PLAN_NONE;
    out->window_bytes = initial_window;
}

/* Per-slot outcome. A slot-local failure concerns only this checkpoint file;
 * a shared failure means the raw history prefix could not be read, so no
 * checkpoint can be trusted for this load. */
enum {
    SLOT_NONE = 0,
    SLOT_VERIFIED = 1,
    SLOT_LOCAL_FAILURE = -1,
    SLOT_SHARED_FAILURE = -2,
};

static int read_slot(const char *path, int slot, FILE *data,
                     const claw_memory_session_index_entry_t *entries, size_t count,
                     claw_history_checkpoint_t *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? SLOT_NONE : SLOT_LOCAL_FAILURE;
    unsigned char h[CSM3_HEADER_SIZE], stored[32], actual[32];
    int result = SLOT_NONE;
    size_t header_size;
    if (fread(h, 1, 4, f) != 4) goto done;
    if (memcmp(h, "CSM3", 4) == 0) header_size = CSM3_HEADER_SIZE;
    else if (memcmp(h, "CSM2", 4) == 0) header_size = CSM2_HEADER_SIZE;
    else goto done;
    if (fread(h + 4, 1, header_size - 4, f) != header_size - 4) goto done;
    uint32_t revision = get32(h + 4), covered = get32(h + 8);
    uint32_t base = header_size == CSM3_HEADER_SIZE ? get32(h + 12) : 0;
    uint32_t len = get32(h + (header_size == CSM3_HEADER_SIZE ? 16 : 12));
    if (!revision || !covered || covered >= count || !len || len > CLAW_CHECKPOINT_TEXT_MAX ||
        base >= covered ||
        (base && !claw_history_turn_boundary(entries, base, USER_RECORD, FINAL_RECORD)) ||
        !claw_history_turn_boundary(entries, covered, USER_RECORD, FINAL_RECORD)) goto done;
    size_t window = 0;
    if (!window_bytes(entries, base, covered, &window) ||
        window > CLAW_CHECKPOINT_MAX_WINDOW_BYTES) goto done;
    if (fread(out->text, 1, len, f) != len || fread(stored, 1, sizeof(stored), f) != sizeof(stored) ||
        fgetc(f) != EOF || memchr(out->text, 0, len)) goto done;
    out->text[len] = 0;
    if (!claw_checkpoint_text_valid(out->text) || !digest_parts(h, header_size, out->text, len, actual) ||
        memcmp(stored, actual, sizeof(stored))) goto done;
    if (!claw_checkpoint_hash_range(data, entries, base, covered, actual)) {
        result = SLOT_SHARED_FAILURE;
        goto done;
    }
    if (memcmp(h + (header_size == CSM3_HEADER_SIZE ? 20 : 16), actual, sizeof(actual))) goto done;
    out->revision = revision; out->covered = covered; out->base = base; out->slot = slot;
    memcpy(out->hash, actual, sizeof(actual));
    result = SLOT_VERIFIED;
done:
    /* The shared-history failure dominates an I/O error on the slot file so
     * that an unreadable prefix always fails closed. */
    if (result != SLOT_SHARED_FAILURE && ferror(f)) result = SLOT_LOCAL_FAILURE;
    if (fclose(f) != 0 && result != SLOT_SHARED_FAILURE) result = SLOT_LOCAL_FAILURE;
    return result;
}

int claw_checkpoint_load(const char *data_path, FILE *data,
                         const claw_memory_session_index_entry_t *entries, size_t count,
                         claw_history_checkpoint_t *out)
{
    if (!out || !data || !entries || !count) return -1;
    memset(out, 0, sizeof(*out)); out->slot = -1;
    claw_history_checkpoint_t *candidate = calloc(1, sizeof(*candidate));
    if (!candidate) return -1;
    bool verified = false, slot_failure = false, fail_closed = false;
    for (int slot = 0; slot < 2 && !fail_closed; ++slot) {
        char path[PATH_SIZE];
        if (!slot_path(data_path, slot, path)) { fail_closed = true; break; }
        int rc = read_slot(path, slot, data, entries, count, candidate);
        if (rc == SLOT_SHARED_FAILURE) {
            /* The raw-history snapshot itself is not readable: never return a
             * checkpoint, not even one verified before this failure. */
            fail_closed = true;
        } else if (rc == SLOT_LOCAL_FAILURE) {
            slot_failure = true;
        } else if (rc == SLOT_VERIFIED && (!verified || candidate->revision > out->revision)) {
            *out = *candidate;
            verified = true;
        }
    }
    free(candidate);
    int result = 0;
    if (fail_closed || (slot_failure && !verified)) result = -1;
    else if (verified) result = 1;
    if (result != 1) { memset(out, 0, sizeof(*out)); out->slot = -1; }
    return result;
}

bool claw_checkpoint_save(const char *data_path, const claw_history_checkpoint_t *prior,
                          size_t base, size_t covered,
                          const unsigned char hash[32], const char *text)
{
    if (!prior || !covered || covered > UINT32_MAX || covered <= prior->covered ||
        base >= covered || base > UINT32_MAX || base < prior->base ||
        (prior->slot < 0 && base != 0) ||
        prior->revision == UINT32_MAX || !hash || !claw_checkpoint_text_valid(text) ||
        prior->slot < -1 || prior->slot > 1) return false;
    char path[PATH_SIZE];
    if (!slot_path(data_path, prior->slot == 0 ? 1 : 0, path)) return false;
    unsigned char h[CSM3_HEADER_SIZE], digest[32];
    size_t len = strlen(text);
    memcpy(h, "CSM3", 4); put32(h + 4, prior->revision + 1);
    put32(h + 8, (uint32_t)covered); put32(h + 12, (uint32_t)base);
    put32(h + 16, (uint32_t)len); memcpy(h + 20, hash, 32);
    if (!digest_parts(h, sizeof(h), text, len, digest)) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(h, 1, sizeof(h), f) == sizeof(h) && fwrite(text, 1, len, f) == len &&
              fwrite(digest, 1, sizeof(digest), f) == sizeof(digest) &&
              fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    if (!ok) (void)remove(path); /* only the inactive slot was touched */
    return ok;
}

bool claw_checkpoint_clear(const char *data_path)
{
    bool ok = true;
    for (int slot = 0; slot < 2; ++slot) {
        char path[PATH_SIZE];
        if (!slot_path(data_path, slot, path) || (remove(path) != 0 && errno != ENOENT)) ok = false;
    }
    return ok;
}
