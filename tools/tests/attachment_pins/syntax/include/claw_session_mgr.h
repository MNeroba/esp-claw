#pragma once

/* Session catalog surface used by the Web Chat send handler. Values match the
 * production sizes so the syntax check catches array-bound mistakes. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

#define CLAW_SESSION_MGR_ID_SIZE    256
#define CLAW_SESSION_MGR_ALIAS_MAX  32
#define CLAW_SESSION_PUBLIC_ID_SIZE 33
#define CLAW_SESSION_TITLE_SIZE     97

typedef struct {
    char id[CLAW_SESSION_PUBLIC_ID_SIZE];
    char session_id[CLAW_SESSION_MGR_ID_SIZE];
    char channel[16];
    char chat_id[96];
    char alias[CLAW_SESSION_MGR_ALIAS_MAX + 1];
    char title[CLAW_SESSION_TITLE_SIZE];
    char delivery_state[16];
    uint32_t agent_id;
    uint64_t activity;
    uint64_t last_message_at;
    bool pinned;
    bool title_manual;
    bool title_generated;
} claw_session_info_t;

esp_err_t claw_session_mgr_catalog_list(const char *channel, size_t offset,
                                        size_t limit, cJSON **out);
esp_err_t claw_session_mgr_catalog_get(const char *id, claw_session_info_t *out);
esp_err_t claw_session_mgr_catalog_create(claw_session_info_t *out);
esp_err_t claw_session_mgr_catalog_rename(const char *id, const char *title);
esp_err_t claw_session_mgr_catalog_set_pinned(const char *id, bool pinned);
esp_err_t claw_session_mgr_catalog_set_title_for_session(const char *session_id,
                                                         const char *title,
                                                         bool manual);
