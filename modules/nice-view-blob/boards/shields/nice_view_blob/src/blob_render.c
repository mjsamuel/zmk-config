/* SPDX-License-Identifier: MIT */

#include <stddef.h>
#include <string.h>

#include "blob_font.h"
#include "blob_render.h"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define MIN_OF(a, b) ((a) < (b) ? (a) : (b))
#define MAX_OF(a, b) ((a) > (b) ? (a) : (b))

#define BLOB_TOP 18
#define BLOB_FLOOR 156 /* Lowest row the blobs may use. */
#define WORD_TOP 146
#define ICON_TOP 147
#define ICON_TOP_WITH_WORD 133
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

/* Where the holes in hollow blobs end while they open, close to where the outline does. */
#define HOLE_THRESHOLD 3100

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
    {2048, 72, 46, 79000, 97000, 6258, 14603},  {1664, 95, 80, 89000, 107000, 27119, 37549},
    {1152, 90, 97, 101000, 83000, 47980, 4172}, {2048, 0, 0, 79000, 73000, 0, 0},
    {1536, 0, 72, 79000, 103000, 0, 22947},
};

_Static_assert(COUNT(free_balls) <= BLOB_MAX_BALLS && COUNT(four_way_balls) <= BLOB_MAX_BALLS,
               "Not enough room for the balls");

struct placed_ball {
    int32_t x, y;         /* 1/256 pixel */
    int32_t reach;        /* 1/256 pixel */
    int32_t reach_square; /* 1/65536 pixel^2 */
    int32_t scale;        /* Turns 1/256 pixel^2 into a 1/4096 fraction of reach^2. */
};

#define MAX_PLACED (COUNT(four_way_balls) * 4)
#define HALF_HEIGHT ((BLOB_FLOOR - BLOB_TOP) * 128)

/* The first row blobs may touch: merging balls can bulge a little past BLOB_TOP. */
#define FIRST_ROW (BLOB_TOP - 2)

