/* SPDX-License-Identifier: Apache-2.0 */
#include "claw_history_checkpoint.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mbedtls/sha256.h"

#define USER_RECORD 1U
#define FINAL_RECORD 2U
#define HEADER_SIZE 48U
#define PATH_SIZE 256U
#define MAX_PREFIX_BYTES (512U * 1024U)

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

bool claw_checkpoint_hash(FILE *data, const claw_memory_session_index_entry_t *entries,
                          size_t covered, unsigned char out[32])
{
    if (!data || !entries || !covered || !out) return false;
    mbedtls_sha256_context ctx;
    unsigned char buffer[512], header[10];
    size_t total = 0;
    uint64_t previous_end = 0;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
    for (size_t i = 0; ok && i < covered; ++i) {
        const claw_memory_session_index_entry_t *e = &entries[i];
        if (e->length < 2 || e->length > MAX_PREFIX_BYTES - total || e->offset < previous_end ||
            e->offset > (uint32_t)LONG_MAX || fseek(data, (long)e->offset, SEEK_SET) != 0) { ok = false; break; }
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

size_t claw_checkpoint_select(const claw_memory_session_index_entry_t *entries,
                              size_t count, size_t floor, size_t keep, size_t byte_limit)
{
    if (!entries || floor >= count || !byte_limit ||
        !claw_history_turn_boundary(entries, floor, USER_RECORD, FINAL_RECORD)) return floor;
    if (!keep) keep = 1;
    size_t visible = 0, end = floor;
    for (size_t i = count; i > floor;) {
        --i;
        if (entries[i].record_type == USER_RECORD || entries[i].record_type == FINAL_RECORD) ++visible;
        if (visible >= keep && claw_history_turn_boundary(entries, i, USER_RECORD, FINAL_RECORD)) { end = i; break; }
    }
    size_t used = 0, cut = floor;
    for (size_t i = floor; i < end; ++i) {
        if (entries[i].length > byte_limit - used) break;
        used += entries[i].length;
        if (claw_history_turn_boundary(entries, i + 1, USER_RECORD, FINAL_RECORD)) cut = i + 1;
    }
    return cut;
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
    unsigned char h[HEADER_SIZE], stored[32], actual[32];
    int result = SLOT_NONE;
    if (fread(h, 1, sizeof(h), f) != sizeof(h)) goto done;
    uint32_t revision = get32(h + 4), covered = get32(h + 8), len = get32(h + 12);
    if (memcmp(h, "CSM2", 4) || !revision || !covered || covered >= count ||
        !len || len > CLAW_CHECKPOINT_TEXT_MAX ||
        !claw_history_turn_boundary(entries, covered, USER_RECORD, FINAL_RECORD)) goto done;
    if (fread(out->text, 1, len, f) != len || fread(stored, 1, sizeof(stored), f) != sizeof(stored) ||
        fgetc(f) != EOF || memchr(out->text, 0, len)) goto done;
    out->text[len] = 0;
    if (!claw_checkpoint_text_valid(out->text) || !digest_parts(h, sizeof(h), out->text, len, actual) ||
        memcmp(stored, actual, sizeof(stored))) goto done;
    if (!claw_checkpoint_hash(data, entries, covered, actual)) {
        result = SLOT_SHARED_FAILURE;
        goto done;
    }
    if (memcmp(h + 16, actual, sizeof(actual))) goto done;
    out->revision = revision; out->covered = covered; out->slot = slot;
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
                          size_t covered, const unsigned char hash[32], const char *text)
{
    if (!prior || !covered || covered > UINT32_MAX || covered <= prior->covered ||
        prior->revision == UINT32_MAX || !hash || !claw_checkpoint_text_valid(text) ||
        prior->slot < -1 || prior->slot > 1) return false;
    char path[PATH_SIZE];
    if (!slot_path(data_path, prior->slot == 0 ? 1 : 0, path)) return false;
    unsigned char h[HEADER_SIZE], digest[32];
    size_t len = strlen(text);
    memcpy(h, "CSM2", 4); put32(h + 4, prior->revision + 1);
    put32(h + 8, (uint32_t)covered); put32(h + 12, (uint32_t)len); memcpy(h + 16, hash, 32);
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
