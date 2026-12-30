/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The panel is 160x68 and mounted upright, so everything is drawn as 68x160. */
#define BLOB_W 68
#define BLOB_H 160

/*
 * Pictures are kept the way the panel takes them, one bit per pixel. Each of its lines is a column
 * of the upright picture, read from the bottom up: row y is bit BLOB_H - 1 - y, and 1 is lit.
 */
#define BLOB_COLUMN_WORDS (BLOB_H / 32)

typedef uint32_t blob_picture[BLOB_W][BLOB_COLUMN_WORDS];

enum blob_style { BLOB_STYLE_SOLID, BLOB_STYLE_OUTLINE, BLOB_STYLE_HALO };

enum blob_symmetry {
    BLOB_SYMMETRY_NONE,
    BLOB_SYMMETRY_FOUR_WAY, /* Mirrored left to right and top to bottom. */
};

enum blob_link {
    BLOB_LINK_CONNECTED,
    BLOB_LINK_LOST,    /* Looking for a paired device, or for the other half. */
    BLOB_LINK_PAIRING, /* The active profile has no host yet. Central half only. */
    BLOB_LINK_USB,     /* Central half only. */
};

#define BLOB_MAX_BALLS 8

/* Movements in progress, on top of the drift. Times are values of blob_view.time_ms. */
struct blob_motion {
    uint8_t kicked; /* Bit i: ball i was knocked at kick_ms[i]. */
    uint8_t next_kick;
    bool gliding;      /* From another seed's positions. */
    bool link_moving;  /* Since the link changed. */
    bool rest_moving;  /* Since the blobs were told to converge, or to come back. */
    bool sleep_moving; /* Since they were told to vanish, or to come back. */
    bool swirling, dropping;
    uint32_t kick_ms[BLOB_MAX_BALLS];
    uint32_t glide_ms, link_ms, rest_ms, sleep_ms, swirl_ms, drop_ms;
    int32_t from_x[BLOB_MAX_BALLS], from_y[BLOB_MAX_BALLS];
    int32_t ripples_from, hollow_from, rest_from, sleep_from; /* How far along then, in 1/256. */
};

/* Modifiers, as bits of blob_view.modifiers. */
#define BLOB_SHIFT 1
#define BLOB_CONTROL 2
#define BLOB_OPTION 4
#define BLOB_COMMAND 8

struct blob_view {
    bool central;
    enum blob_style style;
    enum blob_symmetry symmetry;
    enum blob_link link; /* What the blobs show. Change with blob_set_link(). */
    uint8_t battery;     /* What the blobs show, in percent. Change with blob_set_battery(). */
    bool battery_size;   /* Shrink the blobs as the battery empties. */
    enum blob_link status_link; /* What the top row shows. */
    uint8_t status_battery;     /* The same, in percent. */
    uint8_t profile;            /* Active Bluetooth profile, 0 to 4. Central half only. */
    bool powered;               /* On USB power, which puts a bolt in the battery. */
    uint8_t modifiers;          /* Held ones. Central half only. */
    uint8_t kick_percent;       /* How far a key knocks the blobs. 0 for not at all. */
    const char *word;           /* Layer name, or NULL for none. */
    uint32_t time_ms;           /* Position along the blobs' paths. Jump with blob_set_time(). */
    uint32_t seed;              /* Picks an arrangement. Change with blob_set_seed(). */
    bool resting;               /* Converged into one dot. Change with blob_set_resting(). */
    bool asleep;                /* Shrunk to nothing. Change with blob_set_asleep(). */
    struct blob_motion motion;
    uint32_t version; /* Goes up when frames worked out ahead no longer hold. */
};

/* Knocks a few blobs outwards. */
void blob_kick(struct blob_view *view);

/* Has the blobs glide over to another arrangement. */
void blob_set_seed(struct blob_view *view, uint32_t seed);

/* Has the blobs hollow out, turn into ripples, or go back to normal. */
void blob_set_link(struct blob_view *view, enum blob_link link);

/* Sets how full a battery the blobs show. */
void blob_set_battery(struct blob_view *view, uint8_t battery);

/* Moves the blobs to another point on their paths. They glide there if it would show. */
void blob_set_time(struct blob_view *view, uint32_t time_ms);

/* Has the blobs converge into one dot, which takes BLOB_MELT_MS, or burst apart again. */
#define BLOB_MELT_MS 1300
void blob_set_resting(struct blob_view *view, bool resting);

/* Has the blobs shrink to a point and vanish, which takes BLOB_SLEEP_MS, or burst out again. */
#define BLOB_SLEEP_MS 2600
void blob_set_asleep(struct blob_view *view, bool asleep);

/* Stirs the blobs around the middle, back to where they were. */
void blob_swirl(struct blob_view *view);

/* Has drops fall in, splash and split into the blobs. */
void blob_drop(struct blob_view *view);

enum blob_pace {
    BLOB_PACE_SLOW,  /* Only drifting. */
    BLOB_PACE_BRISK, /* Settling after a key, or sending out ripples. */
    BLOB_PACE_FAST,  /* On the way somewhere else. */
};

/* How fast the blobs are moving right now. */
enum blob_pace blob_pace(const struct blob_view *view);

/* Ends all such movements at once, for when the blobs stand still. */
void blob_settle(struct blob_view *view);

/*
 * Draws the parts that stay put: battery, connection, layer name and modifiers. The second picture
 * marks what to clear below them first, so that they can be read over a blob.
 */
void blob_draw_status(const struct blob_view *view, blob_picture picture, blob_picture clear);

/* How many frames are worked out together. A power of two, up to 4. */
#define BLOB_AHEAD 4

/* The blobs, with a few frames worked out ahead of time. All zero to start with. */
struct blob_film {
    blob_picture frames[BLOB_AHEAD + 1]; /* The first is the end of the stretch before. */
    uint8_t changes[BLOB_W];             /* Bit i: the column differs between frames i - 1 and i. */
    uint32_t time_ms;                    /* Of the first frame. */
    uint32_t step_ms;
    uint32_t version;
    uint8_t at; /* The frame to show. */
    bool ready;
};

/*
 * Moves the film on to the view's time. Cheap if that is one step after the last call and nothing
 * else about the blobs has changed. Otherwise it starts again from there, and returns false.
 */
bool blob_advance(const struct blob_view *view, uint32_t step_ms, struct blob_film *film);

/* Whether the last step changed a column. */
bool blob_column_changed(const struct blob_view *view, const struct blob_film *film, int x);

/* Reads one column of the frame to show, without the status. */
void blob_read_column(const struct blob_view *view, const struct blob_film *film, int x,
                      uint32_t *column);
