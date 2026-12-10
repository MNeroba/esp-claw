/* SPDX-License-Identifier: Apache-2.0 */
#include "http_server_ws_lease.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void test_bounded_table(void)
{
    http_server_ws_lease_table_t table;
    uint64_t ids[HTTP_SERVER_WS_LEASE_MAX];

    http_server_ws_lease_table_init(NULL);
    assert(http_server_ws_lease_grant(NULL, 1) == 0);
    http_server_ws_lease_table_init(&table);
    for (size_t i = 0; i < HTTP_SERVER_WS_LEASE_MAX; i++) {
        ids[i] = http_server_ws_lease_grant(&table, 1000 + (int64_t)i);
        assert(ids[i] != 0);
        for (size_t j = 0; j < i; j++) {
            assert(ids[i] != ids[j]);
        }
    }

    /* A full table fails closed instead of growing per-connection metadata. */
    assert(http_server_ws_lease_grant(&table, 2000) == 0);

    assert(http_server_ws_lease_revoke(&table, ids[3]));
    assert(!http_server_ws_lease_is_live(&table, ids[3], 0));

    uint64_t replacement = http_server_ws_lease_grant(&table, 5000);
    assert(replacement != 0);
    for (size_t i = 0; i < HTTP_SERVER_WS_LEASE_MAX; i++) {
        assert(replacement != ids[i]);
        assert(http_server_ws_lease_is_live(&table, ids[i], 0) == (i != 3));
    }
}

static void test_expiry_boundary(void)
{
    http_server_ws_lease_table_t table;
    http_server_ws_lease_table_init(&table);

    uint64_t lease_id = http_server_ws_lease_grant(&table, 100);
    assert(lease_id != 0);
    assert(http_server_ws_lease_is_live(&table, lease_id, 0));
    assert(http_server_ws_lease_is_live(&table, lease_id, 99));
    /* The deadline is exclusive: the lease is dead at the expiry instant. */
    assert(!http_server_ws_lease_is_live(&table, lease_id, 100));
    assert(!http_server_ws_lease_is_live(&table, lease_id, 101));

    assert(!http_server_ws_lease_is_live(&table, 0, 0));
    assert(!http_server_ws_lease_is_live(&table, lease_id + 1, 0));
    assert(!http_server_ws_lease_is_live(NULL, lease_id, 0));
}

static void test_revocation(void)
{
    http_server_ws_lease_table_t table;
    http_server_ws_lease_table_init(&table);

    uint64_t lease_id = http_server_ws_lease_grant(&table, 1000);
    assert(http_server_ws_lease_revoke(&table, lease_id));
    assert(!http_server_ws_lease_is_live(&table, lease_id, 0));
    assert(!http_server_ws_lease_revoke(&table, lease_id));
    assert(!http_server_ws_lease_revoke(&table, 0));
    assert(!http_server_ws_lease_revoke(&table, 123456));
    assert(!http_server_ws_lease_revoke(NULL, lease_id));
}

static void test_id_wrap_skips_zero_and_live_ids(void)
{
    http_server_ws_lease_table_t table;
    http_server_ws_lease_table_init(&table);
    table.next_id = UINT64_MAX;

    uint64_t first = http_server_ws_lease_grant(&table, 100);
    uint64_t second = http_server_ws_lease_grant(&table, 100);
    assert(first == 1);
    assert(second == 2);
    assert(first != 0 && second != 0 && first != second);
    assert(!http_server_ws_lease_is_live(&table, 0, 0));

    /* If the counter wraps while ids are still live, the mint must skip both
     * the reserved zero and every id that is still present in the table. */
    table.next_id = UINT64_MAX;
    uint64_t third = http_server_ws_lease_grant(&table, 100);
    assert(third == 3);
    assert(http_server_ws_lease_is_live(&table, first, 0));
    assert(http_server_ws_lease_is_live(&table, second, 0));
    assert(http_server_ws_lease_is_live(&table, third, 0));
}

