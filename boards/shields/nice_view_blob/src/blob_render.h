/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The panel is 160x68 and mounted upright, so everything is drawn as 68x160. */
#define BLOB_W 68
#define BLOB_H 160

enum blob_style { BLOB_STYLE_SOLID, BLOB_STYLE_OUTLINE, BLOB_STYLE_HALO };

enum blob_link {
    BLOB_LINK_CONNECTED,
    BLOB_LINK_LOST,
    BLOB_LINK_USB, /* Central half only. */
};

struct blob_view {
    bool central;
    enum blob_style style;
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

/* Draws one frame. Bit 0 of each byte is the pixel: 1 is lit. */
void blob_render(const struct blob_view *view, uint8_t frame[BLOB_H][BLOB_W]);
