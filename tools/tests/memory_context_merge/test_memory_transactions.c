/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

/* The wrappers only pass these pointers through. Storage semantics and item
 * layouts are outside this harness; no fake record format is implemented. */
typedef struct host_memory_item claw_memory_item_t;
typedef struct host_memory_query claw_memory_query_t;
typedef pthread_mutex_t *SemaphoreHandle_t;

static struct {
    bool initialized;
    SemaphoreHandle_t write_lock;
    uint32_t write_revision;
    bool records_degraded;
    esp_err_t records_last_error;
    uint32_t records_failure_count;
    char records_health_detail[96];
} s_memory;

/* The extracted public wrappers call this consistency gate before mutating.
 * This harness tests lock/revision ordering, not records reconciliation. */
static esp_err_t claw_memory_prepare_write_locked(void)
{
    return ESP_OK;
}

static _Thread_local unsigned s_depth;
static _Thread_local bool s_reader_thread;
static unsigned s_max_depth, s_calls, s_changes, s_cases;
static esp_err_t s_result;
static bool s_nested, s_threaded;
static pthread_mutex_t s_coordination = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_changed = PTHREAD_COND_INITIALIZER;
static bool s_started, s_release_writer, s_reader_attempted, s_writer_done;
static atomic_uint s_reader_entered;

static BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t lock, TickType_t timeout)
{
    assert(lock == s_memory.write_lock && timeout == portMAX_DELAY);
    if (s_threaded && s_reader_thread) {
        assert(pthread_mutex_lock(&s_coordination) == 0);
        s_reader_attempted = true;
        assert(pthread_cond_broadcast(&s_changed) == 0);
        assert(pthread_mutex_unlock(&s_coordination) == 0);
    }
    assert(pthread_mutex_lock(lock) == 0);
    if (++s_depth > s_max_depth) s_max_depth = s_depth;
    return pdTRUE;
}

static BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t lock)
{
    assert(lock == s_memory.write_lock && s_depth > 0);
    --s_depth;
    assert(pthread_mutex_unlock(lock) == 0);
    return pdTRUE;
}

esp_err_t claw_memory_forget_with_result(const char *id,
                                         claw_memory_item_t *item, bool *changed);

static esp_err_t storage_operation(bool writing)
{
    assert(s_depth > 0);
    ++s_calls;
    /* A record append may succeed before a later index/markdown write fails. */
    if (writing) ++s_changes;
    return s_result;
}

static esp_err_t claw_memory_store_unlocked(const claw_memory_item_t *item)
{
    (void)item;
    esp_err_t result = storage_operation(true);
    if (s_threaded) {
        assert(pthread_mutex_lock(&s_coordination) == 0);
        s_started = true;
        assert(pthread_cond_broadcast(&s_changed) == 0);
        while (!s_release_writer) {
            assert(pthread_cond_wait(&s_changed, &s_coordination) == 0);
        }
        s_writer_done = true;
        assert(pthread_mutex_unlock(&s_coordination) == 0);
    }
    return result;
}

static esp_err_t claw_memory_store_with_result_unlocked(claw_memory_item_t *item,
                                                        bool *changed)
{
    (void)item;
    (void)changed;
    return storage_operation(true);
}

static esp_err_t claw_memory_update_with_result_unlocked(claw_memory_item_t *item,
                                                         bool *changed)
{
    esp_err_t result = storage_operation(true);
    if (s_nested) return claw_memory_forget_with_result("host-id", item, changed);
    return result;
}

static esp_err_t claw_memory_forget_with_result_unlocked(const char *id,
                                                         claw_memory_item_t *item,
                                                         bool *changed)
{
    (void)id;
    (void)item;
    (void)changed;
    return storage_operation(true);
}

static esp_err_t claw_memory_recall_unlocked(const claw_memory_query_t *query, char **json)
{
    (void)query;
    (void)json;
    if (s_threaded) {
        assert(s_writer_done && s_memory.write_revision == 1);
        atomic_fetch_add(&s_reader_entered, 1);
    }
    return storage_operation(false);
}