static const int16_t quarter_sine[] = {
    0,     804,   1608,  2410,  3212,  4011,  4808,  5602,  6393,  7179,  7962,  8739,  9512,
    10278, 11039, 11793, 12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530, 18204, 18868,
    19519, 20159, 20787, 21403, 22005, 22594, 23170, 23731, 24279, 24811, 25329, 25832, 26319,
    26790, 27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956, 30273, 30571, 30852, 31113,
    31356, 31580, 31785, 31971, 32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757, 32767,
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

/**
 * Movements on top of the drift. Each is worked out from when it started and nothing else, so that
 * frames can still be drawn ahead of time. Shares are in 1/256.
 **/

#define KICK_MS 650
#define KICK_RISE_MS 78
#define GLIDE_MS 500
#define JOIN_MS 450
#define PART_MS 800 /* No shorter than JOIN_MS, by when the ripples are gone. */
#define BURST_MS 600
#define DOT_RADIUS (15 * 256)
#define SWIRL_MS 1400

/* The drops fall in, splash out to the sides, and split into the blobs. */
#define FALL_MS 620
#define SPLASH_MS 420
#define SPLIT_MS 900
#define DROP_RADIUS (9 * 256)
#define SPLASH_RADIUS (6 * 256)

/*
 * While waiting to pair, rings spread from a dot in the middle. A new one leaves it every
 * RIPPLE_MS, and by the time the last is dropped it has left the screen.
 */
#define RIPPLE_MS 1700
#define RIPPLE_GAP (32 * 256)
#define RIPPLE_WIDTH (3 * 256)
#define RIPPLE_COUNT 3
#define RIPPLE_DOT_RADIUS (9 * 256)

/* Where the rings stand still once the blobs rest. The last one is off the screen. */
static const int32_t resting_ripples[RIPPLE_COUNT] = {19 * 256, 30 * 256, 96 * 256};

/* Turns an even share into one that starts and ends slowly. */
static int32_t smooth(int32_t share) { return share * share * (768 - 2 * share) / 65536; }

static int32_t mix(int32_t from, int32_t to, int32_t share) {
    return from + (to - from) * share / 256;
}

static int32_t share_of(uint32_t elapsed, uint32_t duration) {
    return elapsed >= duration ? 256 : elapsed * 256 / duration;
}

/* How far a key has knocked a ball: a quick rise, then a slower return. */
static int32_t kick_share(const struct blob_view *view, size_t i, uint32_t time_ms) {
    if (!(view->motion.kicked & (1 << i))) {
        return 0;
    }
    const uint32_t elapsed = time_ms - view->motion.kick_ms[i];
    const int32_t left = 256 - share_of(elapsed, KICK_MS);
    return share_of(elapsed, KICK_RISE_MS) * left / 256 * left / 256 * view->kick_percent / 100;
}

/* How far the balls have turned into ripples. Dips below zero as they snap back. */
static int32_t ripple_share(const struct blob_view *view, uint32_t time_ms) {
    const struct blob_motion *m = &view->motion;
    const uint32_t elapsed = time_ms - m->link_ms;

    if (view->link == BLOB_LINK_PAIRING) {
        const int32_t done = m->link_moving ? smooth(share_of(elapsed, PART_MS)) : 256;
        return m->ripples_from + (256 - m->ripples_from) * done / 256;
    }
    if (!m->link_moving || elapsed >= JOIN_MS) {
        return 0;
    }
    /* 1 + 2.7 (u - 1)^3 + 1.7 (u - 1)^2, which passes 1 and comes back to it. */
    const int32_t left = 256 - share_of(elapsed, JOIN_MS);
    const int32_t square = left * left / 256;
    return m->ripples_from * (square * left / 256 * 27 - square * 17) / 2560;
}

/* How far the blobs have hollowed out, which they do while looking for a paired device. */
static int32_t hollow_share(const struct blob_view *view, uint32_t time_ms) {
    const struct blob_motion *m = &view->motion;
    const bool hollow = view->link == BLOB_LINK_LOST;
    const int32_t target = hollow ? 256 : 0;

    if (!m->link_moving) {
        return target;
    }
    const uint32_t duration = hollow ? PART_MS : JOIN_MS;
    return m->hollow_from +
           (target - m->hollow_from) * smooth(share_of(time_ms - m->link_ms, duration)) / 256;
}

/* How far the balls have converged into one dot. */
static int32_t rest_share(const struct blob_view *view, uint32_t time_ms) {
    const struct blob_motion *m = &view->motion;
    const int32_t target = view->resting ? 256 : 0;

    if (!m->rest_moving) {
        return target;
    }
    const uint32_t duration = view->resting ? BLOB_MELT_MS : BURST_MS;
    return m->rest_from +
           (target - m->rest_from) * smooth(share_of(time_ms - m->rest_ms, duration)) / 256;
}

/* How far the blobs have shrunk away. */
static int32_t sleep_share(const struct blob_view *view, uint32_t time_ms) {
    const struct blob_motion *m = &view->motion;
    const int32_t target = view->asleep ? 256 : 0;

    if (!m->sleep_moving) {
        return target;
    }
    const uint32_t duration = view->asleep ? BLOB_SLEEP_MS : BURST_MS;
    return mix(m->sleep_from, target, smooth(share_of(time_ms - m->sleep_ms, duration)));
}

static bool is_swirling(const struct blob_view *view, uint32_t time_ms) {
    return view->motion.swirling && time_ms - view->motion.swirl_ms < SWIRL_MS;
}

static bool is_dropping(const struct blob_view *view, uint32_t time_ms) {
    return view->motion.dropping && time_ms - view->motion.drop_ms < FALL_MS + SPLASH_MS + SPLIT_MS;
}

/* A ball relative to the middle of the blobs, in 1/256 pixel. */
struct spot {
    int32_t x, y, radius;
};

static const struct ball *balls_of(const struct blob_view *view, size_t *count) {
    if (view->symmetry == BLOB_SYMMETRY_FOUR_WAY) {
        *count = COUNT(four_way_balls);
        return four_way_balls;
    }
    *count = COUNT(free_balls);
    return free_balls;
}

/* Where a ball has drifted to, on its way over from another layer's arrangement if need be. */
static struct spot drifted(const struct blob_view *view, const struct ball *b, size_t i,
                           uint32_t time_ms) {
    const struct blob_motion *m = &view->motion;
    /* Every seed is another moment on the same paths. */
    const uint32_t then = time_ms + view->seed * 211000;
    const int32_t dx = drift(then, b->period_x, 43, b->phase_x, b->phase_y);
    const int32_t dy = drift(then, b->period_y, 47, b->phase_y, b->phase_x);
    struct spot spot = {
        .x = dx * ((33 * 256 - b->radius) * b->reach_x / 100) / 32768,
        .y = dy * ((HALF_HEIGHT - b->radius) * b->reach_y / 100) / 32768,
        .radius = b->radius,
    };

    if (view->symmetry == BLOB_SYMMETRY_FOUR_WAY) {
        /* The reflections make the sides equal, so use the one that keeps glides short. */
        spot.x = spot.x < 0 ? -spot.x : spot.x;
        spot.y = spot.y < 0 ? -spot.y : spot.y;
    }
    if (m->gliding) {
        const int32_t done = smooth(share_of(time_ms - m->glide_ms, GLIDE_MS));
        spot.x = m->from_x[i] + (spot.x - m->from_x[i]) * done / 256;
        spot.y = m->from_y[i] + (spot.y - m->from_y[i]) * done / 256;
    }
    return spot;
}

/* The ball that becomes the dot in the middle. It never leaves it with four-way symmetry. */
static bool is_dot(const struct blob_view *view, const struct ball *b, size_t i) {
    return view->symmetry == BLOB_SYMMETRY_FOUR_WAY ? !b->reach_x && !b->reach_y : !i;
}

/* Moves a coordinate outwards, but not past the limit. */
static int32_t pushed(int32_t value, int32_t by, int32_t limit) {
    if (by < 0) {
        return -pushed(-value, -by, limit);
    }
    return MAX_OF(value, MIN_OF(value + by, limit));
}

static int32_t clamped(int32_t value, int32_t limit) {
    return MAX_OF(MIN_OF(value, limit), -limit);
}

/*
 * Takes a ball around the middle, along an ellipse as wide and tall as the screen allows. With
 * four-way symmetry half a turn brings it home, and it folds over at the mirror lines on the way.
 */
static struct spot swirled(const struct blob_view *view, const struct ball *b, struct spot spot,
                           uint32_t time_ms) {
    const bool four_way = view->symmetry == BLOB_SYMMETRY_FOUR_WAY;
    const int32_t done = smooth(share_of(time_ms - view->motion.swirl_ms, SWIRL_MS));
    const uint16_t angle = done * (four_way ? 128 : 256);
    const int32_t across = sine(angle);
    const int32_t along = sine(angle + 0x4000);
    const int32_t wide = 33 * 256 - spot.radius;
    const int32_t tall = HALF_HEIGHT - spot.radius;
    const int32_t x = spot.x * 1024 / wide;
    const int32_t y = spot.y * 1024 / tall;

    /* A ball without reflections across has to stay on the mirror line. */
    spot.x = b->reach_x ? clamped((x * along - y * across) / 32768, 1024) * wide / 1024 : 0;
    spot.y = clamped((x * across + y * along) / 32768, 1024) * tall / 1024;
    if (four_way) {
        spot.x = spot.x < 0 ? -spot.x : spot.x;
        spot.y = spot.y < 0 ? -spot.y : spot.y;
    }
    return spot;
}

/* Where a ball is while drops become the blobs. The given spot is where it ends up. */
static struct spot dropped(const struct blob_view *view, const struct ball *b, size_t i,
                           struct spot spot, uint32_t time_ms) {
    const bool four_way = view->symmetry == BLOB_SYMMETRY_FOUR_WAY;
    const uint32_t elapsed = time_ms - view->motion.drop_ms;

    if (elapsed < FALL_MS) {
        /* Faster and faster. Reflections make it one from either end. */
        const bool falls = i == (four_way ? COUNT(four_way_balls) - 1 : 0);
        const int32_t fallen = share_of(elapsed, FALL_MS);
        return (struct spot){
            .x = 0,
            .y = (HALF_HEIGHT + 2 * DROP_RADIUS) / 256 * (256 - fallen * fallen / 256) *
                 (four_way ? 1 : -1),
            .radius = falls ? DROP_RADIUS : 0,
        };
    }
    const bool splashes = four_way ? i == 2 : i == 1 || i == 2;
    if (elapsed < FALL_MS + SPLASH_MS) {
        /* Out to the sides and back, while the middle grows into one big drop. */
        const int32_t share = share_of(elapsed - FALL_MS, SPLASH_MS);
        const int32_t out = sine(share * 128) / 128;
        struct spot splash = {0};
        if (is_dot(view, b, i)) {
            splash.radius = mix(12 * 256, DOT_RADIUS, share) - out * 3;
        } else if (splashes) {
            splash.x = out * (i == 1 ? -19 : 19);
            splash.radius = SPLASH_RADIUS;
        }
        return splash;
    }
    /* 1 - 2.4 (1 - u)^3 + 1.4 (1 - u)^2, which goes a little past 1 and comes back to it. */
    const int32_t share = share_of(elapsed - FALL_MS - SPLASH_MS, SPLIT_MS);
    const int32_t left = 256 - share;
    const int32_t square = left * left / 256;
    const int32_t out = 256 - (square * left / 256 * 24 - square * 14) / 10;
    return (struct spot){
        .x = clamped(spot.x * out / 256, 33 * 256 - spot.radius),
        .y = clamped(spot.y * out / 256, HALF_HEIGHT - spot.radius),
        .radius = mix(splashes ? SPLASH_RADIUS : DOT_RADIUS, spot.radius, MIN_OF(share * 3, 256)),
    };
}

static struct spot ball_spot(const struct blob_view *view, const struct ball *b, size_t i,
                             int32_t ripples, int32_t rest, int32_t asleep, uint32_t time_ms) {
    struct spot spot = drifted(view, b, i, time_ms);

    if (ripples) {
        /* All go to the middle, and only the dot stays. */
        const int32_t radius = is_dot(view, b, i) ? RIPPLE_DOT_RADIUS : 0;
        spot.x -= spot.x * ripples / 256;
        spot.y -= spot.y * ripples / 256;
        spot.radius += (radius - spot.radius) * ripples / 256;
    }

    const int32_t kick = kick_share(view, i, time_ms);
    if (kick) {
        const bool four_way = view->symmetry == BLOB_SYMMETRY_FOUR_WAY;
        const int32_t out = four_way || i % 2 ? kick : -kick;
        if (b->reach_x) {
            spot.x = pushed(spot.x, out * 5, 33 * 256 - spot.radius);
        }
        if (b->reach_y) {
            spot.y = pushed(spot.y, (i % 4 < 2 ? out : -out) * (four_way && i % 4 >= 2 ? -14 : 14),
                            HALF_HEIGHT - spot.radius);
        }
        if (!b->reach_x && !b->reach_y) {
            spot.radius -= spot.radius * kick * 45 / 25600;
        }
    }

    if (is_swirling(view, time_ms)) {
        spot = swirled(view, b, spot, time_ms);
    }
    if (is_dropping(view, time_ms)) {
        spot = dropped(view, b, i, spot, time_ms);
    }

    if (rest) {
        /* One ball grows into the dot, and the others vanish into it. */
        spot.x = spot.x * (256 - rest) / 256;
        spot.y = spot.y * (256 - rest) / 256;
        spot.radius += is_dot(view, b, i) ? (DOT_RADIUS - spot.radius) * rest / 256
                                          : -(spot.radius * (rest * rest / 256) / 256);
    }

    if (asleep) {
        spot.x = spot.x * (256 - asleep) / 256;
        spot.y = spot.y * (256 - asleep) / 256;
        spot.radius = spot.radius * (256 - asleep) / 256;
    }

    if (view->battery_size && view->battery) {
        /* Down to 45% of the full size. Zero means that nothing has been measured yet. */
        spot.radius = spot.radius * (45 + 55 * MIN_OF(view->battery, 100) / 100) / 100;
    }
    return spot;
}

/* Too small to light a pixel, and to divide by. */
#define SMALLEST_RADIUS 100

static void place(struct placed_ball *p, int32_t x, int32_t y, int32_t radius) {
    p->x = x;
    p->y = y;
    p->reach = radius * 9 / 5;
    p->reach_square = p->reach * p->reach;
    p->scale = (4096 << 14) / (p->reach_square >> 8);
}

static int32_t blob_middle_x(const struct blob_view *view) {
    return view->symmetry == BLOB_SYMMETRY_FOUR_WAY ? (BLOB_W - 1) * 128 : BLOB_W * 128;
}

#define BLOB_MIDDLE_Y (BLOB_TOP * 256 + HALF_HEIGHT)

/*
 * Places the balls. With four-way symmetry, that is every reflection that reaches the top left
 * quarter, the only one worked out.
 */
static size_t place_balls(const struct blob_view *view, uint32_t time_ms,
                          struct placed_ball *placed) {
    const bool four_way = view->symmetry == BLOB_SYMMETRY_FOUR_WAY;
    const int32_t middle_x = blob_middle_x(view);
    const int32_t middle_y = BLOB_MIDDLE_Y;
    const int32_t ripples = ripple_share(view, time_ms);
    /* Ripples stay up while resting. */
    const int32_t rest = rest_share(view, time_ms) * (256 - MAX_OF(ripples, 0)) / 256;
    const int32_t asleep = sleep_share(view, time_ms);
    size_t ball_count;
    const struct ball *balls = balls_of(view, &ball_count);
    size_t count = 0;

    for (size_t i = 0; i < ball_count; i++) {
        const struct ball *b = &balls[i];
        const struct spot spot = ball_spot(view, b, i, ripples, rest, asleep, time_ms);
        if (spot.radius < SMALLEST_RADIUS) {
            continue;
        }

        const int across = four_way && b->reach_x ? 2 : 1;
        const int along = four_way && b->reach_y ? 2 : 1;
        for (int n = 0; n < across * along; n++) {
            struct placed_ball *p = &placed[count];
            place(p, middle_x + (n % across ? -spot.x : spot.x),
                  middle_y + (n / across ? -spot.y : spot.y), spot.radius);
            if (!four_way || (p->x - p->reach < middle_x && p->y - p->reach < middle_y)) {
                count++;
            }
        }
    }
    return count;
}

/* Works out how far out each ring is, and returns how many there are. */
static size_t place_ripples(const struct blob_view *view, uint32_t time_ms, int32_t *ripples) {
    const int32_t share = ripple_share(view, time_ms);
    if (share <= 0) {
        return 0;
    }
    const int32_t rest = rest_share(view, time_ms);
    const int32_t phase = time_ms % RIPPLE_MS * RIPPLE_GAP / RIPPLE_MS;

    for (size_t i = 0; i < RIPPLE_COUNT; i++) {
        const int32_t spreading = i * RIPPLE_GAP + phase;
        ripples[i] = (spreading + (resting_ripples[i] - spreading) * rest / 256) * share / 256;
    }
    return RIPPLE_COUNT;
}

void blob_kick(struct blob_view *view) {
    struct blob_motion *m = &view->motion;
    size_t count;

    if (!view->kick_percent) {
        return;
    }
    balls_of(view, &count);
    m->next_kick = (m->next_kick + 1) % count;
    for (size_t n = 0; n < 2; n++) {
        const size_t i = (m->next_kick + n * 2) % count;
        m->kicked |= 1 << i;
        m->kick_ms[i] = view->time_ms;
    }
    view->version++;
}

/* Starts a glide from where the balls are now to wherever they should be from here on. */
static void glide(struct blob_view *view) {
    struct blob_motion *m = &view->motion;
    size_t count;
    const struct ball *balls = balls_of(view, &count);

    for (size_t i = 0; i < count; i++) {
        const struct spot spot = drifted(view, &balls[i], i, view->time_ms);
        m->from_x[i] = spot.x;
        m->from_y[i] = spot.y;
    }
    m->gliding = true;
    m->glide_ms = view->time_ms;
}

void blob_set_seed(struct blob_view *view, uint32_t seed) {
    if (seed == view->seed) {
        return;
    }
    glide(view);
    view->seed = seed;
    view->version++;
}

void blob_set_battery(struct blob_view *view, uint8_t battery) {
    if (battery == view->battery) {
        return;
    }
    view->battery = battery;
    if (view->battery_size) {
        view->version++;
    }
}

/* The blobs drift a pixel or so in this time at most, which is too little to need a glide. */
#define SMALL_JUMP_MS 250

void blob_set_time(struct blob_view *view, uint32_t time_ms) {
    struct blob_motion *m = &view->motion;
    const uint32_t by = time_ms - view->time_ms; /* Wraps around when going back. */

    if (!by) {
        return;
    }
    if (by + SMALL_JUMP_MS > 2 * SMALL_JUMP_MS) {
        glide(view);
    }
    /* Movements in progress carry on from where they are. */
    for (size_t i = 0; i < BLOB_MAX_BALLS; i++) {
        m->kick_ms[i] += by;
    }
    m->glide_ms += by;
    m->link_ms += by;
    m->rest_ms += by;
    m->sleep_ms += by;
    m->swirl_ms += by;
    m->drop_ms += by;
    view->time_ms = time_ms;
    view->version++;
}

void blob_set_link(struct blob_view *view, enum blob_link link) {
    struct blob_motion *m = &view->motion;

    if (link == view->link) {
        return;
    }
    m->ripples_from = ripple_share(view, view->time_ms);
    m->hollow_from = hollow_share(view, view->time_ms);
    m->link_moving = true;
    if (link == BLOB_LINK_PAIRING) {
        m->dropping = false; /* Rings and drops would run through each other. */
    }
    m->link_ms = view->time_ms;
    view->link = link;
    view->version++;
}

void blob_set_resting(struct blob_view *view, bool resting) {
    struct blob_motion *m = &view->motion;

    if (resting == view->resting) {
        return;
    }
    m->rest_from = rest_share(view, view->time_ms);
    m->rest_moving = true;
    m->rest_ms = view->time_ms;
    view->resting = resting;
    view->version++;
}

void blob_set_asleep(struct blob_view *view, bool asleep) {
    struct blob_motion *m = &view->motion;

    if (asleep == view->asleep) {
        return;
    }
    m->sleep_from = sleep_share(view, view->time_ms);
    m->sleep_moving = true;
    m->sleep_ms = view->time_ms;
    view->asleep = asleep;
    view->version++;
}

void blob_swirl(struct blob_view *view) {
    /* Starting over halfway would make the blobs jump, so another one just carries on. */
    if (is_swirling(view, view->time_ms) || is_dropping(view, view->time_ms)) {
        return;
    }
    view->motion.swirling = true;
    view->motion.swirl_ms = view->time_ms;
    view->version++;
}

void blob_drop(struct blob_view *view) {
    view->motion.dropping = true;
    view->motion.drop_ms = view->time_ms;
    view->version++;
}

enum blob_pace blob_pace(const struct blob_view *view) {
    const struct blob_motion *m = &view->motion;
    const uint32_t now = view->time_ms;

    if ((m->gliding && now - m->glide_ms <= GLIDE_MS) ||
        (m->link_moving &&
         now - m->link_ms <= (view->link == BLOB_LINK_CONNECTED || view->link == BLOB_LINK_USB
                                  ? JOIN_MS
                                  : PART_MS)) ||
        (m->rest_moving && now - m->rest_ms <= (view->resting ? BLOB_MELT_MS : BURST_MS)) ||
        (m->sleep_moving && now - m->sleep_ms <= (view->asleep ? BLOB_SLEEP_MS : BURST_MS)) ||
        is_swirling(view, now) || is_dropping(view, now)) {
        return BLOB_PACE_FAST;
    }
    for (size_t i = 0; i < BLOB_MAX_BALLS; i++) {
        if ((m->kicked & (1 << i)) && now - m->kick_ms[i] <= KICK_MS) {
            return BLOB_PACE_BRISK;
        }
    }
    if (view->link == BLOB_LINK_PAIRING && !view->resting) {
        return BLOB_PACE_BRISK;
    }
    return BLOB_PACE_SLOW;
}

void blob_settle(struct blob_view *view) {
    struct blob_motion *m = &view->motion;

    if (m->kicked || m->gliding || m->link_moving || m->rest_moving || m->sleep_moving ||
        m->swirling || m->dropping) {
        m->kicked = 0;
        m->gliding = false;
        m->link_moving = false;
        m->rest_moving = false;
        m->sleep_moving = false;
        m->swirling = false;
        m->dropping = false;
        view->version++;
    }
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
 * Works out one column, with bit 0 as FIRST_ROW. Rows inside a ball's own circle are always lit,
 * and rows within reach of fewer than two balls are otherwise always dark, so the field only has to
 * be summed where balls overlap.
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
    int32_t ripples[RIPPLE_COUNT];
    size_t ripple_count;
    struct level hole; /* Lit rows above this are hollowed out, if the threshold isn't zero. */
    int rows;
};

/* Adds the rings to a column that find_lit_rows() worked out. */
static void add_ripples(const struct blob_view *view, const struct scene *scene, int x,
                        uint32_t *lit) {
    const int32_t dx = x * 256 - blob_middle_x(view);
    const int32_t centre = BLOB_MIDDLE_Y - FIRST_ROW * 256;

    for (size_t i = 0; i < scene->ripple_count; i++) {
        const int32_t outer = scene->ripples[i] * scene->ripples[i] - dx * dx;
        const int32_t inside = scene->ripples[i] - RIPPLE_WIDTH;
        const int32_t inner = inside * inside - dx * dx;
        if (inside <= 0 || outer < 0) {
            continue;
        }
        const struct span ring = rows_within(centre, outer, scene->rows);
        const struct span hole =
            inner < 0 ? (struct span){0, -1} : rows_within(centre, inner, scene->rows);
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            lit[w] |= span_bits(ring, w) & ~span_bits(hole, w);
        }
    }
}

