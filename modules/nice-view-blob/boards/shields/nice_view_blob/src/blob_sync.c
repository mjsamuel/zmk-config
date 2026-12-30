/* SPDX-License-Identifier: MIT */

/*
 * Carries messages from the central half to the peripheral. ZMK can already have a peripheral run a
 * behavior with two parameters, so the message travels as those. No key is bound to the behavior,
 * and running it doesn't count as activity, so it never keeps a half awake.
 */

#include <zephyr/device.h>
#include <zephyr/kernel.h>

#include <zmk/behavior.h>

#include "blob_sync.h"

/* ZMK sends up to 8 characters of a name. */
#define BEHAVIOR_NAME "blobsync"

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

#include <zephyr/bluetooth/conn.h>

#include <zmk/split/central.h>

void blob_sync_send(const struct blob_sync_message *message) {
    struct zmk_behavior_binding binding = {
        .behavior_dev = BEHAVIOR_NAME,
        .param1 = message->time_ms,
        .param2 = message->seed | message->battery << 8 | message->link << 16 |
                  (uint32_t)message->active << 24 | (uint32_t)message->profile << 25,
    };
    const struct zmk_behavior_binding_event event = {};

    for (int i = 0; i < ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT; i++) {
        zmk_split_central_invoke_behavior(i, &binding, event, true);
    }
}

static void connected(struct bt_conn *conn, uint8_t err) {
    struct bt_conn_info info;

    /* Towards a host, this half is a Bluetooth peripheral itself. */
    if (!err && !bt_conn_get_info(conn, &info) && info.role == BT_CONN_ROLE_CENTRAL) {
        blob_sync_connected();
    }
}

BT_CONN_CB_DEFINE(blob_sync_callbacks) = {.connected = connected};

#else

#include <drivers/behavior.h>

static int receive(struct zmk_behavior_binding *binding, struct zmk_behavior_binding_event event) {
    const struct blob_sync_message message = {
        .time_ms = binding->param1,
        .seed = binding->param2,
        .battery = binding->param2 >> 8,
        .link = binding->param2 >> 16,
        .active = (binding->param2 >> 24) & 1,
        .profile = binding->param2 >> 25,
    };

    blob_sync_received(&message);
    return 0;
}

static const struct behavior_driver_api behavior_api = {.binding_pressed = receive};

/* Defined here rather than in the devicetree, so that it only exists with syncing turned on. */
DEVICE_DEFINE(blob_sync, BEHAVIOR_NAME, NULL, NULL, NULL, NULL, POST_KERNEL,
              CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &behavior_api);

static const STRUCT_SECTION_ITERABLE(zmk_behavior_ref, blob_sync_ref) = {
    .device = DEVICE_GET(blob_sync),
};

#endif
