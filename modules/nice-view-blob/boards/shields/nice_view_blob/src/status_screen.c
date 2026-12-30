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
#include <zmk/events/position_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>

#include "blob_render.h"
#include "blob_sync.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define IS_CENTRAL (!IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))

#if IS_CENTRAL
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/hid.h>
#include <zmk/keymap.h>
#else
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/split/bluetooth/peripheral.h>
#endif

#define SYNC IS_ENABLED(CONFIG_NICE_VIEW_BLOB_SYNC)

/* Unless they are in step, starts the halves at different points, so that they never look alike. */
#define START_MS (IS_CENTRAL || SYNC ? 97000 : 194000)

/* Everything below is only touched from the display work queue. */
static struct blob_view view = {
    .central = IS_CENTRAL,
    .style = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE) ? BLOB_STYLE_OUTLINE
             : IS_ENABLED(CONFIG_NICE_VIEW_BLOB_STYLE_HALO)  ? BLOB_STYLE_HALO
                                                             : BLOB_STYLE_SOLID,
    .symmetry = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_SYMMETRY_FOUR_WAY) ? BLOB_SYMMETRY_FOUR_WAY
                                                                    : BLOB_SYMMETRY_NONE,
    .link = BLOB_LINK_LOST,
    .status_link = BLOB_LINK_LOST,
    .battery_size = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_BATTERY_SIZE),
    .kick_percent = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_TYPING_STRONG)   ? 100
                    : IS_ENABLED(CONFIG_NICE_VIEW_BLOB_TYPING_GENTLE) ? 36
                                                                      : 0,
    .time_ms = START_MS,
};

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
static blob_picture clear;    /* What to clear for it first. */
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
            line[w] = (line[w] & ~clear[x][w]) | status[x][w];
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

static bool moving;
static uint32_t melt_left_ms; /* When idle, until the blobs stand still. */
static bool active; /* Whether the blobs should be moving, or else be on their way to rest. */

static void animate(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(animate_work, animate);

static void refresh(void);

#if SYNC && !IS_CENTRAL
static void count_silence(uint32_t ms);
#endif

/* Leaves the blobs where they are, once everything has been drawn. */
static void stop_moving(void) {
    moving = false;
    k_work_cancel_delayable(&animate_work);
    refresh();
}

/* Half as many frames show a small nudge or a ripple well enough. */
#define KEY_FRAME_MS (FRAME_MS < 60 ? FRAME_MS * 2 : FRAME_MS)

static void animate(struct k_work *work) {
    if (!moving) {
        return;
    }
    const enum blob_pace pace = blob_pace(&view);
    const uint32_t step = pace == BLOB_PACE_BRISK ? KEY_FRAME_MS : FRAME_MS;
    k_work_schedule_for_queue(zmk_display_work_q(), &animate_work, K_MSEC(step));

    view.time_ms += step;
    blob_advance(&view, step, &film);
#if SYNC && !IS_CENTRAL
    count_silence(step);
#endif

    if (view.resting || (view.asleep && !active)) {
        if (melt_left_ms > step) {
            melt_left_ms -= step;
        } else {
            stop_moving();
            return;
        }
    }
    /*
     * Slow drifting can change the screen a few lines at a time. Anything faster would show ragged
     * edges that way, so then all lines change together.
     */
    draw(pace != BLOB_PACE_SLOW);
}

#endif

static void show_status(struct k_work *work) {
    static bool started;

    if (!started) {
        /* Let LVGL draw its empty screen now, as it would otherwise do so over the blobs later. */
        lv_refr_now(NULL);
        started = true;
    }
    blob_draw_status(&view, status, clear);

#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    if (!moving) {
        blob_settle(&view);
    }
#else
    blob_settle(&view);
#endif
    if (!film.ready || film.version != view.version) {
        blob_advance(&view, FRAME_MS, &film);
    }
    draw(true);
}

static K_WORK_DEFINE(status_work, show_status);

/* Shows new status at once. Changes that come together are drawn together. */
static void refresh(void) { k_work_submit_to_queue(zmk_display_work_q(), &status_work); }

#if CONFIG_NICE_VIEW_BLOB_FPS > 0

static void start_moving(void) {
    if (!moving) {
        moving = true;
        k_work_schedule_for_queue(zmk_display_work_q(), &animate_work, K_MSEC(FRAME_MS));
    }
}

