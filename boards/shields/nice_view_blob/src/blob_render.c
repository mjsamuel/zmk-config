/* SPDX-License-Identifier: MIT */

#include <stddef.h>
#include <string.h>

#include "blob_font.h"
#include "blob_render.h"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define MIN_OF(a, b) ((a) < (b) ? (a) : (b))
#define MAX_OF(a, b) ((a) > (b) ? (a) : (b))

#define BLOB_TOP 18
#define WORD_TOP 146
#define LOW_BATTERY 20

/*
 * Metaballs. Each ball adds (1 - d^2 / R^2)^2 to every pixel within its reach R, and a pixel is lit
 * where the sum passes a threshold. The threshold is set so that a ball on its own shows as a
 * circle of its radius r, with R = 1.8 r. Positions are in 1/256 pixel, field values in 1/4096.
 */
struct level {
    int32_t threshold; /* Field value that lights a pixel. */
    int32_t core;      /* Where a ball on its own reaches it: d^2 / R^2, in 1/4096. */
};

static const struct level blob_level = {1958, 1264}; /* (1 - 1 / 1.8^2)^2 */
static const struct level halo_dense = {1213, 1866}; /* 62% of that */
static const struct level halo_sparse = {587, 2545}; /* 30% of that */

struct ball {
    uint16_t radius;             /* 1/256 pixel */
    uint8_t reach_x, reach_y;    /* Percent of the free space it wanders over. */
    uint32_t period_x, period_y; /* Milliseconds */
    uint16_t phase_x, phase_y;   /* 1/65536 turn */
};

static const struct ball free_balls[] = {
    {2432, 62, 44, 61000, 83000, 0, 11473},     {2176, 80, 52, 67000, 71000, 21904, 3129},
    {2048, 78, 58, 79000, 64000, 41721, 27119}, {1920, 92, 62, 64000, 89000, 12516, 45893},
    {1792, 88, 50, 71000, 58000, 55281, 36506}, {1664, 95, 88, 91000, 101000, 32334, 9387},
    {1408, 95, 94, 88000, 107000, 6258, 53195}, {1280, 97, 84, 101000, 92000, 50065, 20861},
};

/* Each is drawn with its reflections. One that never leaves a mirror line has none across it. */
static const struct ball four_way_balls[] = {
    {2048, 72, 46, 79000, 97000, 6258, 14603},
    {1664, 95, 80, 89000, 107000, 27119, 37549},
    {1152, 90, 97, 101000, 83000, 47980, 4172},
    {2048, 0, 0, 79000, 73000, 0, 0},
    {1536, 0, 72, 79000, 103000, 0, 22947},
};

/* The same while disconnected: two balls that each keep to one spot, and their reflections. */
static const struct ball four_way_lost_balls[] = {
    {1792, 0, 0, 71000, 89000, 4172, 11473},
    {1536, 0, 0, 83000, 101000, 23990, 40678},
};

struct placed_ball {
    int32_t x, y;         /* 1/256 pixel */
    int32_t reach;        /* 1/256 pixel */
    int32_t reach_square; /* 1/65536 pixel^2 */
    int32_t scale;        /* Turns 1/256 pixel^2 into a 1/4096 fraction of reach^2. */
};

#define MAX_PLACED (COUNT(four_way_balls) * 4)

/* The first row blobs may touch: merging balls can bulge a little past BLOB_TOP. */
#define FIRST_ROW (BLOB_TOP - 2)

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
    /* Periods stay below 2^17 ms, so this fits in 32 bits and needs no slow 64-bit division. */
    return (uint16_t)((((time_ms % period) << 15) / period << 1) + phase);
}

/* A slow swing with a faster, smaller one on top, so that no path looks like a plain loop. */
static int32_t drift(uint32_t time_ms, uint32_t period, uint32_t fast_percent, uint16_t phase,
                     uint16_t fast_phase) {
    const int32_t slow = sine(turn(time_ms, period, phase));
    const int32_t fast = sine(turn(time_ms, period * fast_percent / 100, fast_phase));
    return (slow * 4 + fast) / 5;
}

