/* SPDX-License-Identifier: MIT */

#include <stddef.h>
#include <string.h>

#include "blob_font.h"
#include "blob_render.h"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define MIN_OF(a, b) ((a) < (b) ? (a) : (b))
#define MAX_OF(a, b) ((a) > (b) ? (a) : (b))

/* Bit 1 of a frame byte marks blob interiors while the outline is traced. */
#define PIXEL 0x01
#define INSIDE 0x02

#define BLOB_TOP 18
#define WORD_TOP 146
#define LOW_BATTERY 20

/*
 * Metaballs. Each ball adds (1 - d^2 / R^2)^2 to every pixel within its reach R, and a pixel is lit
 * where the sum passes a threshold. The threshold is set so that a ball on its own shows as a
 * circle of its radius r, with R = 1.8 r. Positions are in 1/256 pixel, field values in 1/4096.
 */
#define FIELD_THRESHOLD 1958 /* (1 - 1 / 1.8^2)^2 */
#define HALO_DENSE (FIELD_THRESHOLD * 62 / 100)
#define HALO_SPARSE (FIELD_THRESHOLD * 30 / 100)

struct ball {
    uint16_t radius;             /* 1/256 pixel */
    uint8_t reach_x, reach_y;    /* Percent of the free space it wanders over. */
    uint32_t period_x, period_y; /* Milliseconds */
    uint16_t phase_x, phase_y;   /* 1/65536 turn */
};

static const struct ball balls[] = {
    {2432, 62, 44, 61000, 83000, 0, 11473},     {2176, 80, 52, 67000, 71000, 21904, 3129},
    {2048, 78, 58, 79000, 64000, 41721, 27119}, {1920, 92, 62, 64000, 89000, 12516, 45893},
    {1792, 88, 50, 71000, 58000, 55281, 36506}, {1664, 95, 88, 91000, 101000, 32334, 9387},
    {1408, 95, 94, 88000, 107000, 6258, 53195}, {1280, 97, 84, 101000, 92000, 50065, 20861},
};

struct placed_ball {
    int32_t x, y;  /* 1/256 pixel */
    int32_t reach; /* 1/256 pixel */
    int32_t scale; /* Turns a squared distance into a 1/4096 fraction of reach^2. */
};

static const int16_t quarter_sine[] = {
    0,     804,   1608,  2410,  3212,  4011,  4808,  5602,  6393,  7179,  7962,
    8739,  9512,  10278, 11039, 11793, 12539, 13279, 14010, 14732, 15446, 16151,
    16846, 17530, 18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594, 23170,
    23731, 24279, 24811, 25329, 25832, 26319, 26790, 27245, 27683, 28105, 28510,
    28898, 29268, 29621, 29956, 30273, 30571, 30852, 31113, 31356, 31580, 31785,
    31971, 32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757, 32767,
};

/* Sine of an angle in 1/65536 turn, scaled to +-32767. */
static int32_t sine(uint16_t angle) {
    uint32_t a = angle & 0x3fff;
    if (angle & 0x4000) {
        a = 0x4000 - a;
    }
    const uint32_t i = a >> 8;
    int32_t value = quarter_sine[i];
    if (i < COUNT(quarter_sine) - 1) {
        value += ((quarter_sine[i + 1] - value) * (int32_t)(a & 0xff)) / 256;
    }
    return (angle & 0x8000) ? -value : value;
}

static uint16_t turn(uint32_t time_ms, uint32_t period, uint16_t phase) {
    return (uint16_t)((((uint64_t)(time_ms % period)) << 16) / period + phase);
}

/* A slow swing with a faster, smaller one on top, so that no path looks like a plain loop. */
static int32_t drift(uint32_t time_ms, uint32_t period, uint32_t fast_percent, uint16_t phase,
                     uint16_t fast_phase) {
    const int32_t slow = sine(turn(time_ms, period, phase));
    const int32_t fast = sine(turn(time_ms, period * fast_percent / 100, fast_phase));
    return (slow * 4 + fast) / 5;
}