static void set_active(bool now_active) {
    active = now_active;
    if (IS_ENABLED(CONFIG_NICE_VIEW_BLOB_IDLE_DOT)) {
        blob_set_resting(&view, !active);
        /* Don't cut vanishing short, which takes longer. */
        melt_left_ms = view.asleep ? MAX(melt_left_ms, BLOB_MELT_MS) : BLOB_MELT_MS;
    }
    if (active) {
        start_moving();
    } else if (moving && !view.resting && !view.asleep) {
        stop_moving();
    }
}

#endif

/**
 * Falling asleep
 *
 * ZMK cuts the panel's power as soon as it says that it goes to sleep, so the blobs have to be gone
 * by then. Each half sleeps some time after its own last key, even while it follows the other.
 **/

#define SLEEP_LEAD_MS (BLOB_SLEEP_MS + 1000) /* ZMK checks once a second. */

#if IS_ENABLED(CONFIG_NICE_VIEW_BLOB_SLEEP) &&                                                     \
    CONFIG_ZMK_IDLE_SLEEP_TIMEOUT > CONFIG_ZMK_IDLE_TIMEOUT + SLEEP_LEAD_MS

static void fall_asleep(struct k_work *work) {
    if (view.powered) {
        return; /* ZMK stays awake on USB power. */
    }
    blob_set_asleep(&view, true);
    melt_left_ms = BLOB_SLEEP_MS;
    start_moving();
}

static K_WORK_DELAYABLE_DEFINE(sleep_work, fall_asleep);

/* From when this half goes idle. */
static void expect_sleep(void) {
    k_work_schedule_for_queue(
        zmk_display_work_q(), &sleep_work,
        K_MSEC(CONFIG_ZMK_IDLE_SLEEP_TIMEOUT - CONFIG_ZMK_IDLE_TIMEOUT - SLEEP_LEAD_MS));
}

static void wake_up(void) {
    k_work_cancel_delayable(&sleep_work);
    if (view.asleep) {
        blob_set_asleep(&view, false);
        melt_left_ms = BLOB_MELT_MS;
        start_moving();
    }
}

#else

static inline void expect_sleep(void) {}
static inline void wake_up(void) {}

#endif

/**
 * Keeping the halves in step
 *
 * The central half says where its blobs are and what they show, and the peripheral takes that over.
 * Everything else follows from the time, so a message is only needed when something changes. While
 * the blobs move, one is also sent every so often, because the two clocks run slightly apart.
 *
 * The peripheral only listens every so often to save power, 232 ms apart with ZMK's defaults. That
 * is how late a message can be, and nothing tells how late it was.
 **/

#if SYNC || IS_CENTRAL

#define NO_PROFILE 127

static uint8_t last_profile = NO_PROFILE; /* As the central half knows it. */

/* Stirs the blobs when another device is chosen, but not when first hearing which one is. */
static void use_profile(uint8_t profile) {
#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    if (IS_ENABLED(CONFIG_NICE_VIEW_BLOB_SWIRL) && active && last_profile != NO_PROFILE &&
        profile != NO_PROFILE && profile != last_profile) {
        blob_swirl(&view);
    }
#endif
    last_profile = profile;
}

#endif

#if SYNC && IS_CENTRAL

#define SYNC_PERIOD_MS 30000

/*
 * The shortest time between two messages. By then the last one has arrived, so that at most one is
 * ever waiting for the peripheral, and the radio's other buffers stay free for keys.
 */
#define SYNC_GAP_MS 250

/* From connecting until the peripheral can be expected to take messages. */
#define SYNC_SETTLE_MS 3000

static struct blob_sync_message sent;
static int64_t sent_at = -SYNC_GAP_MS;

static struct blob_sync_message sync_message(void) {
    return (struct blob_sync_message){
        .time_ms = view.time_ms,
        .seed = view.seed,
        .battery = view.battery,
        .link = view.link == BLOB_LINK_USB ? BLOB_LINK_CONNECTED : view.link,
        .active = active,
        .profile = last_profile,
    };
}

static void send_sync(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sync_work, send_sync);

