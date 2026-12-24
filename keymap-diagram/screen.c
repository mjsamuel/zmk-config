/* SPDX-License-Identifier: MIT */

/*
 * Runs the nice!view's own drawing code on a computer, so that the diagram shows what the screens
 * do. Give it which half (left or right), the layer's index and its name. It prints the picture as
 * rows of 0 and 1.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blob_render.h"

/* A moment at which the blobs look good and keep clear of the layer name. */
#define MOMENT_MS 73000

int main(int argc, char **argv) {
    static struct blob_film film;
    static blob_picture status, clear;

    if (argc != 4) {
        fprintf(stderr, "usage: screen left|right LAYER_INDEX LAYER_NAME\n");
        return 1;
    }
    const bool left = !strcmp(argv[1], "left");
    const int layer = atoi(argv[2]);

    const struct blob_view view = {
        .central = left,
        .style = BLOB_STYLE_SOLID,
        .symmetry = BLOB_SYMMETRY_FOUR_WAY,
        .link = BLOB_LINK_CONNECTED,
        .status_link = BLOB_LINK_CONNECTED,
        .battery = 100,
        .status_battery = 100,
        /* As in status_screen.c: the base layer has no name, and the others their own blobs. */
        .word = left && layer ? argv[3] : NULL,
        .seed = layer ? layer + 1 : 0,
        .time_ms = MOMENT_MS,
    };
    blob_draw_status(&view, status, clear);
    blob_advance(&view, 41, &film);

    static uint32_t columns[BLOB_W][BLOB_COLUMN_WORDS];
    for (int x = 0; x < BLOB_W; x++) {
        blob_read_column(&view, &film, x, columns[x]);
    }
    for (int y = 0; y < BLOB_H; y++) {
        const int bit = BLOB_H - 1 - y, word = bit / 32;
        for (int x = 0; x < BLOB_W; x++) {
            const uint32_t lit = (columns[x][word] & ~clear[x][word]) | status[x][word];
            putchar((lit >> (bit % 32)) & 1 ? '1' : '0');
        }
        putchar('\n');
    }
    return 0;
}