static void place_balls(const struct blob_view *view, struct placed_ball *placed) {
    const int32_t top = BLOB_TOP * 256;
    const int32_t height = view->floor * 256 - top;

    for (size_t i = 0; i < COUNT(balls); i++) {
        const struct ball *b = &balls[i];
        const int32_t dx = drift(view->time_ms, b->period_x, 43, b->phase_x, b->phase_y);
        const int32_t dy = drift(view->time_ms, b->period_y, 47, b->phase_y, b->phase_x);
        int32_t radius = b->radius;

        if (view->link == BLOB_LINK_LOST) {
            /* Smaller balls, each kept to its own spot in two staggered columns. */
            const int32_t eighths = (int32_t)(i / 2) * 2 + 1;
            const int32_t stagger = (i % 2) ? 16 : -16;
            radius = radius * 62 / 100 + 256;
            placed[i].x = ((i % 2) ? 49 : 19) * 256 + dx * 5 / 128;
            placed[i].y = top + height * (eighths * 50 + stagger) / 400 + dy * 5 / 128;
        } else {
            const int32_t room_x = (33 * 256 - radius) * b->reach_x / 100;
            const int32_t room_y = (height / 2 - radius) * b->reach_y / 100;
            placed[i].x = 34 * 256 + dx * room_x / 32768;
            placed[i].y = top + height / 2 + dy * room_y / 32768;
        }

        placed[i].reach = radius * 9 / 5;
        placed[i].scale = (4096 << 14) / ((placed[i].reach * placed[i].reach) >> 8);
    }
}

static void draw_blobs(const struct blob_view *view, uint8_t frame[BLOB_H][BLOB_W]) {
    struct placed_ball placed[COUNT(balls)];
    uint16_t field[BLOB_W];
    const int last_row = MIN_OF(view->floor + 2, BLOB_H - 1);

    place_balls(view, placed);

    for (int y = BLOB_TOP - 2; y <= last_row; y++) {
        memset(field, 0, sizeof(field));

        for (size_t i = 0; i < COUNT(balls); i++) {
            const struct placed_ball *p = &placed[i];
            const int32_t dy = y * 256 - p->y;
            if (dy <= -p->reach || dy >= p->reach) {
                continue;
            }
            const int first = MAX_OF((p->x - p->reach) / 256, 0);
            const int last = MIN_OF((p->x + p->reach) / 256, BLOB_W - 1);
            for (int x = first; x <= last; x++) {
                const int32_t dx = x * 256 - p->x;
                const int32_t fraction = (((dx * dx + dy * dy) >> 8) * p->scale) >> 14;
                if (fraction < 4096) {
                    field[x] += ((4096 - fraction) * (4096 - fraction)) >> 12;
                }
            }
        }

        for (int x = 0; x < BLOB_W; x++) {
            if (field[x] >= FIELD_THRESHOLD) {
                frame[y][x] = view->style == BLOB_STYLE_OUTLINE ? INSIDE : PIXEL;
            } else if (view->style == BLOB_STYLE_HALO) {
                const bool dense = field[x] > HALO_DENSE && (x + y) % 2 == 0;
                const bool sparse = field[x] > HALO_SPARSE && x % 2 == 0 && y % 2 == 0;
                frame[y][x] = (dense || sparse) ? PIXEL : 0;
            }
        }
    }
}

static bool inside(uint8_t frame[BLOB_H][BLOB_W], int x, int y) {
    return x >= 0 && y >= 0 && x < BLOB_W && y < BLOB_H && (frame[y][x] & INSIDE);
}

/* Lights the two pixels nearest the edge of every blob. */
static void trace_outlines(uint8_t frame[BLOB_H][BLOB_W]) {
    static const int8_t around[][2] = {{-2, 0}, {2, 0},  {0, -2}, {0, 2},
                                       {-1, -1}, {1, 1}, {-1, 1}, {1, -1}};

    for (int y = 0; y < BLOB_H; y++) {
        for (int x = 0; x < BLOB_W; x++) {
            if (!(frame[y][x] & INSIDE)) {
                continue;
            }
            for (size_t i = 0; i < COUNT(around); i++) {
                if (!inside(frame, x + around[i][0], y + around[i][1])) {
                    frame[y][x] |= PIXEL;
                    break;
                }
            }
        }
    }
}

static void set_pixel(uint8_t frame[BLOB_H][BLOB_W], int x, int y, bool lit) {
    if (x >= 0 && y >= 0 && x < BLOB_W && y < BLOB_H) {
        frame[y][x] = lit ? PIXEL : 0;
    }
}

static void fill(uint8_t frame[BLOB_H][BLOB_W], int x, int y, int w, int h, bool lit) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            set_pixel(frame, x + i, y + j, lit);
        }
    }
}

static void clip_corners(uint8_t frame[BLOB_H][BLOB_W], int x, int y, int w, int h) {
    set_pixel(frame, x, y, false);
    set_pixel(frame, x + w - 1, y, false);
    set_pixel(frame, x, y + h - 1, false);
    set_pixel(frame, x + w - 1, y + h - 1, false);
}

static void draw_glyph(uint8_t frame[BLOB_H][BLOB_W], int x, int y, const uint8_t *rows, int w,
                       int h, bool lit) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (rows[j] & (0x80 >> i)) {
                set_pixel(frame, x + i, y + j, lit);
            }
        }
    }
}