static void place(struct placed_ball *p, int32_t x, int32_t y, int32_t radius) {
    p->x = x;
    p->y = y;
    p->reach = radius * 9 / 5;
    p->reach_square = p->reach * p->reach;
    p->scale = (4096 << 14) / (p->reach_square >> 8);
}

static size_t place_free(const struct blob_view *view, struct placed_ball *placed) {
    const int32_t top = BLOB_TOP * 256;
    const int32_t height = view->floor * 256 - top;

    for (size_t i = 0; i < COUNT(free_balls); i++) {
        const struct ball *b = &free_balls[i];
        const int32_t dx = drift(view->time_ms, b->period_x, 43, b->phase_x, b->phase_y);
        const int32_t dy = drift(view->time_ms, b->period_y, 47, b->phase_y, b->phase_x);

        if (view->link == BLOB_LINK_LOST) {
            /* Smaller balls, each kept to its own spot in two staggered columns. */
            const int32_t eighths = (int32_t)(i / 2) * 2 + 1;
            const int32_t stagger = (i % 2) ? 16 : -16;
            place(&placed[i], ((i % 2) ? 49 : 19) * 256 + dx * 5 / 128,
                  top + height * (eighths * 50 + stagger) / 400 + dy * 5 / 128,
                  b->radius * 62 / 100 + 256);
        } else {
            const int32_t room_x = (33 * 256 - b->radius) * b->reach_x / 100;
            const int32_t room_y = (height / 2 - b->radius) * b->reach_y / 100;
            place(&placed[i], 34 * 256 + dx * room_x / 32768,
                  top + height / 2 + dy * room_y / 32768, b->radius);
        }
    }
    return COUNT(free_balls);
}

/* Places the balls and reflections that reach the top left quarter, the only one worked out. */
static size_t place_four_way(const struct blob_view *view, struct placed_ball *placed) {
    const int32_t half = (view->floor - BLOB_TOP) * 128;
    const int32_t middle_x = (BLOB_W - 1) * 128;
    const int32_t middle_y = BLOB_TOP * 256 + half;
    const bool lost = view->link == BLOB_LINK_LOST;
    const struct ball *balls = lost ? four_way_lost_balls : four_way_balls;
    const size_t ball_count = lost ? COUNT(four_way_lost_balls) : COUNT(four_way_balls);
    size_t count = 0;

    for (size_t i = 0; i < ball_count; i++) {
        const struct ball *b = &balls[i];
        int32_t x = drift(view->time_ms, b->period_x, 43, b->phase_x, b->phase_y);
        int32_t y = drift(view->time_ms, b->period_y, 47, b->phase_y, b->phase_x);

        if (lost) {
            x = 15 * 256 + x * 5 / 128;
            y = half * (i ? 3 : 1) / 4 + y * 5 / 128;
        } else {
            x = x * ((33 * 256 - b->radius) * b->reach_x / 100) / 32768;
            y = y * ((half - b->radius) * b->reach_y / 100) / 32768;
        }

        const int across = (lost || b->reach_x) ? 2 : 1;
        const int along = (lost || b->reach_y) ? 2 : 1;
        for (int n = 0; n < across * along; n++) {
            struct placed_ball *p = &placed[count];
            place(p, middle_x + (n % across ? -x : x), middle_y + (n / across ? -y : y), b->radius);
            if (p->x - p->reach < middle_x && p->y - p->reach < middle_y) {
                count++;
            }
        }
    }
    return count;
}

/* Whole part of the square root, by Newton's method from just above. */
static int32_t square_root(uint32_t value) {
    if (value < 2) {
        return value;
    }
    uint32_t root = 1u << ((33 - __builtin_clz(value)) / 2);
    for (;;) {
        const uint32_t next = (root + value / root) / 2;
        if (next >= root) {
            return root;
        }
        root = next;
    }
}

struct span {
    int first, last; /* Rows below FIRST_ROW. */
};

/* The rows whose distance from the ball's centre, along one column, is within the given square. */
static struct span rows_within(int32_t centre, int32_t square, int rows) {
    const int32_t distance = square_root(square);
    return (struct span){
        .first = MAX_OF((centre - distance + 255) >> 8, 0),
        .last = MIN_OF((centre + distance) >> 8, rows - 1),
    };
}

