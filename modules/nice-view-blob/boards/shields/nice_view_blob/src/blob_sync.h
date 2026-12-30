/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/* What the peripheral half needs to know to show the same blobs as the central half. */
struct blob_sync_message {
    uint32_t time_ms; /* The fields are those of struct blob_view. */
    uint8_t seed;
    uint8_t battery;
    uint8_t link;
    uint8_t profile; /* The last Bluetooth profile in use. Up to 127. */
    bool active;     /* Moving, rather than at rest or on the way there. */
};

/* Central half: sends a message to every connected peripheral. It is lost if there are none. */
void blob_sync_send(const struct blob_sync_message *message);

/* Central half: called on a Bluetooth thread when a peripheral has connected. */
void blob_sync_connected(void);

/* Peripheral half: called on a Bluetooth thread with each message. */
void blob_sync_received(const struct blob_sync_message *message);