/*
 * How far the holes have opened. They start where the balls overlap most, as the field is highest
 * there. Once fully open there are none, and the picture is outlined when it is read instead.
 */
static struct level hole_level(const struct blob_view *view, uint32_t time_ms) {
    const int32_t share = hollow_share(view, time_ms);
    if (!share || share == 256) {
        return (struct level){0, 0};
    }
    const int32_t left = 256 - share;
    const int32_t threshold = HOLE_THRESHOLD + left * left * 9 / 64;
    /* A ball on its own only gets to 4096, in its middle. */
    const int32_t core = threshold < 4096 ? 4096 - square_root(threshold * 4096) : -1;
    return (struct level){threshold, core};
}

static int worked_out_columns(const struct blob_view *view) {
    return view->symmetry == BLOB_SYMMETRY_FOUR_WAY ? BLOB_W / 2 : BLOB_W;
}

static void set_scene(const struct blob_view *view, uint32_t time_ms, struct scene *scene) {
    const bool four_way = view->symmetry == BLOB_SYMMETRY_FOUR_WAY;
    const int last_row =
        four_way ? (BLOB_TOP + BLOB_FLOOR) / 2 : MIN_OF(BLOB_FLOOR + 2, BLOB_H - 1);

    scene->count = place_balls(view, time_ms, scene->placed);
    scene->ripple_count = place_ripples(view, time_ms, scene->ripples);
    scene->hole = hole_level(view, time_ms);
    scene->rows = last_row - FIRST_ROW + 1;
}