/* The part of a span that falls in one word of a column. */
static uint32_t span_bits(struct span span, int word) {
    const int first = MAX_OF(span.first - word * 32, 0);
    const int last = MIN_OF(span.last - word * 32, 31);
    return first > last ? 0 : (UINT32_MAX << first) & (UINT32_MAX >> (31 - last));
}

/*
 * Works out one column, with bit 0 as FIRST_ROW. Rows inside a ball's own circle are always lit, and
 * rows within reach of fewer than two balls are otherwise always dark, so the field only has to be
 * summed where balls overlap.
 */
static void find_lit_rows(const struct placed_ball *placed, size_t count, struct level level, int x,
                          int rows, uint32_t *lit) {
    struct {
        int32_t centre, square, scale;
    } near[MAX_PLACED];
    uint32_t reached[BLOB_COLUMN_WORDS];
    uint32_t shared[BLOB_COLUMN_WORDS];
    size_t near_count = 0;

    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        lit[w] = reached[w] = shared[w] = 0;
    }

    for (size_t i = 0; i < count; i++) {
        const struct placed_ball *p = &placed[i];
        const int32_t dx = x * 256 - p->x;
        if (dx <= -p->reach || dx >= p->reach) {
            continue;
        }
        const int32_t centre = p->y - FIRST_ROW * 256;
        const int32_t square = p->reach_square - dx * dx;
        const struct span reach = rows_within(centre, square, rows);
        if (reach.first > reach.last) {
            continue;
        }
        for (int w = reach.first / 32; w <= reach.last / 32; w++) {
            const uint32_t bits = span_bits(reach, w);
            shared[w] |= reached[w] & bits;
            reached[w] |= bits;
        }

        const int32_t core_square = (p->reach_square >> 12) * level.core - dx * dx;
        if (core_square >= 0) {
            const struct span core = rows_within(centre, core_square, rows);
            if (core.first <= core.last) {
                for (int w = core.first / 32; w <= core.last / 32; w++) {
                    lit[w] |= span_bits(core, w);
                }
            }
        }

        near[near_count].centre = centre;
        near[near_count].square = square;
        near[near_count].scale = p->scale;
        near_count++;
    }

    for (int w = 0; w * 32 < rows; w++) {
        uint32_t open = shared[w] & ~lit[w];
        while (open) {
            const int bit = __builtin_ctz(open);
            const int32_t y = (w * 32 + bit) * 256;
            int32_t field = 0;

            open &= open - 1;
            for (size_t i = 0; i < near_count && field < level.threshold; i++) {
                const int32_t dy = y - near[i].centre;
                const int32_t left = near[i].square - dy * dy;
                if (left > 0) {
                    const int32_t part = ((left >> 8) * near[i].scale) >> 14;
                    field += (part * part) >> 12;
                }
            }
            if (field >= level.threshold) {
                lit[w] |= 1u << bit;
            }
        }
    }
}

static uint32_t reverse_bits(uint32_t v) {
    v = ((v >> 1) & 0x55555555) | ((v & 0x55555555) << 1);
    v = ((v >> 2) & 0x33333333) | ((v & 0x33333333) << 2);
    v = ((v >> 4) & 0x0f0f0f0f) | ((v & 0x0f0f0f0f) << 4);
    return __builtin_bswap32(v);
}

/* Adds a word of pixels to a panel column, with its bit 0 at the given position. */
static void add_bits(uint32_t *column, uint32_t bits, int position) {
    const int word = position >> 5; /* Rounds down for the negative ones too. */
    const int shift = position & 31;

    if (word >= 0 && word < BLOB_COLUMN_WORDS) {
        column[word] |= bits << shift;
    }
    if (shift && word + 1 >= 0 && word + 1 < BLOB_COLUMN_WORDS) {
        column[word + 1] |= bits >> (32 - shift);
    }
}

/* The balls at one moment, and the part of the picture that has to be worked out from them. */
struct scene {
    struct placed_ball placed[MAX_PLACED];
    size_t count;
    int rows;
};