static void send_sync(struct k_work *work) {
    sent = sync_message();
    sent_at = k_uptime_get();
    blob_sync_send(&sent);
    if (active) {
        k_work_schedule_for_queue(zmk_display_work_q(), &sync_work, K_MSEC(SYNC_PERIOD_MS));
    }
}

static void send_sync_soon(void) {
    const int64_t wait = sent_at + SYNC_GAP_MS - k_uptime_get();
    k_work_reschedule_for_queue(zmk_display_work_q(), &sync_work, K_MSEC(MAX(wait, 0)));
}

/* Tells the peripheral if there is anything new. */
static void share(void) {
    const struct blob_sync_message now = sync_message();

    if (now.seed != sent.seed || now.battery != sent.battery || now.link != sent.link ||
        now.active != sent.active || now.profile != sent.profile) {
        send_sync_soon();
    }
}

static void greet(struct k_work *work) { send_sync_soon(); }

static K_WORK_DELAYABLE_DEFINE(greet_work, greet);

void blob_sync_connected(void) {
    k_work_reschedule_for_queue(zmk_display_work_q(), &greet_work, K_MSEC(SYNC_SETTLE_MS));
}

#else

static void share(void) {}

#endif

#if SYNC && !IS_CENTRAL

/* A message can be this late, so being ahead of it by less doesn't mean being ahead. */
#define SYNC_LATE_MS 250

/* Three messages missed in a row. */
#define SYNC_SILENCE_MS 95000

K_MSGQ_DEFINE(sync_msgq, sizeof(struct blob_sync_message), 1, 4);

static bool following;      /* Showing what the central half does, rather than its own state. */
static bool own_active;     /* Whether this half's own keys are in use. */
static uint32_t silence_ms; /* Spent moving since the last message. */

static void stop_following(void) {
    if (!following) {
        return;
    }
    following = false;
    last_profile = NO_PROFILE; /* It may change unheard. */
    blob_set_link(&view, view.status_link);
    blob_set_battery(&view, view.status_battery);
    blob_set_seed(&view, 0);
    set_active(own_active);
}

/* Without this, a lost message could keep the blobs moving and drain the battery. */
static void count_silence(uint32_t ms) {
    silence_ms += ms;
    if (silence_ms > SYNC_SILENCE_MS) {
        stop_following();
    }
}

static void follow(struct k_work *work) {
    struct blob_sync_message message;

    if (k_msgq_get(&sync_msgq, &message, K_NO_WAIT) || view.status_link != BLOB_LINK_CONNECTED) {
        return;
    }
    following = true;
    silence_ms = 0;

    /* Once the central half's blobs stop, so does its clock, and then the time is exact. */
    const int32_t ahead = view.time_ms - message.time_ms;
    if (ahead < 0 || ahead > (message.active ? SYNC_LATE_MS : 0)) {
        blob_set_time(&view, message.time_ms);
    }
    blob_set_seed(&view, message.seed);
    blob_set_battery(&view, message.battery);
    blob_set_link(&view, message.link);
    if (message.active != active) {
        set_active(message.active);
    }
    use_profile(message.profile);
    if (!moving) {
        refresh();
    }
}

static K_WORK_DEFINE(follow_work, follow);

/* Runs on a Bluetooth thread. Only the latest message matters. */
void blob_sync_received(const struct blob_sync_message *message) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    while (k_msgq_put(&sync_msgq, message, K_NO_WAIT)) {
        k_msgq_purge(&sync_msgq);
    }
    k_work_submit_to_queue(zmk_display_work_q(), &follow_work);
}

#else

#define following false
static void stop_following(void) {}

#endif

#if CONFIG_NICE_VIEW_BLOB_FPS > 0

struct activity_state {
    bool active;
};

static struct activity_state activity_get_state(const zmk_event_t *eh) {
    return (struct activity_state){.active = zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE};
}

static void activity_update_cb(struct activity_state state) {
#if SYNC && !IS_CENTRAL
    own_active = state.active;
#endif
    if (state.active) {
        wake_up();
    } else {
        expect_sleep();
    }
    /* Its own keys wake a half at once, but the other half's keys can keep it from resting. */
    if (state.active || !following) {
        set_active(state.active);
    }
    share();
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_activity, struct activity_state, activity_update_cb,
                            activity_get_state)
ZMK_SUBSCRIPTION(blob_activity, zmk_activity_state_changed);

#endif

/**
 * Typing: each half feels its own keys
 **/