static void draw_battery(uint8_t frame[BLOB_H][BLOB_W], const struct blob_view *view) {
    const int level = MIN_OF(view->battery, 100);

    if (level <= LOW_BATTERY && !view->powered) {
        /* The number, cut out of a solid pill. */
        const int digits = level >= 10 ? 2 : 1;
        const int w = (digits + 1) * (SMALL_W + 1) + 5;
        int x = view->central ? 3 : BLOB_W - 3 - w;

        fill(frame, x, 3, w, 11, true);
        clip_corners(frame, x, 3, w, 11);
        x += 3;
        if (digits == 2) {
            draw_glyph(frame, x, 5, small_glyphs[level / 10], SMALL_W, SMALL_H, false);
            x += SMALL_W + 1;
        }
        draw_glyph(frame, x, 5, small_glyphs[level % 10], SMALL_W, SMALL_H, false);
        draw_glyph(frame, x + SMALL_W + 1, 5, small_glyphs[10], SMALL_W, SMALL_H, false);
        return;
    }

    const int x = view->central ? 3 : 45;
    fill(frame, x, 4, 18, 9, true);
    fill(frame, x + 1, 5, 16, 7, false);
    fill(frame, x + 18, 7, 2, 3, true);
    clip_corners(frame, x, 4, 18, 9);
    fill(frame, x + 2, 6, MAX_OF((14 * level + 50) / 100, 1), 5, true);
}

static void draw_dot(uint8_t frame[BLOB_H][BLOB_W], int cx, int cy, bool hollow) {
    for (int j = -3; j <= 3; j++) {
        for (int i = -3; i <= 3; i++) {
            const int d = i * i + j * j;
            if (d <= 11 && (!hollow || d >= 6)) {
                set_pixel(frame, cx + i, cy + j, true);
            }
        }
    }
}

static void draw_link(uint8_t frame[BLOB_H][BLOB_W], const struct blob_view *view) {
    const bool lost = view->link == BLOB_LINK_LOST;

    if (!view->central) {
        draw_dot(frame, 6, 8, lost);
        return;
    }

    if (view->link == BLOB_LINK_USB) {
        /* A plug: cable, body, then two prongs. */
        fill(frame, 43, 8, 5, 1, true);
        fill(frame, 48, 5, 10, 7, true);
        fill(frame, 58, 6, 7, 1, true);
        fill(frame, 58, 7, 2, 3, true);
        fill(frame, 58, 10, 7, 1, true);
        return;
    }

    int x = 36;
    for (int i = 0; i < 5; i++) {
        if (i == view->profile) {
            draw_dot(frame, x + 3, 8, lost);
            x += 10;
        } else {
            fill(frame, x, 7, 2, 2, true);
            x += 5;
        }
    }
}

static const struct big_glyph *find_glyph(char c) {
    if (c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
    }
    for (size_t i = 0; i < COUNT(big_glyphs); i++) {
        if (big_glyphs[i].c == c) {
            return &big_glyphs[i];
        }
    }
    return NULL;
}

/* Centred along the bottom. Characters that don't fit, or have no glyph, are left out. */
static void draw_word(uint8_t frame[BLOB_H][BLOB_W], const char *word) {
    const struct big_glyph *glyphs[BLOB_W / 4];
    size_t count = 0;
    int width = 0;
    int gap = 2;

    for (; *word && count < COUNT(glyphs); word++) {
        const struct big_glyph *g = find_glyph(*word);
        if (!g) {
            continue;
        }
        /* Long names close up to one pixel between letters before they are cut. */
        if (width + g->w + (int)count > BLOB_W - 4) {
            break;
        }
        glyphs[count++] = g;
        width += g->w;
    }
    if (!count) {
        return;
    }
    if (width + (int)(count - 1) * gap > BLOB_W - 4) {
        gap = 1;
    }

    int x = (BLOB_W - width - (int)(count - 1) * gap + 1) / 2;
    for (size_t i = 0; i < count; i++) {
        draw_glyph(frame, x, WORD_TOP, glyphs[i]->rows, glyphs[i]->w, BIG_H, true);
        x += glyphs[i]->w + gap;
    }
}

void blob_render(const struct blob_view *view, uint8_t frame[BLOB_H][BLOB_W]) {
    memset(frame, 0, BLOB_H * BLOB_W);

    draw_blobs(view, frame);
    if (view->style == BLOB_STYLE_OUTLINE) {
        trace_outlines(frame);
    }
    draw_battery(frame, view);
    draw_link(frame, view);
    if (view->word) {
        draw_word(frame, view->word);
    }
}
