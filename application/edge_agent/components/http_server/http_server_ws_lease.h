/*
 * SPDX-FileCopyrightText: 2026 ESP-Claw contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Bounded WebSocket authentication leases (SEC-05).
 *
 * A lease is minted only together with an authenticated session token and is
 * revoked when that token is logged out, rotated or expires. WebSocket
 * subscription records carry the lease id, and both event queueing and
 * delivery revalidate it. A queued notification therefore cannot outlive the
 * login that established the subscription, and a stale record can never be
 * inherited through an OS-reused file descriptor.
 *
 * The module is intentionally free of ESP-IDF dependencies: the fail-closed
 * decision logic is compiled and exercised by a host test.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One entry per session slot. The table never grows at runtime. */
#define HTTP_SERVER_WS_LEASE_MAX 8

typedef struct {
    /* 0 is "no lease". Ids are monotonically minted and never reused. */
    uint64_t lease_id;
    /* esp_timer deadline; the lease is dead at and after this instant. */
    int64_t expires_us;
} http_server_ws_lease_t;

typedef struct {
    http_server_ws_lease_t leases[HTTP_SERVER_WS_LEASE_MAX];
    uint64_t next_id;
} http_server_ws_lease_table_t;

/* Bounded per-connection subscription metadata. */
typedef struct {
    int fd;
    uint32_t generation;
    uint64_t lease_id;
    int64_t lease_expires_us;
} http_server_ws_subscription_t;

void http_server_ws_lease_table_init(http_server_ws_lease_table_t *table);

/* Mint a lease that expires at @p expires_us. Returns 0 when the bounded table
 * is full so the caller fails closed instead of growing session metadata. */
uint64_t http_server_ws_lease_grant(http_server_ws_lease_table_t *table, int64_t expires_us);

/* True only for an unrevoked, unexpired lease. Zero and unknown ids are dead. */
bool http_server_ws_lease_is_live(const http_server_ws_lease_table_t *table,
                                  uint64_t lease_id,
                                  int64_t now_us);

/* Revoke a lease. Returns true when it was live. */
bool http_server_ws_lease_revoke(http_server_ws_lease_table_t *table, uint64_t lease_id);

/* Event-time expiry check. Needs no lease-table access, so it is safe from the
 * session-manager callback task that queues notifications. */
bool http_server_ws_subscription_expired(const http_server_ws_subscription_t *subscription,
                                         int64_t now_us);

/* Fail-closed delivery check for an outbound notification. The subscription
 * must still match the exact connection/generation/lease captured when the
 * event was queued, and the lease must still be live. Re-checking fd keeps an
 * OS-reused descriptor from inheriting an earlier subscription. */
bool http_server_ws_subscription_can_receive(const http_server_ws_subscription_t *subscription,
                                             int fd,
                                             uint32_t generation,
                                             uint64_t lease_id,
                                             const http_server_ws_lease_table_t *table,
                                             int64_t now_us);