#define TYPING (CONFIG_NICE_VIEW_BLOB_FPS > 0 && !IS_ENABLED(CONFIG_NICE_VIEW_BLOB_TYPING_OFF))

#if TYPING

/* The next frame shows it, as keys keep the blobs moving. */
static void kick(struct k_work *work) { blob_kick(&view); }

static K_WORK_DEFINE(kick_work, kick);

static int blob_typing_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);

    if (ev && ev->state && ev->source == ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL &&
        zmk_display_is_initialized()) {
        k_work_submit_to_queue(zmk_display_work_q(), &kick_work);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(blob_typing, blob_typing_listener);
ZMK_SUBSCRIPTION(blob_typing, zmk_position_state_changed);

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
    view.status_battery = state.level;
    view.powered = state.powered;
#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    if (view.asleep && view.powered) {
        wake_up(); /* Plugged in just in time to stay awake. */
    }
#endif
    if (!following) {
        blob_set_battery(&view, state.level);
    }
    share();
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
        .link = zmk_ble_active_profile_is_connected() ? BLOB_LINK_CONNECTED
                : zmk_ble_active_profile_is_open()    ? BLOB_LINK_PAIRING
                                                      : BLOB_LINK_LOST,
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
    view.status_link = state.link;
    view.profile = state.profile;
#if IS_CENTRAL
    if (state.link != BLOB_LINK_USB) {
        use_profile(state.profile);
    }
#endif
    if (state.link != BLOB_LINK_CONNECTED) {
        stop_following();
    }
    if (!following) {
        blob_set_link(&view, state.link);
    }
    share();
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
    uint32_t seed;        /* 0 on the base layer. */
};

static struct layer_state layer_get_state(const zmk_event_t *eh) {
    struct layer_state state = {};
    const zmk_keymap_layer_index_t index = zmk_keymap_highest_layer_active();
    const zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(index);

    if (id != zmk_keymap_layer_default()) {
        state.seed = IS_ENABLED(CONFIG_NICE_VIEW_BLOB_LAYER_SEEDS) ? id + 1 : 0;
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
    blob_set_seed(&view, state.seed);
    share();
    refresh();
}

ZMK_DISPLAY_WIDGET_LISTENER(blob_layer, struct layer_state, layer_update_cb, layer_get_state)
ZMK_SUBSCRIPTION(blob_layer, zmk_layer_state_changed);

/**
 * Held modifiers, central half only
 **/

#if IS_ENABLED(CONFIG_NICE_VIEW_BLOB_MODIFIERS)

/* Runs after the key has been handled, so ZMK's own count is up to date by then. */
static void show_modifiers(struct k_work *work) {
    const zmk_mod_flags_t held = zmk_hid_get_explicit_mods();
    const uint8_t modifiers = ((held & (MOD_LSFT | MOD_RSFT)) ? BLOB_SHIFT : 0) |
                              ((held & (MOD_LCTL | MOD_RCTL)) ? BLOB_CONTROL : 0) |
                              ((held & (MOD_LALT | MOD_RALT)) ? BLOB_OPTION : 0) |
                              ((held & (MOD_LGUI | MOD_RGUI)) ? BLOB_COMMAND : 0);

    if (modifiers != view.modifiers) {
        view.modifiers = modifiers;
        refresh();
    }
}

static K_WORK_DEFINE(modifiers_work, show_modifiers);

static int blob_modifiers_listener(const zmk_event_t *eh) {
    const struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);

    if (ev && (is_mod(ev->usage_page, ev->keycode) || ev->explicit_modifiers) &&
        zmk_display_is_initialized()) {
        k_work_submit_to_queue(zmk_display_work_q(), &modifiers_work);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(blob_modifiers, blob_modifiers_listener);
ZMK_SUBSCRIPTION(blob_modifiers, zmk_keycode_state_changed);

#endif

#endif

lv_obj_t *zmk_display_status_screen() {
    /* Stays empty: ZMK needs a screen to load, and the blobs are drawn past it. */
    lv_obj_t *screen = lv_obj_create(NULL);

#if CONFIG_NICE_VIEW_BLOB_FPS > 0
    if (IS_ENABLED(CONFIG_NICE_VIEW_BLOB_DROP)) {
        blob_drop(&view);
    }
#endif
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
