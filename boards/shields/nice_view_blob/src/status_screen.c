/* SPDX-License-Identifier: MIT */

#include <stdio.h>
#include <string.h>

#include <lvgl.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/display.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>

#include "blob_render.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define IS_CENTRAL (!IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))

#if IS_CENTRAL
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/keymap.h>
#else
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/split/bluetooth/peripheral.h>
#endif

/* How fast the blobs' floor moves when a layer name appears or leaves, in rows per second. */
#define FLOOR_SPEED 20

/* Starts the halves at different points, so that they never show the same picture. */
#define START_MS (IS_CENTRAL ? 97000 : 194000)

/* Everything below is only touched from the display work queue. */
static struct blob_view view = {
    .central = IS_CENTRAL,
    .style = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE) ? BLOB_STYLE_OUTLINE
             : IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_HALO)  ? BLOB_STYLE_HALO
                                                             : BLOB_STYLE_SOLID,
    .symmetry = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_SYMMETRY_FOUR_WAY) ? BLOB_SYMMETRY_FOUR_WAY
                                                                    : BLOB_SYMMETRY_NONE,
    .link = BLOB_LINK_LOST,
    .time_ms = START_MS,
    .floor = BLOB_FLOOR,
};

static int16_t target_floor(void) { return view.word ? BLOB_FLOOR_WITH_WORD : BLOB_FLOOR; }

/**
 * Panel
 *
 * Pictures go straight to the panel. LVGL would redraw all 10,880 pixels one by one and send every
 * line of them, while from one frame to the next only a few lines change. The panel takes any set
 * of lines in one transfer, so the processor can sleep until all of them are out.
 **/

#define PANEL_NODE DT_CHOSEN(zephyr_display)
#define PANEL_WRITE 0x01
#define LINE_BYTES (BLOB_H / 8)

BUILD_ASSERT(DT_NODE_HAS_COMPAT(PANEL_NODE, sharp_ls0xx), "The blobs need a nice!view");
BUILD_ASSERT(DT_PROP(PANEL_NODE, width) == BLOB_H && DT_PROP(PANEL_NODE, height) == BLOB_W,
             "The blobs need a 160x68 panel");

static const struct spi_dt_spec panel =
    SPI_DT_SPEC_GET(PANEL_NODE, SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_LSB, 0);

/* The command, then the number, pixels and a spare byte for each line, then one more spare. */
static uint8_t transfer[1 + BLOB_W * (LINE_BYTES + 2) + 1];

static struct blob_film film; /* The blobs. */
static blob_picture status;   /* What goes over them. */
static blob_picture shown;    /* What the panel holds, if valid. */
static bool shown_valid;

#if CONFIG_NICE_VIEW_BLOB_FPS > 0
#define FRAME_MS (1000 / CONFIG_NICE_VIEW_BLOB_FPS)
#else
#define FRAME_MS 0
#endif

/*
 * Shows the film's current frame. Unless told to send everything at once, a line that changes waits
 * for one more frame, so that two changes in a row go out as one. That is too short to see, and it
 * keeps high frame rates from sending more than low ones do.
 */
static void draw(bool everything) {
    static bool waiting[BLOB_W];
    size_t length = 0;

    everything |= !shown_valid;
    transfer[length++] = PANEL_WRITE;
    for (int x = 0; x < BLOB_W; x++) {
        uint32_t line[BLOB_COLUMN_WORDS];
        bool changed = !shown_valid;

        if (!everything && !waiting[x]) {
            waiting[x] = blob_column_changed(&view, &film, x);
            continue;
        }
        waiting[x] = false;

        blob_read_column(&view, &film, x, line);
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            line[w] |= status[x][w];
            changed |= line[w] != shown[x][w];
        }
        if (!changed) {
            continue;
        }

        transfer[length++] = x + 1;
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            shown[x][w] = line[w];
            sys_put_le32(IS_ENABLED(CONFIG_NICE_VIEW_BLOB_LIGHT) ? ~line[w] : line[w],
                         &transfer[length]);
            length += sizeof(uint32_t);
        }
        transfer[length++] = 0;
    }
    if (length == 1) {
        return;
    }
    transfer[length++] = 0;

    const struct spi_buf buffer = {.buf = transfer, .len = length};
    const struct spi_buf_set buffers = {.buffers = &buffer, .count = 1};
    const int err = spi_write_dt(&panel, &buffers);
    if (err) {
        LOG_WRN("Failed to update the panel: %d", err);
    }
    shown_valid = !err; /* After a failure, send every line next time. */
}

/**
 * Animation
 **/

#if CONFIG_NICE_VIEW_BLOB_FPS > 0

#define FLOOR_STEP DIV_ROUND_UP(FLOOR_SPEED, CONFIG_NICE_VIEW_BLOB_FPS)

static bool moving;

