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
    BLOB_LINK_LOST,
    BLOB_LINK_USB, /* Central half only. */
};

struct blob_view {
    bool central;
    enum blob_style style;
    enum blob_symmetry symmetry;
    enum blob_link link;
    uint8_t profile;     /* Active Bluetooth profile, 0 to 4. Central half only. */
    uint8_t battery;     /* Percent. */
    bool powered;        /* On USB power, which hides the low battery warning. */
    const char *word;    /* Layer name, or NULL for none. */
    uint32_t time_ms;    /* Position along the blobs' paths. */
    int16_t floor;       /* Lowest row the blobs may use. */
};

#define BLOB_FLOOR 156           /* Whole screen. */
#define BLOB_FLOOR_WITH_WORD 139 /* Room for the layer name. */

/* Draws the parts that stay put: battery, connection and layer name. */
void blob_draw_status(const struct blob_view *view, blob_picture picture);

/* How many frames are worked out together. A power of two, up to 4. */
#define BLOB_AHEAD 4

/* The blobs, with a few frames worked out ahead of time. All zero to start with. */
struct blob_film {
    blob_picture frames[BLOB_AHEAD + 1]; /* The first is the end of the stretch before. */
    uint8_t changes[BLOB_W]; /* Bit i: the column differs between frames i - 1 and i. */
    uint32_t time_ms;        /* Of the first frame. */
    uint32_t step_ms;
    int16_t floor;
    enum blob_link link;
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