static void test_subscription_delivery(void)
{
    http_server_ws_lease_table_t table;
    http_server_ws_lease_table_init(&table);

    uint64_t lease_id = http_server_ws_lease_grant(&table, 100);
    assert(lease_id != 0);
    http_server_ws_subscription_t subscription = {
        .fd = 7,
        .generation = 3,
        .lease_id = lease_id,
        .lease_expires_us = 100,
    };

    assert(http_server_ws_subscription_can_receive(&subscription, 7, 3, lease_id, &table, 0));

    /* FD reuse: another connection with the same descriptor must not inherit
     * the subscription. */
    assert(!http_server_ws_subscription_can_receive(&subscription, 8, 3, lease_id, &table, 0));

    /* A resubscribe mints a new generation, so events queued for the previous
     * subscription generation are stale. */
    assert(!http_server_ws_subscription_can_receive(&subscription, 7, 4, lease_id, &table, 0));

    /* An event queued for a different lease is stale even when fd and
     * generation somehow match. */
    assert(!http_server_ws_subscription_can_receive(&subscription, 7, 3, lease_id + 1, &table, 0));

    /* The deadline is enforced at send time, not only when the event was
     * queued. */
    assert(!http_server_ws_subscription_can_receive(&subscription, 7, 3, lease_id, &table, 100));

    /* Logout/expiry revokes the lease after the event was queued. */
    assert(http_server_ws_lease_revoke(&table, lease_id));
    assert(!http_server_ws_subscription_can_receive(&subscription, 7, 3, lease_id, &table, 1));

    /* Malformed/cleared records fail closed. */
    assert(!http_server_ws_subscription_can_receive(NULL, 7, 3, lease_id, &table, 0));
    assert(!http_server_ws_subscription_can_receive(&subscription, 7, 3, lease_id, NULL, 0));
    subscription.fd = -1;
    assert(!http_server_ws_subscription_can_receive(&subscription, -1, 3, lease_id, &table, 0));
}

static void test_relogin_and_scoped_revocation(void)
{
    http_server_ws_lease_table_t table;
    http_server_ws_lease_table_init(&table);

    uint64_t old_lease = http_server_ws_lease_grant(&table, 1000);
    uint64_t other_lease = http_server_ws_lease_grant(&table, 1000);
    assert(old_lease != 0 && other_lease != 0 && old_lease != other_lease);

    /* Two tabs/sessions, both subscribed from distinct descriptors. */
    http_server_ws_subscription_t old_subscription = {
        .fd = 3, .generation = 1, .lease_id = old_lease, .lease_expires_us = 1000,
    };
    http_server_ws_subscription_t other_subscription = {
        .fd = 4, .generation = 2, .lease_id = other_lease, .lease_expires_us = 1000,
    };

    assert(http_server_ws_subscription_can_receive(&old_subscription, 3, 1, old_lease, &table, 10));
    assert(http_server_ws_subscription_can_receive(&other_subscription, 4, 2, other_lease, &table, 10));

    /* Logout of the first session revokes only its lease. An event already
     * queued for it must be dropped; the other session keeps working. */
    assert(http_server_ws_lease_revoke(&table, old_lease));
    assert(!http_server_ws_lease_is_live(&table, old_lease, 10));
    assert(http_server_ws_lease_is_live(&table, other_lease, 10));
    assert(!http_server_ws_subscription_can_receive(&old_subscription, 3, 1, old_lease, &table, 10));
    assert(http_server_ws_subscription_can_receive(&other_subscription, 4, 2, other_lease, &table, 10));

    /* A new login mints a fresh lease; the old id is never reused. */
    uint64_t new_lease = http_server_ws_lease_grant(&table, 2000);
    assert(new_lease != 0 && new_lease != old_lease);
    assert(!http_server_ws_lease_is_live(&table, old_lease, 10));

    /* Even if the old descriptor is reused by the new login, the queued event
     * carries the old lease/generation and cannot be delivered. */
    http_server_ws_subscription_t refreshed = {
        .fd = 3, .generation = 3, .lease_id = new_lease, .lease_expires_us = 2000,
    };
    assert(!http_server_ws_subscription_can_receive(&refreshed, 3, 1, old_lease, &table, 10));
    assert(http_server_ws_subscription_can_receive(&refreshed, 3, 3, new_lease, &table, 10));
}

static void test_event_time_expiry(void)
{
    http_server_ws_subscription_t subscription = {
        .fd = 5, .generation = 1, .lease_id = 42, .lease_expires_us = 100,
    };

    assert(!http_server_ws_subscription_expired(&subscription, 0));
    assert(!http_server_ws_subscription_expired(&subscription, 99));
    assert(http_server_ws_subscription_expired(&subscription, 100));
    assert(http_server_ws_subscription_expired(&subscription, 101));
    assert(http_server_ws_subscription_expired(NULL, 0));

    subscription.fd = -1;
    assert(http_server_ws_subscription_expired(&subscription, 0));
    subscription.fd = 5;
    subscription.lease_id = 0;
    assert(http_server_ws_subscription_expired(&subscription, 0));
}

int main(void)
{
    test_bounded_table();
    test_expiry_boundary();
    test_revocation();
    test_id_wrap_skips_zero_and_live_ids();
    test_subscription_delivery();
    test_relogin_and_scoped_revocation();
    test_event_time_expiry();
    puts("PASS: bounded WebSocket auth leases, expiry/logout revocation, "
         "stale queued events, FD reuse and reconnect generations");
    return 0;
}