static int worked_out_columns(const struct blob_view *view) {
    return view->symmetry == BLOB_SYMMETRY_FOUR_WAY ? BLOB_W / 2 : BLOB_W;
}

static void set_scene(const struct blob_view *view, uint32_t time_ms, struct scene *scene) {
    struct blob_view then = *view;

    then.time_ms = time_ms;
    if (view->symmetry == BLOB_SYMMETRY_FOUR_WAY) {
        scene->count = place_four_way(&then, scene->placed);
        scene->rows = (BLOB_TOP + view->floor) / 2 - FIRST_ROW + 1;
    } else {
        scene->count = place_free(&then, scene->placed);
        scene->rows = MIN_OF(view->floor + 2, BLOB_H - 1) - FIRST_ROW + 1;
    }
}

static void draw_column(const struct blob_view *view, const struct scene *scene, int x,
                        uint32_t *column) {
    uint32_t lit[BLOB_COLUMN_WORDS];
    find_lit_rows(scene->placed, scene->count, blob_level, x, scene->rows, lit);

    if (view->style == BLOB_STYLE_HALO) {
        /* A checkerboard close to the blobs, and every fourth pixel further out. */
        const uint32_t even_rows = 0x55555555;
        uint32_t halo[BLOB_COLUMN_WORDS];

        find_lit_rows(scene->placed, scene->count, halo_dense, x, scene->rows, halo);
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            lit[w] |= halo[w] & (x % 2 ? ~even_rows : even_rows);
        }
        if (x % 2 == 0) {
            find_lit_rows(scene->placed, scene->count, halo_sparse, x, scene->rows, halo);
            for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
                lit[w] |= halo[w] & even_rows;
            }
        }
    }

    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        column[w] = 0;
    }
    for (int w = 0; w * 32 < scene->rows; w++) {
        add_bits(column, reverse_bits(lit[w]), BLOB_H - 32 - FIRST_ROW - w * 32);
        if (view->symmetry == BLOB_SYMMETRY_FOUR_WAY) {
            /* The panel reads upwards, so the reflection is the one that keeps its order. */
            add_bits(column, lit[w], BLOB_H - 1 - (BLOB_TOP + view->floor - FIRST_ROW) + w * 32);
        }
    }
}

static bool same_column(const uint32_t *a, const uint32_t *b) {
    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        if (a[w] != b[w]) {
            return false;
        }
    }
    return true;
}

static void copy_column(uint32_t *to, const uint32_t *from) {
    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        to[w] = from[w];
    }
}

/*
 * Works out the next few frames together. The blobs are slow, so most columns look the same at
 * both ends of such a short stretch, and then they do in between too. Only the others are worked
 * out for the frame halfway, and so on for each half.
 */
static void draw_ahead(const struct blob_view *view, struct blob_film *film) {
    const int columns = worked_out_columns(view);

    for (int x = 0; x < columns; x++) {
        if (film->changes[x]) {
            copy_column(film->frames[0][x], film->frames[BLOB_AHEAD][x]);
        }
    }

    for (int span = BLOB_AHEAD; span; span /= 2) {
        for (int i = span; i <= BLOB_AHEAD; i += span * 2) {
            struct scene scene;
            bool scene_set = false;

            for (int x = 0; x < columns; x++) {
                if (span < BLOB_AHEAD) {
                    if (!film->changes[x]) {
                        continue;
                    }
                    if (same_column(film->frames[i - span][x], film->frames[i + span][x])) {
                        copy_column(film->frames[i][x], film->frames[i - span][x]);
                        continue;
                    }
                }
                if (!scene_set) {
                    set_scene(view, film->time_ms + i * film->step_ms, &scene);
                    scene_set = true;
                }
                draw_column(view, &scene, x, film->frames[i][x]);
                if (span == BLOB_AHEAD) {
                    film->changes[x] = !same_column(film->frames[0][x], film->frames[i][x]);
                }
            }
        }
    }

    for (int x = 0; x < columns; x++) {
        if (film->changes[x]) {
            film->changes[x] = 0;
            for (int i = 1; i <= BLOB_AHEAD; i++) {
                if (!same_column(film->frames[i - 1][x], film->frames[i][x])) {
                    film->changes[x] |= 1 << i;
                }
            }
        }
    }
}