static esp_err_t claw_memory_list_unlocked(char **json)
{
    (void)json;
    return storage_operation(false);
}

#include "production_transactions.inc"

static void *writer(void *arg)
{
    (void)arg;
    assert(claw_memory_store(NULL) == ESP_FAIL);
    assert(s_depth == 0);
    return NULL;
}

static void *reader(void *arg)
{
    (void)arg;
    s_reader_thread = true;
    assert(claw_memory_recall(NULL, NULL) == ESP_FAIL);
    assert(s_depth == 0);
    return NULL;
}

int main(void)
{
    pthread_mutexattr_t attributes;
    pthread_mutex_t mutex;
    assert(pthread_mutexattr_init(&attributes) == 0);
    assert(pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE) == 0);
    assert(pthread_mutex_init(&mutex, &attributes) == 0);
    assert(pthread_mutexattr_destroy(&attributes) == 0);
    s_memory.write_lock = &mutex;

    assert(claw_memory_store(NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_memory_store_with_result(NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_memory_update_with_result(NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_memory_forget_with_result(NULL, NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_memory_recall(NULL, NULL) == ESP_ERR_INVALID_STATE);
    assert(claw_memory_list(NULL) == ESP_ERR_INVALID_STATE);
    s_cases += 6;
    assert(s_calls == 0 && s_changes == 0 && s_depth == 0 && s_memory.write_revision == 0);

    s_memory.initialized = true;
    for (unsigned failure = 0; failure < 2; ++failure) {
        s_result = failure ? ESP_FAIL : ESP_OK;
        uint32_t revision = s_memory.write_revision;
        assert(claw_memory_store(NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == ++revision);
        assert(claw_memory_store_with_result(NULL, NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == ++revision);
        assert(claw_memory_update_with_result(NULL, NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == ++revision);
        assert(claw_memory_forget_with_result(NULL, NULL, NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == ++revision);
        assert(claw_memory_recall(NULL, NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == revision);
        assert(claw_memory_list(NULL) == s_result);
        assert(s_depth == 0 && s_memory.write_revision == revision);
        s_cases += 6;
    }
    assert(s_calls == 12 && s_changes == 8);

    s_nested = true;
    uint32_t revision = s_memory.write_revision;
    assert(claw_memory_update_with_result(NULL, NULL) == ESP_FAIL);
    assert(s_memory.write_revision == revision + 2 && s_depth == 0 && s_max_depth == 2);
    assert(s_calls == 14 && s_changes == 10);
    s_nested = false;
    ++s_cases;

    s_threaded = true;
    s_memory.write_revision = 0;
    pthread_t writer_thread, reader_thread;
    assert(pthread_create(&writer_thread, NULL, writer, NULL) == 0);
    assert(pthread_mutex_lock(&s_coordination) == 0);
    while (!s_started) assert(pthread_cond_wait(&s_changed, &s_coordination) == 0);
    assert(pthread_mutex_unlock(&s_coordination) == 0);
    assert(pthread_create(&reader_thread, NULL, reader, NULL) == 0);
    assert(pthread_mutex_lock(&s_coordination) == 0);
    while (!s_reader_attempted) assert(pthread_cond_wait(&s_changed, &s_coordination) == 0);
    assert(atomic_load(&s_reader_entered) == 0);
    s_release_writer = true;
    assert(pthread_cond_broadcast(&s_changed) == 0);
    assert(pthread_mutex_unlock(&s_coordination) == 0);
    assert(pthread_join(writer_thread, NULL) == 0);
    assert(pthread_join(reader_thread, NULL) == 0);
    assert(atomic_load(&s_reader_entered) == 1 && s_memory.write_revision == 1);
    assert(s_calls == 16 && s_changes == 11);
    ++s_cases;

    assert(pthread_mutex_destroy(&mutex) == 0);
    assert(pthread_cond_destroy(&s_changed) == 0);
    assert(pthread_mutex_destroy(&s_coordination) == 0);
    printf("memory transactions: %u scenarios passed; ten production functions, native recursive mutex\n",
           s_cases);
    return 0;
}
