/*
 * SPDX-FileCopyrightText: 2026 ESP-Claw contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_ws_lease.h"

#include <string.h>

void http_server_ws_lease_table_init(http_server_ws_lease_table_t *table)
{
    if (!table) {
        return;
    }
    memset(table, 0, sizeof(*table));
}

uint64_t http_server_ws_lease_grant(http_server_ws_lease_table_t *table, int64_t expires_us)
{
    if (!table) {
        return 0;
    }
    for (size_t i = 0; i < HTTP_SERVER_WS_LEASE_MAX; i++) {
        if (table->leases[i].lease_id != 0) {
            continue;
        }
        uint64_t lease_id;
        for (;;) {
            lease_id = ++table->next_id;
            if (lease_id == 0) {
                continue;
            }
            bool in_use = false;
            for (size_t j = 0; j < HTTP_SERVER_WS_LEASE_MAX; j++) {
                if (table->leases[j].lease_id == lease_id) {
                    in_use = true;
                    break;
                }
            }
            if (!in_use) {
                break;
            }
        }
        table->leases[i].lease_id = lease_id;
        table->leases[i].expires_us = expires_us;
        return lease_id;
    }
    return 0;
}

bool http_server_ws_lease_is_live(const http_server_ws_lease_table_t *table,
                                  uint64_t lease_id,
                                  int64_t now_us)
{
    if (!table || lease_id == 0) {
        return false;
    }
    for (size_t i = 0; i < HTTP_SERVER_WS_LEASE_MAX; i++) {
        if (table->leases[i].lease_id == lease_id) {
            return now_us < table->leases[i].expires_us;
        }
    }
    return false;
}

bool http_server_ws_lease_revoke(http_server_ws_lease_table_t *table, uint64_t lease_id)
{
    if (!table || lease_id == 0) {
        return false;
    }
    for (size_t i = 0; i < HTTP_SERVER_WS_LEASE_MAX; i++) {
        if (table->leases[i].lease_id == lease_id) {
            table->leases[i].lease_id = 0;
            table->leases[i].expires_us = 0;
            return true;
        }
    }
    return false;
}

bool http_server_ws_subscription_expired(const http_server_ws_subscription_t *subscription,
                                         int64_t now_us)
{
    return !subscription || subscription->fd < 0 || subscription->lease_id == 0 ||
           now_us >= subscription->lease_expires_us;
}

bool http_server_ws_subscription_can_receive(const http_server_ws_subscription_t *subscription,
                                             int fd,
                                             uint32_t generation,
                                             uint64_t lease_id,
                                             const http_server_ws_lease_table_t *table,
                                             int64_t now_us)
{
    if (!subscription || subscription->fd < 0 || subscription->fd != fd) {
        return false;
    }
    if (subscription->generation != generation || subscription->lease_id != lease_id) {
        return false;
    }
    if (now_us >= subscription->lease_expires_us) {
        return false;
    }
    return http_server_ws_lease_is_live(table, lease_id, now_us);
}