bool blob_advance(const struct blob_view *view, uint32_t step_ms, struct blob_film *film) {
    /* Frames worked out earlier only hold while the blobs have the same room and connection. */
    const bool follows = film->ready && film->floor == view->floor && film->link == view->link &&
                         film->step_ms == step_ms &&
                         film->time_ms + (film->at + 1) * step_ms == view->time_ms;
    if (follows) {
        if (film->at == BLOB_AHEAD) {
            film->time_ms += BLOB_AHEAD * step_ms;
            film->at = 0;
            draw_ahead(view, film);
        }
        film->at++;
        return true;
    }

    /* Start again from this frame. It goes last, as the next stretch carries on from there. */
    struct scene scene;
    set_scene(view, view->time_ms, &scene);
    for (int x = 0; x < worked_out_columns(view); x++) {
        draw_column(view, &scene, x, film->frames[BLOB_AHEAD][x]);
        film->changes[x] = 1 << BLOB_AHEAD;
    }
    film->ready = true;
    film->floor = view->floor;
    film->link = view->link;
    film->step_ms = step_ms;
    film->time_ms = view->time_ms - BLOB_AHEAD * step_ms;
    film->at = BLOB_AHEAD;
    return false;
}

/* A column moved along by one or two rows, with dark coming in at the end. */
static uint32_t shifted_up(const uint32_t *column, int w, int by) {
    return (column[w] << by) | (w > 0 ? column[w - 1] >> (32 - by) : 0);
}

static uint32_t shifted_down(const uint32_t *column, int w, int by) {
    return (column[w] >> by) | (w < BLOB_COLUMN_WORDS - 1 ? column[w + 1] << (32 - by) : 0);
}

/* Which worked out column a column of the picture shows. */
static int column_source(const struct blob_view *view, int x) {
    return x < worked_out_columns(view) ? x : BLOB_W - 1 - x;
}

static const uint32_t *blob_column(const struct blob_view *view, const struct blob_film *film,
                                   int x) {
    static const uint32_t dark[BLOB_COLUMN_WORDS];

    if (x < 0 || x >= BLOB_W) {
        return dark;
    }
    x = column_source(view, x);
    /* Columns that stay the same are only kept at the ends of the stretch. */
    return film->frames[film->changes[x] ? film->at : BLOB_AHEAD][x];
}

/* The same, but with only the two pixels nearest the edge of every blob. */
static void outline_column(const struct blob_view *view, const struct blob_film *film, int x,
                           uint32_t *out) {
    const uint32_t *before = blob_column(view, film, x - 1);
    const uint32_t *column = blob_column(view, film, x);
    const uint32_t *after = blob_column(view, film, x + 1);
    const uint32_t *far_before = blob_column(view, film, x - 2);
    const uint32_t *far_after = blob_column(view, film, x + 2);

    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        const uint32_t deep = far_before[w] & far_after[w] & shifted_up(column, w, 2) &
                              shifted_down(column, w, 2) & shifted_up(before, w, 1) &
                              shifted_down(before, w, 1) & shifted_up(after, w, 1) &
                              shifted_down(after, w, 1);
        out[w] = column[w] & ~deep;
    }
}

bool blob_column_changed(const struct blob_view *view, const struct blob_film *film, int x) {
    /* An outline depends on two columns to either side as well. */
    const int around = view->style == BLOB_STYLE_OUTLINE ? 2 : 0;

    for (int i = MAX_OF(x - around, 0); i <= MIN_OF(x + around, BLOB_W - 1); i++) {
        if (film->changes[column_source(view, i)] & (1 << film->at)) {
            return true;
        }
    }
    return false;
}

void blob_read_column(const struct blob_view *view, const struct blob_film *film, int x,
                      uint32_t *column) {
    if (view->style == BLOB_STYLE_OUTLINE) {
        outline_column(view, film, x, column);
    } else {
        copy_column(column, blob_column(view, film, x));
    }
}