static void animate(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(animate_work, animate);

static void animate(struct k_work *work) {
    if (!moving) {
        return;
    }
    k_work_schedule_for_queue(zmk_display_work_q(), &animate_work, K_MSEC(FRAME_MS));

    const int16_t target = target_floor();
    if (view.floor < target) {
        view.floor = MIN(view.floor + FLOOR_STEP, target);
    } else {
        view.floor = MAX(view.floor - FLOOR_STEP, target);
    }
    view.time_ms += FRAME_MS;
    blob_advance(&view, FRAME_MS, &film);
    draw(false);
}

#endif

static void show_status(struct k_work *work) {
    static bool started;

    if (!started) {
        /* Let LVGL draw its empty screen now, as it would otherwise do so over the blobs later. */
        lv_refr_now(NULL);
        started = true;
    }
    blob_draw_status(&view, status);

#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    /* While the blobs move, they glide to the new floor by themselves. */
    if (!moving) {
        view.floor = target_floor();
    }
#else
    view.floor = target_floor();
#endif
    if (!film.ready || film.floor != view.floor || film.link != view.link) {
        blob_advance(&view, FRAME_MS, &film);
    }
    draw(true);
}

static K_WORK_DEFINE(status_work, show_status);

/* Shows new status at once. Changes that come together are drawn together. */
static void refresh(void) { k_work_submit_to_queue(zmk_display_work_q(), &status_work); }

#if CONFIG_NICE_VIEW_BLOB_FPS > 0

struct activity_state {
    bool active;
};

static struct activity_state activity_get_state(const zmk_event_t *eh) {
    return (struct activity_state){.active = zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE};
}

static void activity_update_cb(struct activity_state state) {
    if (state.active == moving) {
        return;
    }
    moving = state.active;
    if (moving) {
        k_work_schedule_for_queue(zmk_display_work_q(), &animate_work, K_MSEC(FRAME_MS));
    } else {
        k_work_cancel_delayable(&animate_work);
        refresh();
    }
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_activity, struct activity_state, activity_update_cb,
                            activity_get_state)
ZMK_SUBSCRIPTION(blob_activity, zmk_activity_state_changed);

#endif

/**
 * Battery
 **/

struct battery_state {
    uint8_t level;
    bool powered;
};

static struct battery_state battery_get_state(const zmk_event_t *eh) {
    return (struct battery_state){
        .level = zmk_battery_state_of_charge(),
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
        .powered = zmk_usb_is_powered(),
#endif
    };
}

static void battery_update_cb(struct battery_state state) {
    view.battery = state.level;
    view.powered = state.powered;
    refresh();
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_battery, struct battery_state, battery_update_cb,
                            battery_get_state)
ZMK_SUBSCRIPTION(blob_battery, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(blob_battery, zmk_usb_conn_state_changed);
#endif

/**
 * Connection: to the host on the central half, to the other half on the peripheral
 **/

struct link_state {
    enum blob_link link;
    uint8_t profile;
};

static struct link_state link_get_state(const zmk_event_t *eh) {
#if IS_CENTRAL
    if (zmk_endpoints_selected().transport == ZMK_TRANSPORT_USB) {
        return (struct link_state){.link = BLOB_LINK_USB};
    }
#if IS_ENABLED(CONFIG_ZMK_BLE)
    return (struct link_state){
        .link = zmk_ble_active_profile_is_connected() ? BLOB_LINK_CONNECTED : BLOB_LINK_LOST,
        .profile = zmk_ble_active_profile_index(),
    };
#else
    return (struct link_state){.link = BLOB_LINK_LOST};
#endif
#else
    return (struct link_state){
        .link = zmk_split_bt_peripheral_is_connected() ? BLOB_LINK_CONNECTED : BLOB_LINK_LOST,
    };
#endif
}

static void link_update_cb(struct link_state state) {
    view.link = state.link;
    view.profile = state.profile;
    refresh();
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_link, struct link_state, link_update_cb, link_get_state)
#if IS_CENTRAL
ZMK_SUBSCRIPTION(blob_link, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(blob_link, zmk_ble_active_profile_changed);
#endif
#else
ZMK_SUBSCRIPTION(blob_link, zmk_split_peripheral_status_changed);
#endif

/**
 * Layer name, central half only
 **/

#if IS_CENTRAL

#define WORD_SIZE 24

struct layer_state {
    char name[WORD_SIZE]; /* Empty on the base layer. */
};

static struct layer_state layer_get_state(const zmk_event_t *eh) {
    struct layer_state state = {};
    const zmk_keymap_layer_index_t index = zmk_keymap_highest_layer_active();
    const zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(index);

    if (id != zmk_keymap_layer_default()) {
        const char *name = zmk_keymap_layer_name(id);
        if (name && *name) {
            strncpy(state.name, name, sizeof(state.name) - 1);
        } else {
            snprintf(state.name, sizeof(state.name), "LAYER %u", index);
        }
    }
    return state;
}

static void layer_update_cb(struct layer_state state) {
    static char word[WORD_SIZE];

    memcpy(word, state.name, sizeof(word));
    view.word = word[0] ? word : NULL;
    refresh();
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_layer, struct layer_state, layer_update_cb, layer_get_state)
ZMK_SUBSCRIPTION(blob_layer, zmk_layer_state_changed);

#endif

lv_obj_t *zmk_display_status_screen() {
    /* Stays empty: ZMK needs a screen to load, and the blobs are drawn past it. */
    lv_obj_t *screen = lv_obj_create(NULL);

    blob_battery_init();
    blob_link_init();
#if IS_CENTRAL
    blob_layer_init();
#endif
#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    blob_activity_init();
#endif

    return screen;
}
