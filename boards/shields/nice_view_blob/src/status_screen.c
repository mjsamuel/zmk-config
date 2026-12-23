/* SPDX-License-Identifier: MIT */

#include <stdio.h>
#include <string.h>

#include <lvgl.h>
#include <zephyr/kernel.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/display.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>

#include "blob_render.h"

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

/* The panel is wired sideways: its columns are the upright picture's rows, bottom first. */
#define PANEL_W BLOB_H
#define PANEL_H BLOB_W

/* Rows the blobs' floor moves per frame when a layer name appears or leaves. */
#define FLOOR_STEP 5

/* Starts the halves at different points, so that they never show the same picture. */
#define START_MS (IS_CENTRAL ? 97000 : 194000)

static lv_color_t panel[PANEL_W * PANEL_H];
static uint8_t frame[BLOB_H][BLOB_W];
static lv_obj_t *canvas;

/* Everything below is only touched from the display work queue. */
static struct blob_view view = {
    .central = IS_CENTRAL,
    .style = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE) ? BLOB_STYLE_OUTLINE
             : IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_HALO)  ? BLOB_STYLE_HALO
                                                             : BLOB_STYLE_SOLID,
    .link = BLOB_LINK_LOST,
    .time_ms = START_MS,
    .floor = BLOB_FLOOR,
};

static int16_t target_floor(void) { return view.word ? BLOB_FLOOR_WITH_WORD : BLOB_FLOOR; }

static void draw(void) {
    /* On this one-bit panel, LVGL's black is the bright state and its white is the dark one. */
    const lv_color_t lit =
        IS_ENABLED(CONFIG_NICE_VIEW_BLOB_LIGHT) ? lv_color_white() : lv_color_black();
    const lv_color_t unlit =
        IS_ENABLED(CONFIG_NICE_VIEW_BLOB_LIGHT) ? lv_color_black() : lv_color_white();

    blob_render(&view, frame);

    for (int y = 0; y < BLOB_H; y++) {
        for (int x = 0; x < BLOB_W; x++) {
            panel[x * PANEL_W + (PANEL_W - 1 - y)] = (frame[y][x] & 1) ? lit : unlit;
        }
    }
    lv_obj_invalidate(canvas);
}

/**
 * Animation
 **/

#if CONFIG_NICE_VIEW_BLOB_FPS > 0

#define FRAME_MS (1000 / CONFIG_NICE_VIEW_BLOB_FPS)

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
    draw();
}

#endif

/* Shows new status at once. While the blobs move, they glide to the new floor by themselves. */
static void refresh(void) {
#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    if (!moving) {
        view.floor = target_floor();
    }
#else
    view.floor = target_floor();
#endif
    draw();
}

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
    lv_obj_t *screen = lv_obj_create(NULL);

    canvas = lv_canvas_create(screen);
    lv_canvas_set_buffer(canvas, panel, PANEL_W, PANEL_H, LV_IMG_CF_TRUE_COLOR);
    lv_obj_align(canvas, LV_ALIGN_TOP_LEFT, 0, 0);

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