static void draw_column(const struct blob_view *view, const struct scene *scene, int x,
                        uint32_t *column) {
    uint32_t lit[BLOB_COLUMN_WORDS];
    find_lit_rows(scene->placed, scene->count, blob_level, x, scene->rows, lit);
    if (scene->ripple_count) {
        add_ripples(view, scene, x, lit);
    }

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

    if (scene->hole.threshold) {
        uint32_t hole[BLOB_COLUMN_WORDS];
        find_lit_rows(scene->placed, scene->count, scene->hole, x, scene->rows, hole);
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            lit[w] &= ~hole[w];
        }
    }

    for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
        column[w] = 0;
    }
    for (int w = 0; w * 32 < scene->rows; w++) {
        add_bits(column, reverse_bits(lit[w]), BLOB_H - 32 - FIRST_ROW - w * 32);
        if (view->symmetry == BLOB_SYMMETRY_FOUR_WAY) {
            /* The panel reads upwards, so the reflection is the one that keeps its order. */
            add_bits(column, lit[w], BLOB_H - 1 - (BLOB_TOP + BLOB_FLOOR - FIRST_ROW) + w * 32);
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
    /* Frames worked out earlier only hold until something starts another movement. */
    const bool follows = film->ready && film->version == view->version &&
                         film->step_ms == step_ms &&
                         film->time_ms + (film->at + 1) * step_ms == view->time_ms;
    /*
     * A ball that crosses a column within one stretch leaves both of its ends the same, so no
     * stretch may hold or start with a frame of these.
     */
    const uint32_t before = view->time_ms - step_ms;
    const bool too_fast = is_swirling(view, before) || is_dropping(view, before);
    if (follows && !too_fast) {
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
    film->version = view->version;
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

static bool is_outlined(const struct blob_view *view) {
    return view->style == BLOB_STYLE_OUTLINE || hollow_share(view, view->time_ms) == 256;
}

bool blob_column_changed(const struct blob_view *view, const struct blob_film *film, int x) {
    /* An outline depends on two columns to either side as well. */
    const int around = is_outlined(view) ? 2 : 0;

    for (int i = MAX_OF(x - around, 0); i <= MIN_OF(x + around, BLOB_W - 1); i++) {
        if (film->changes[column_source(view, i)] & (1 << film->at)) {
            return true;
        }
    }
    return false;
}

void blob_read_column(const struct blob_view *view, const struct blob_film *film, int x,
                      uint32_t *column) {
    if (is_outlined(view)) {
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

static void draw_glyph(blob_picture picture, int x, int y, const uint8_t *rows, int w, int h,
                       bool lit) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (rows[j] & (0x80 >> i)) {
                set_pixel(picture, x + i, y + j, lit);
            }
        }
    }
}

static void draw_battery(blob_picture picture, const struct blob_view *view) {
    const int level = MIN_OF(view->status_battery, 100);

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
    fill(picture, x + 18, 7, 2, 3, true);
    clip_corners(picture, x, 4, 18, 9);
    if (view->powered) {
        /* A bolt in place of the level, which reads too high while charging. */
        draw_glyph(picture, x + 5, 4, bolt_glyph, BOLT_W, BOLT_H, false);
        return;
    }
    fill(picture, x + 1, 5, 16, 7, false);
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
    const bool lost = view->status_link == BLOB_LINK_LOST || view->status_link == BLOB_LINK_PAIRING;

    if (!view->central) {
        draw_dot(picture, 6, 8, lost);
        return;
    }

    if (view->status_link == BLOB_LINK_USB) {
        return; /* No Bluetooth in use, and the battery already shows the cable. */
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

/* Centred along the bottom, or above the layer name if there is one. */
static void draw_modifiers(blob_picture picture, const struct blob_view *view) {
    int count = 0;
    for (size_t i = 0; i < COUNT(modifier_glyphs); i++) {
        count += (view->modifiers >> i) & 1;
    }

    const int y = view->word ? ICON_TOP_WITH_WORD : ICON_TOP;
    int x = (BLOB_W - count * (ICON_W + ICON_GAP) + ICON_GAP + 1) / 2;
    for (size_t i = 0; i < COUNT(modifier_glyphs); i++) {
        if (!(view->modifiers & (1 << i))) {
            continue;
        }
        for (int j = 0; j < ICON_H; j++) {
            for (int k = 0; k < ICON_W; k++) {
                if (modifier_glyphs[i][j] & (0x100 >> k)) {
                    set_pixel(picture, x + k, y + j, true);
                }
            }
        }
        x += ICON_W + ICON_GAP;
    }
}

/* Everything within two pixels of a lit one. */
static void spread(const blob_picture picture, blob_picture around) {
    static const uint32_t dark[BLOB_COLUMN_WORDS];

    for (int x = 0; x < BLOB_W; x++) {
        for (int w = 0; w < BLOB_COLUMN_WORDS; w++) {
            around[x][w] = 0;
            for (int i = -2; i <= 2; i++) {
                const uint32_t *near = x + i >= 0 && x + i < BLOB_W ? picture[x + i] : dark;
                around[x][w] |= near[w] | shifted_up(near, w, 1) | shifted_down(near, w, 1);
                if (i > -2 && i < 2) {
                    around[x][w] |= shifted_up(near, w, 2) | shifted_down(near, w, 2);
                }
            }
        }
    }
}

void blob_draw_status(const struct blob_view *view, blob_picture picture, blob_picture clear) {
    memset(picture, 0, sizeof(blob_picture));
    if (view->word) {
        draw_word(picture, view->word);
    }
    draw_modifiers(picture, view);
    spread(picture, clear);

    draw_battery(picture, view);
    draw_link(picture, view);
}