static void set_pixel(blob_picture picture, int x, int y, bool lit) {
    if (x >= 0 && y >= 0 && x < BLOB_W && y < BLOB_H) {
        const int bit = BLOB_H - 1 - y;
        if (lit) {
            picture[x][bit / 32] |= 1u << (bit % 32);
        } else {
            picture[x][bit / 32] &= ~(1u << (bit % 32));
        }
    }
}

static void fill(blob_picture picture, int x, int y, int w, int h, bool lit) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            set_pixel(picture, x + i, y + j, lit);
        }
    }
}

static void clip_corners(blob_picture picture, int x, int y, int w, int h) {
    set_pixel(picture, x, y, false);
    set_pixel(picture, x + w - 1, y, false);
    set_pixel(picture, x, y + h - 1, false);
    set_pixel(picture, x + w - 1, y + h - 1, false);
}

static void draw_glyph(blob_picture picture, int x, int y, const uint8_t *rows, int w,
                       int h, bool lit) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (rows[j] & (0x80 >> i)) {
                set_pixel(picture, x + i, y + j, lit);
            }
        }
    }
}

static void draw_battery(blob_picture picture, const struct blob_view *view) {
    const int level = MIN_OF(view->battery, 100);

    if (level <= LOW_BATTERY && !view->powered) {
        /* The number, cut out of a solid pill. */
        const int digits = level >= 10 ? 2 : 1;
        const int w = (digits + 1) * (SMALL_W + 1) + 5;
        int x = view->central ? 3 : BLOB_W - 3 - w;

        fill(picture, x, 3, w, 11, true);
        clip_corners(picture, x, 3, w, 11);
        x += 3;
        if (digits == 2) {
            draw_glyph(picture, x, 5, small_glyphs[level / 10], SMALL_W, SMALL_H, false);
            x += SMALL_W + 1;
        }
        draw_glyph(picture, x, 5, small_glyphs[level % 10], SMALL_W, SMALL_H, false);
        draw_glyph(picture, x + SMALL_W + 1, 5, small_glyphs[10], SMALL_W, SMALL_H, false);
        return;
    }

    const int x = view->central ? 3 : 45;
    fill(picture, x, 4, 18, 9, true);
    fill(picture, x + 1, 5, 16, 7, false);
    fill(picture, x + 18, 7, 2, 3, true);
    clip_corners(picture, x, 4, 18, 9);
    fill(picture, x + 2, 6, MAX_OF((14 * level + 50) / 100, 1), 5, true);
}

static void draw_dot(blob_picture picture, int cx, int cy, bool hollow) {
    for (int j = -3; j <= 3; j++) {
        for (int i = -3; i <= 3; i++) {
            const int d = i * i + j * j;
            if (d <= 11 && (!hollow || d >= 6)) {
                set_pixel(picture, cx + i, cy + j, true);
            }
        }
    }
}

static void draw_link(blob_picture picture, const struct blob_view *view) {
    const bool lost = view->link == BLOB_LINK_LOST;

    if (!view->central) {
        draw_dot(picture, 6, 8, lost);
        return;
    }

    if (view->link == BLOB_LINK_USB) {
        /* A plug: cable, body, then two prongs. */
        fill(picture, 43, 8, 5, 1, true);
        fill(picture, 48, 5, 10, 7, true);
        fill(picture, 58, 6, 7, 1, true);
        fill(picture, 58, 7, 2, 3, true);
        fill(picture, 58, 10, 7, 1, true);
        return;
    }

    int x = 36;
    for (int i = 0; i < 5; i++) {
        if (i == view->profile) {
            draw_dot(picture, x + 3, 8, lost);
            x += 10;
        } else {
            fill(picture, x, 7, 2, 2, true);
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
static void draw_word(blob_picture picture, const char *word) {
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
        draw_glyph(picture, x, WORD_TOP, glyphs[i]->rows, glyphs[i]->w, BIG_H, true);
        x += glyphs[i]->w + gap;
    }
}

void blob_draw_status(const struct blob_view *view, blob_picture picture) {
    memset(picture, 0, sizeof(blob_picture));
    draw_battery(picture, view);
    draw_link(picture, view);
    if (view->word) {
        draw_word(picture, view->word);
    }
}
