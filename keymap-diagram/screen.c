/* SPDX-License-Identifier: MIT */

/*
 * Runs the nice!view's own drawing code on a computer, so that the diagram shows what the screens
 * do. Pictures are printed as rows of 0 and 1, with an empty line after each.
 *
 *     screen left|right LAYER_INDEX LAYER_NAME    One half's screen.
 *     screen film                                 Frames of the blobs, for a loop, without the top
 *                                                 row. They are the same on both halves.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blob_render.h"

/* A moment at which the blobs look good and keep clear of the layer name. */
#define MOMENT_MS 73000

/*
 * The film starts and ends at rest, so that it loops without a jump. In between, the blobs burst
 * apart and melt together as fast as they really do, but drift faster, or little would happen.
 */
#define FILM_FRAMES 96
#define FILM_FRAME_MS 83 /* As in draw.py. */
#define FILM_BURST 5
#define FILM_MELT 74
#define FILM_DRIFT_SPEED 3

static void print_picture(const struct blob_view *view, const blob_picture status,
                          const blob_picture clear) {
    static struct blob_film film;
    static blob_picture picture;

    memset(&film, 0, sizeof(film));
    blob_advance(view, FILM_FRAME_MS, &film);
    for (int x = 0; x < BLOB_W; x++) {
        blob_read_column(view, &film, x, picture[x]);
    }
    for (int y = 0; y < BLOB_H; y++) {
        const int bit = BLOB_H - 1 - y, word = bit / 32;
        for (int x = 0; x < BLOB_W; x++) {
            const uint32_t lit = (picture[x][word] & ~clear[x][word]) | status[x][word];
            putchar((lit >> (bit % 32)) & 1 ? '1' : '0');
        }
        putchar('\n');
    }
    putchar('\n');
}

static void print_film(struct blob_view *view) {
    static const blob_picture none;

    view->resting = true;
    for (int i = 0; i < FILM_FRAMES; i++) {
        if (i == FILM_BURST) {
            blob_set_resting(view, false);
        } else if (i == FILM_MELT) {
            blob_set_resting(view, true);
        }
        print_picture(view, none, none);
        view->time_ms += FILM_FRAME_MS;
        /* Moves the drift along, but not the movements in progress. */
        blob_set_time(view, view->time_ms + (FILM_DRIFT_SPEED - 1) * FILM_FRAME_MS);
    }
}

int main(int argc, char **argv) {
    static blob_picture status, clear;
    struct blob_view view = {
        .central = true,
        .style = BLOB_STYLE_SOLID,
        .symmetry = BLOB_SYMMETRY_FOUR_WAY,
        .link = BLOB_LINK_CONNECTED,
        .status_link = BLOB_LINK_CONNECTED,
        .battery = 100,
        .status_battery = 100,
        .time_ms = MOMENT_MS,
    };

    if (argc == 2 && !strcmp(argv[1], "film")) {
        print_film(&view);
        return 0;
    }
    if (argc != 4) {
        fprintf(stderr, "usage: screen left|right LAYER_INDEX LAYER_NAME\n       screen film\n");
        return 1;
    }

    const int layer = atoi(argv[2]);
    view.central = !strcmp(argv[1], "left");
    /* As in status_screen.c: the base layer has no name, and the others their own blobs. */
    view.word = view.central && layer ? argv[3] : NULL;
    view.seed = layer ? layer + 1 : 0;
    blob_draw_status(&view, status, clear);
    print_picture(&view, status, clear);
    return 0;
}
