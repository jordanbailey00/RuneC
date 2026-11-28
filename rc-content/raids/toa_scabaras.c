#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/interaction.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"

#include <string.h>

// The Path of Scabaras: four pad puzzles (lights-out, addition, simon-says,
// obelisks) shuffled over the two pads of the west and east sections, the
// memory game at the east end, scarabs, the obelisk pad's rock falls, and
// the solo crossings between the lanes (the crawl hole and the stepping
// stone). From rsprox-analysis/toa/scabaras.md (8 visits, one solo), with
// the wiki where nothing was recorded; values and gaps in rc-content/README.md
// 2.3. Tiles are square-local (55_82), plane 0; the south lane is z 22-29,
// the north z 35-42.

enum {
    LOC_BARRIER = 45335,          // toa_scabaras_barrier
    LOC_LIGHT = 45344,            // lights-out plate; op 5 Flip
    LOC_LIT = 45384,              // fx01 on a lit plate
    LOC_NUMBER = 45345,           // addition plates, + number - 1
    LOC_TABLET = 45339,           // Inspect
    LOC_SIMON = 45340,            // simon-says plate
    LOC_SIMON_SHOWN = 45341,      // a plate of the show (and all, solved)
    LOC_SIMON_STEPPED = 45342,    // a raider's step, 2 ticks
    LOC_BUTTON = 45338,           // Push
    LOC_MEMORY = 45356,           // memory plate backs, + number - 1; Activate
    LOC_FACE = 45365,             // their faces, + number - 1
    LOC_FX03 = 45386,             // overlays fx03..fx12 = 45386..45395
    LOC_OBELISK_BLOCKER = 43876,  // invisible_type8_blocking_active
    LOC_HOLE = 45343,             // Crawl-through
    LOC_STONE = 45396,            // Jump-to
    NPC_SCARAB = 11697,
    NPC_OBELISK = 11698,
    NPC_OBELISK_LIT = 11699,
    OP_FLIP = 4,
    PUZZLE_HIT_MIN = 4,           // x the damage factor (4 at Entry, 12 at Expert)
    PUZZLE_HIT_SPAN = 2,
    FLIP_DAMAGE = 20,             // wiki: flat
    SCARAB_FIRST = 33,            // S + 6 + 27k (solo and duo)
    SCARAB_PERIOD = 27,
    SCARAB_CAP = 2,               // a raider
    SCARAB_RATE = 4,
    SCARAB_RANGE = 8,
    SCARAB_MAX = 8,               // estimate (every recorded hit was prayed)
    ROCK_GAP_MIN = 6,             // the obelisk pad's rock falls
    ROCK_GAP_SPAN = 3,
    ROCK_DELAY = 2,               // estimate: no recorded raider under one
    WALL_X = 55, WALL_Z0 = 24, WALL_Z1 = 40,
    HOLE_X = 28, HOLE_SOUTH_Z = 29, HOLE_NORTH_Z = 35,
    STONE_X = 40, STONE_Z = 32,
    MAX_SCARABS = 8,
};

enum { PUZZLE_LIGHTS = 0, PUZZLE_ADDITION, PUZZLE_SIMON, PUZZLE_OBELISKS, PUZZLE_KINDS };
enum { PAD_WEST_SOUTH = 0, PAD_WEST_NORTH, PAD_EAST_SOUTH, PAD_EAST_NORTH, PAD_COUNT };
enum { ROLE_SCARAB = 1, ROLE_OBELISK = 16 };  // + pad * 8 + obelisk

// Each pad: its board (the 5x5's south-west tile; the pad's floor is the 5x7
// x..x+4, z-1..z+5), the barrier its puzzle opens (across its section), the
// "Puzzle N" that names, and the pad whose puzzle opens the way into its
// section (-1: the west pads, open from the start).
static const struct {
    int8_t x, z;
    int8_t gate_x, gate_z;
    uint8_t number;
    int8_t entry;
} g_pads[PAD_COUNT] = {
    [PAD_WEST_SOUTH] = {20, 24, 29, 38, 2, -1},
    [PAD_WEST_NORTH] = {20, 36, 29, 26, 1, -1},
    [PAD_EAST_SOUTH] = {37, 24, 44, 38, 4, PAD_WEST_NORTH},
    [PAD_EAST_NORTH] = {37, 36, 44, 26, 3, PAD_WEST_SOUTH},
};

// Lights-out: the ring of 8 (2 apart), clockwise from the north-west.
static const int8_t g_ring[8][2] = {{0, 4}, {2, 4}, {4, 4}, {4, 2},
                                    {4, 0}, {2, 0}, {0, 0}, {0, 2}};
// Addition: the same 25 numbers every raid, by row from the south.
static const uint8_t g_numbers[5][5] = {{1, 9, 5, 4, 3}, {6, 2, 7, 2, 4},
                                        {8, 6, 3, 8, 5}, {7, 6, 4, 1, 1},
                                        {9, 3, 7, 2, 9}};
// The overlay a counted addition plate gets, by number.
static const uint16_t g_addition_fx[10] = {0, 45388, 45389, 45390, 45391, 45392,
                                           45393, 45386, 45394, 45395};
// Simon-says: the diamond's nine plates.
static const int8_t g_diamond[9][2] = {{0, 2}, {1, 1}, {1, 3}, {2, 0}, {2, 2},
                                       {2, 4}, {3, 1}, {3, 3}, {4, 2}};
// Obelisks: six on the pad's edge rows; the third is lit from the start and
// never part of the order.
static const int8_t g_obelisks[6][2] = {{0, -1}, {2, -1}, {4, -1}, {0, 5}, {2, 5}, {4, 5}};
enum { OBELISK_ALWAYS_LIT = 2 };
// Memory: a matched pair's overlay, by number.
static const uint16_t g_memory_fx[10] = {0, 45388, 45389, 45386, 45391, 45392,
                                         45387, 45393, 45394, 45395};

typedef struct {
    uint8_t kind;
    bool done;
    // Lights-out.
    uint8_t lit;               // bit per ring plate
    // Addition.
    uint8_t target, sum;
    uint32_t counted;          // bit per plate, row * 5 + column
    // Simon-says.
    int8_t seq[5];
    int8_t shown;              // plates shown so far; -1 = no sequence
    int8_t progress;           // correct steps so far
    RcTick show_at;            // the next show step
    RcTick stepped_until[9];
    // Obelisks.
    RcNpcId obelisks[6];
    int8_t order[5];
    int8_t next;               // lit in order so far
    RcTick flash_until[6];     // a wrong hit's flash
    RcTick next_rocks;         // 0 = not started
    RcTick hit_at;             // a failed puzzle's hit
} ScabPad;

typedef struct {
    ScabPad pads[PAD_COUNT];
    // Memory: the number on each plate, board 0 south (z 24-28), 1 north
    // (z 36-40); plate = row * 3 + column, x 49 / 51 / 53.
    int8_t memory[2][9];
    uint16_t matched;          // bit per number
    int8_t open[2];            // the open plate on each board, -1
    RcTick answer_at;
    RcTick complete_at;
    RcTick start;
    RcTick next_scarabs;
    RcNpcId scarabs[MAX_SCARABS];
    RcTick scarab_attack[MAX_SCARABS];
    // A crossing on the way: the hole or the stone.
    RcTick cross_at;
    int8_t cross_x, cross_z;
    RcTick cross2_at;          // the stone's second jump
    int8_t cross2_x, cross2_z;
} ScabState;
TOA_STATE_FITS(ScabState);

static ScabState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(ScabState, room); }
static int wx(int lx) { return toa_room_x(TOA_SCABARAS, lx); }
static int wz(int lz) { return toa_room_y(TOA_SCABARAS, lz); }
static int lx_of(int x) { return x - toa_room_x(TOA_SCABARAS, 0); }
static int lz_of(int y) { return y - toa_room_y(TOA_SCABARAS, 0); }

static ToaRoom *scab_room(ToaRaid *raid) { return &raid->rooms[TOA_SCABARAS]; }

static void add_loc(RcWorld *world, int loc, int type, int rotation, int x, int z) {
    raid_add_loc(world, loc, type, rotation, wx(x), wz(z), 0, NULL);
}

static void remove_loc(RcWorld *world, int loc, int x, int z) {
    raid_remove_loc(world, loc, wx(x), wz(z), 0);
}

static void puzzle_hit(RcWorld *world, ToaRaid *raid) {
    int base = PUZZLE_HIT_MIN + raid_rand(world, PUZZLE_HIT_SPAN);
    toa_hit_player(world, raid, base * toa_damage_factor(raid, TOA_SCABARAS) / 1000);
}

static bool pad_active(const ScabState *s, int pad) {
    int entry = g_pads[pad].entry;
    return entry < 0 || s->pads[entry].done;
}

// The pad a tile's 5x7 floor belongs to, or -1.
static int pad_at(int x, int z) {
    for (int p = 0; p < PAD_COUNT; p++)
        if (x >= g_pads[p].x && x <= g_pads[p].x + 4 && z >= g_pads[p].z - 1
                && z <= g_pads[p].z + 5)
            return p;
    return -1;
}

static void solve_pad(RcWorld *world, ToaRaid *raid, ScabState *s, int pad) {
    (void)raid;
    ScabPad *pd = &s->pads[pad];
    pd->done = true;
    remove_loc(world, LOC_BARRIER, g_pads[pad].gate_x, g_pads[pad].gate_z);
    raid_message(world, "<col=229628>Puzzle %d has been completed!", g_pads[pad].number);
}

static bool all_pads_done(const ScabState *s) {
    for (int p = 0; p < PAD_COUNT; p++)
        if (!s->pads[p].done) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Lights-out: arriving on ring plate k flips k - 1, k and k + 1.

static void set_lit(RcWorld *world, int pad, int k, bool lit) {
    int x = g_pads[pad].x + g_ring[k][0], z = g_pads[pad].z + g_ring[k][1];
    if (lit) add_loc(world, LOC_LIT, 10, 1, x, z);
    else remove_loc(world, LOC_LIT, x, z);
}

static void flip_plates(RcWorld *world, ToaRaid *raid, ScabState *s, int pad, uint8_t mask) {
    ScabPad *pd = &s->pads[pad];
    for (int k = 0; k < 8; k++) {
        if (!(mask & (1u << k))) continue;
        pd->lit ^= (uint8_t)(1u << k);
        set_lit(world, pad, k, (pd->lit >> k) & 1u);
    }
    if (pd->lit == 0xFF) solve_pad(world, raid, s, pad);
}

static int ring_plate(int pad, int x, int z) {
    for (int k = 0; k < 8; k++)
        if (g_pads[pad].x + g_ring[k][0] == x && g_pads[pad].z + g_ring[k][1] == z) return k;
    return -1;
}

static void build_lights(RcWorld *world, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    // A random start with 2 to 6 of the 8 lit.
    int want = 2 + raid_rand(world, 5);
    pd->lit = 0;
    while (__builtin_popcount(pd->lit) < want) pd->lit |= (uint8_t)(1u << raid_rand(world, 8));
    for (int k = 0; k < 8; k++) {
        add_loc(world, LOC_LIGHT, 22, 0, g_pads[pad].x + g_ring[k][0],
                g_pads[pad].z + g_ring[k][1]);
        if ((pd->lit >> k) & 1u) set_lit(world, pad, k, true);
    }
}

// ---------------------------------------------------------------------------
// Addition: every plate walked counts once, the tick after; over the
// tablet's number is a puzzle hit and the board starts again.

static void build_addition(RcWorld *world, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    pd->target = (uint8_t)(20 + raid_rand(world, 26));
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 5; c++)
            add_loc(world, LOC_NUMBER + g_numbers[r][c] - 1, 22, 1, g_pads[pad].x + c,
                    g_pads[pad].z + r);
    add_loc(world, LOC_TABLET, 10, 0, g_pads[pad].x - 2, g_pads[pad].z + 4);
}

static void clear_addition(RcWorld *world, ScabPad *pd, int pad) {
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 5; c++)
            if (pd->counted & (1u << (r * 5 + c)))
                remove_loc(world, g_addition_fx[g_numbers[r][c]], g_pads[pad].x + c,
                           g_pads[pad].z + r);
    pd->counted = 0;
    pd->sum = 0;
}

static void addition_step(RcWorld *world, ToaRaid *raid, ScabState *s, int pad, int x, int z) {
    ScabPad *pd = &s->pads[pad];
    int c = x - g_pads[pad].x, r = z - g_pads[pad].z;
    if (c < 0 || c > 4 || r < 0 || r > 4) return;
    uint32_t bit = 1u << (r * 5 + c);
    if (pd->counted & bit) return;
    int n = g_numbers[r][c];
    pd->counted |= bit;
    pd->sum = (uint8_t)(pd->sum + n);
    add_loc(world, g_addition_fx[n], 10, 1, x, z);
    if (pd->sum == pd->target) {
        // Every plate lit on completion.
        for (int rr = 0; rr < 5; rr++)
            for (int cc = 0; cc < 5; cc++)
                if (!(pd->counted & (1u << (rr * 5 + cc))))
                    add_loc(world, g_addition_fx[g_numbers[rr][cc]], 10, 1,
                            g_pads[pad].x + cc, g_pads[pad].z + rr);
        pd->counted = 0x1FFFFFFu;
        solve_pad(world, raid, s, pad);
    } else if (pd->sum > pd->target) {
        puzzle_hit(world, raid);
        clear_addition(world, pd, pad);
    }
}

// ---------------------------------------------------------------------------
// Simon-says: the button shows five different plates, one a tick from the
// next; the raider steps them in order, counted on the tile they end a tick
// on. A wrong plate: the hit the tick after and the sequence is gone.

static int diamond_plate(int pad, int x, int z) {
    for (int i = 0; i < 9; i++)
        if (g_pads[pad].x + g_diamond[i][0] == x && g_pads[pad].z + g_diamond[i][1] == z)
            return i;
    return -1;
}

static void diamond_tile(int pad, int i, int *x, int *z) {
    *x = g_pads[pad].x + g_diamond[i][0];
    *z = g_pads[pad].z + g_diamond[i][1];
}

static void build_simon(RcWorld *world, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    pd->shown = -1;
    for (int i = 0; i < 9; i++) {
        int x, z;
        diamond_tile(pad, i, &x, &z);
        add_loc(world, LOC_SIMON, 22, 0, x, z);
    }
    add_loc(world, LOC_BUTTON, 10, 0, g_pads[pad].x - 2, g_pads[pad].z + 4);
}

static void simon_overlay(RcWorld *world, int pad, int i, int loc, bool on) {
    int x, z;
    diamond_tile(pad, i, &x, &z);
    if (on) add_loc(world, loc, 10, 0, x, z);
    else remove_loc(world, loc, x, z);
}

static void simon_push(RcWorld *world, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    // Whatever was showing goes; a new five.
    if (pd->shown > 0 && pd->shown <= 5) simon_overlay(world, pad, pd->seq[pd->shown - 1],
                                                       LOC_SIMON_SHOWN, false);
    uint16_t used = 0;
    for (int i = 0; i < 5; i++) {
        int p;
        do p = raid_rand(world, 9); while (used & (1u << p));
        used |= (uint16_t)(1u << p);
        pd->seq[i] = (int8_t)p;
    }
    pd->shown = 0;
    pd->progress = 0;
    pd->show_at = world->tick + 1;
}

static void simon_tick(RcWorld *world, ToaRaid *raid, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    for (int i = 0; i < 9; i++) {
        if (pd->stepped_until[i] && world->tick >= pd->stepped_until[i]) {
            pd->stepped_until[i] = 0;
            if (!pd->done) simon_overlay(world, pad, i, LOC_SIMON_STEPPED, false);
        }
    }
    if (pd->shown < 0 || pd->shown > 5 || world->tick < pd->show_at) return;
    if (pd->shown > 0) simon_overlay(world, pad, pd->seq[pd->shown - 1], LOC_SIMON_SHOWN, false);
    if (pd->shown < 5) simon_overlay(world, pad, pd->seq[pd->shown], LOC_SIMON_SHOWN, true);
    pd->shown++;
    pd->show_at = world->tick + 1;
    (void)raid;
}

static void simon_step(RcWorld *world, ToaRaid *raid, ScabState *s, int pad, int i) {
    ScabPad *pd = &s->pads[pad];
    if (pd->shown <= 5 || pd->progress < 0) return;   // no sequence to answer
    if (!pd->stepped_until[i]) simon_overlay(world, pad, i, LOC_SIMON_STEPPED, true);
    pd->stepped_until[i] = world->tick + 2;
    if (pd->seq[pd->progress] != i) {
        pd->progress = -1;
        pd->shown = -1;
        pd->hit_at = world->tick + 1;
        return;
    }
    if (++pd->progress < 5) return;
    for (int k = 0; k < 9; k++) {
        if (pd->stepped_until[k]) simon_overlay(world, pad, k, LOC_SIMON_STEPPED, false);
        pd->stepped_until[k] = 0;
        simon_overlay(world, pad, k, LOC_SIMON_SHOWN, true);
    }
    solve_pad(world, raid, s, pad);
}

// ---------------------------------------------------------------------------
// Obelisks: hit in their hidden order; a hit on any other puts the lit ones
// out. Rock falls come on the pad from the tick after its first hit until
// it is solved.

static void build_obelisks(RcWorld *world, ToaRaid *raid, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    int pool[5], n = 0;
    for (int i = 0; i < 6; i++) if (i != OBELISK_ALWAYS_LIT) pool[n++] = i;
    for (int i = 4; i > 0; i--) {
        int j = raid_rand(world, i + 1);
        int t = pool[i]; pool[i] = pool[j]; pool[j] = t;
    }
    for (int i = 0; i < 5; i++) pd->order[i] = (int8_t)pool[i];
    for (int i = 0; i < 6; i++) {
        int x = g_pads[pad].x + g_obelisks[i][0], z = g_pads[pad].z + g_obelisks[i][1];
        RcNpc *ob = toa_spawn(world, raid, TOA_SCABARAS,
                              i == OBELISK_ALWAYS_LIT ? NPC_OBELISK_LIT : NPC_OBELISK,
                              wx(x), wz(z), ROLE_OBELISK + pad * 8 + i, true, false);
        add_loc(world, LOC_OBELISK_BLOCKER, 10, 0, x, z);
        if (ob) pd->obelisks[i] = ob->uid;
    }
}

static void set_obelisk(RcWorld *world, ScabPad *pd, int i, bool lit) {
    RcNpc *ob = rc_npc_resolve(world, pd->obelisks[i]);
    int idx = rc_npc_def_find(lit ? NPC_OBELISK_LIT : NPC_OBELISK);
    if (ob && idx >= 0) rc_npc_set_form(ob, idx);
}

static void obelisk_hit(RcWorld *world, ToaRaid *raid, ScabState *s, int pad, int i) {
    ScabPad *pd = &s->pads[pad];
    if (pd->done || i == OBELISK_ALWAYS_LIT) return;
    if (!pd->next_rocks) pd->next_rocks = world->tick + 1;
    if (pd->order[pd->next] == i && !pd->flash_until[i]) {
        set_obelisk(world, pd, i, true);
        if (++pd->next == 5) {
            pd->next_rocks = 0;
            solve_pad(world, raid, s, pad);
        }
        return;
    }
    // Wrong: it flashes and every lit one goes out.
    for (int k = 0; k < pd->next; k++) set_obelisk(world, pd, pd->order[k], false);
    pd->next = 0;
    set_obelisk(world, pd, i, true);
    pd->flash_until[i] = world->tick + 2;
}

static void obelisk_tick(RcWorld *world, ToaRaid *raid, ScabState *s, int pad) {
    ScabPad *pd = &s->pads[pad];
    for (int i = 0; i < 6; i++) {
        if (!pd->flash_until[i] || world->tick < pd->flash_until[i]) continue;
        pd->flash_until[i] = 0;
        bool lit = false;
        for (int k = 0; k < pd->next; k++) lit |= pd->order[k] == i;
        if (!lit) set_obelisk(world, pd, i, false);
    }
    if (pd->done || !pd->next_rocks || world->tick < pd->next_rocks) return;
    pd->next_rocks = world->tick + ROCK_GAP_MIN + raid_rand(world, ROCK_GAP_SPAN);
    int n = 7 + raid_rand(world, 4);
    int damage = (PUZZLE_HIT_MIN + 1) * toa_damage_factor(raid, TOA_SCABARAS) / 1000;
    for (int k = 0; k < n; k++) {
        ToaHazard h = {
            .kind = TOA_HAZARD_STRIKE, .radius = 0, .room = TOA_SCABARAS,
            .x = (int16_t)wx(g_pads[pad].x + raid_rand(world, 5)),
            .y = (int16_t)wz(g_pads[pad].z - 1 + raid_rand(world, 7)), .plane = 0,
            .land_tick = world->tick + ROCK_DELAY,
            .min = (uint16_t)(damage * 4 / 5), .max = (uint16_t)damage,
        };
        toa_add_hazard(raid, &h);
    }
}

// ---------------------------------------------------------------------------
// Memory: two boards of 1-9; one open plate a board; with one open on each
// they are answered the tick after: a pair stays, a mismatch turns back.
// Solo starts with four pairs matched.

static void memory_tile(int board, int plate, int *x, int *z) {
    *x = 49 + 2 * (plate % 3);
    *z = (board ? 36 : 24) + 2 * (plate / 3);
}

static void memory_flip(RcWorld *world, ScabState *s, int board, int plate, bool face) {
    int x, z, n = s->memory[board][plate];
    memory_tile(board, plate, &x, &z);
    if (face) raid_replace_loc(world, LOC_MEMORY + n - 1, wx(x), wz(z), 0, LOC_FACE + n - 1);
    else raid_replace_loc(world, LOC_FACE + n - 1, wx(x), wz(z), 0, LOC_MEMORY + n - 1);
}

static void memory_matched(RcWorld *world, ScabState *s, int n) {
    s->matched |= (uint16_t)(1u << n);
    for (int b = 0; b < 2; b++) {
        for (int p = 0; p < 9; p++) {
            if (s->memory[b][p] != n) continue;
            int x, z;
            memory_tile(b, p, &x, &z);
            add_loc(world, g_memory_fx[n], 10, 1, x, z);
        }
    }
}

static void build_memory(RcWorld *world, ScabState *s) {
    for (int b = 0; b < 2; b++) {
        for (int p = 0; p < 9; p++) s->memory[b][p] = (int8_t)(p + 1);
        for (int p = 8; p > 0; p--) {
            int j = raid_rand(world, p + 1);
            int8_t t = s->memory[b][p];
            s->memory[b][p] = s->memory[b][j];
            s->memory[b][j] = t;
        }
        for (int p = 0; p < 9; p++) {
            int x, z;
            memory_tile(b, p, &x, &z);
            add_loc(world, LOC_MEMORY + s->memory[b][p] - 1, 22, 1, x, z);
        }
    }
    s->open[0] = s->open[1] = -1;
    // Solo: four pairs matched from the start.
    int pre = 0;
    while (pre < 4) {
        int n = 1 + raid_rand(world, 9);
        if (s->matched & (1u << n)) continue;
        for (int b = 0; b < 2; b++)
            for (int p = 0; p < 9; p++)
                if (s->memory[b][p] == n) memory_flip(world, s, b, p, true);
        memory_matched(world, s, n);
        pre++;
    }
}

static int memory_plate_at(const ScabState *s, int x, int z, int *board) {
    (void)s;
    if (x < 49 || x > 53 || (x - 49) % 2) return -1;
    for (int b = 0; b < 2; b++) {
        int z0 = b ? 36 : 24;
        if (z >= z0 && z <= z0 + 4 && (z - z0) % 2 == 0) {
            *board = b;
            return (z - z0) / 2 * 3 + (x - 49) / 2;
        }
    }
    return -1;
}

static void memory_open(RcWorld *world, ScabState *s, int board, int plate) {
    int n = s->memory[board][plate];
    if ((s->matched & (1u << n)) || s->open[board] == plate || s->answer_at) return;
    // A second plate on the same board closes the first, silently.
    if (s->open[board] >= 0) memory_flip(world, s, board, s->open[board], false);
    memory_flip(world, s, board, plate, true);
    s->open[board] = (int8_t)plate;
    if (s->open[0] >= 0 && s->open[1] >= 0) s->answer_at = world->tick + 1;
}

static void memory_tick(RcWorld *world, ToaRaid *raid, ScabState *s) {
    if (!s->answer_at || world->tick < s->answer_at) return;
    s->answer_at = 0;
    int n0 = s->memory[0][s->open[0]], n1 = s->memory[1][s->open[1]];
    if (n0 == n1) {
        memory_matched(world, s, n0);
    } else {
        memory_flip(world, s, 0, s->open[0], false);
        memory_flip(world, s, 1, s->open[1], false);
    }
    s->open[0] = s->open[1] = -1;
    if (s->matched != 0x3FE) return;
    for (int z = WALL_Z0; z <= WALL_Z1; z++) remove_loc(world, LOC_BARRIER, WALL_X, z);
    raid_message(world, "<col=229628>Puzzle 5 has been completed!");
    s->complete_at = world->tick + 1;
    (void)raid;
}

// ---------------------------------------------------------------------------
// Scarabs: a pair on S + 33 and every 27 after, one a lane, while fewer
// than two are out; from the west edge until all four pads are done.

static void spawn_scarabs(RcWorld *world, ToaRaid *raid, ScabState *s) {
    int alive = 0;
    for (int i = 0; i < MAX_SCARABS; i++) {
        RcNpc *sc = s->scarabs[i] ? rc_npc_resolve(world, s->scarabs[i]) : NULL;
        if (sc && !sc->is_dead) alive++;
        else s->scarabs[i] = 0;
    }
    bool east = all_pads_done(s);
    int first_lane = raid_rand(world, 2);
    for (int k = 0; k < 2 && alive < SCARAB_CAP; k++) {
        int lane = (first_lane + k) % 2;   // 0 south, 1 north
        int x, z;
        if (!east) {
            x = 13 + raid_rand(world, 3);
            z = (lane ? 37 : 25) + raid_rand(world, 3);
        } else {
            x = 30 + raid_rand(world, lane ? 2 : 3);
            z = lane ? 37 + raid_rand(world, 3) : 25 + raid_rand(world, 2);
        }
        int slot = -1;
        for (int i = 0; i < MAX_SCARABS && slot < 0; i++) if (!s->scarabs[i]) slot = i;
        if (slot < 0) break;
        RcNpc *sc = toa_spawn(world, raid, TOA_SCABARAS, NPC_SCARAB, wx(x), wz(z),
                              ROLE_SCARAB, true, true);
        if (!sc) continue;
        rc_combat_record_encounter_action(world, sc, false, sc->x, sc->y, COMBAT_NONE, 0,
                                          "Spawn");
        s->scarabs[slot] = sc->uid;
        s->scarab_attack[slot] = world->tick + 1;
        alive++;
    }
}

static void tick_scarabs(RcWorld *world, ToaRaid *raid, ScabState *s) {
    if (world->tick >= s->next_scarabs) {
        spawn_scarabs(world, raid, s);
        s->next_scarabs = world->tick + SCARAB_PERIOD;
    }
    RcPlayer *p = &world->player;
    for (int i = 0; i < MAX_SCARABS; i++) {
        RcNpc *sc = s->scarabs[i] ? rc_npc_resolve(world, s->scarabs[i]) : NULL;
        if (!sc || sc->is_dead || p->is_dead) continue;
        int d = raid_player_distance(world, sc);
        bool sight = rc_has_los(&world->map, sc->x, sc->y, p->x, p->y, 0);
        if (d > SCARAB_RANGE || !sight) {
            RcRouteTarget target = rc_route_target_rectangle(p->x, p->y, 1, 1, 1,
                                                             SCARAB_RANGE, false, true);
            rc_npc_route_request(world, sc, &target, RC_NPC_ROUTE_CHASE, false);
            continue;
        }
        if (world->tick < s->scarab_attack[i]) continue;
        // The shot lands floor((50 + 5d) / 30) later (59 at 1).
        int end = d <= 1 ? 59 : 50 + 5 * d;
        RcNpcScriptedAttack a = {.style = COMBAT_RANGED, .max_hit = SCARAB_MAX,
                                 .delay = end / 30, .protected_pct = 0, .key = "Ranged"};
        rc_combat_npc_scripted_attack(world, sc, &a);
        s->scarab_attack[i] = world->tick + SCARAB_RATE;
    }
}

// ---------------------------------------------------------------------------
// The raider's steps: each tile a step ended on last tick (a run's middle
// too) for the addition, the last for the rest.

static void tick_steps(RcWorld *world, ToaRaid *raid, ScabState *s) {
    const RcPlayer *p = &world->player;
    int n = p->movement_step_count;
    if (n <= 0 || p->is_dead) return;
    for (int k = 0; k < n; k++) {
        int x = lx_of(p->movement_step_x[k]), z = lz_of(p->movement_step_y[k]);
        int pad = pad_at(x, z);
        if (pad >= 0 && s->pads[pad].kind == PUZZLE_ADDITION && !s->pads[pad].done
                && pad_active(s, pad))
            addition_step(world, raid, s, pad, x, z);
    }
    int x = lx_of(p->x), z = lz_of(p->y);
    int pad = pad_at(x, z);
    if (pad >= 0 && !s->pads[pad].done) {
        ScabPad *pd = &s->pads[pad];
        int k = pd->kind == PUZZLE_LIGHTS ? ring_plate(pad, x, z)
              : pd->kind == PUZZLE_SIMON ? diamond_plate(pad, x, z) : -1;
        bool plate = k >= 0 || (pd->kind == PUZZLE_ADDITION && x - g_pads[pad].x <= 4
                                && z >= g_pads[pad].z && z <= g_pads[pad].z + 4);
        if (plate && !pad_active(s, pad)) {
            raid_message(world, "This device won't function yet.");
        } else if (k >= 0 && pd->kind == PUZZLE_LIGHTS) {
            uint8_t mask = (uint8_t)((1u << k) | (1u << ((k + 1) % 8)) | (1u << ((k + 7) % 8)));
            flip_plates(world, raid, s, pad, mask);
        } else if (k >= 0 && pd->kind == PUZZLE_SIMON) {
            simon_step(world, raid, s, pad, k);
        }
    }
    int board, plate = memory_plate_at(s, x, z, &board);
    if (plate >= 0) memory_open(world, s, board, plate);
}

// ---------------------------------------------------------------------------
// Ops.

static ScabState *active_state(RcWorld *world, ToaRaid **out_raid) {
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return NULL;
    ToaRoom *room = scab_room(raid);
    if (!(room->flags & TOA_ROOM_ENTERED) || (room->flags & TOA_ROOM_COMPLETE)) return NULL;
    if (out_raid) *out_raid = raid;
    return state_of(room);
}

static int target_pad(const RcPendingInteraction *pending, int *x, int *z) {
    *x = lx_of(pending->target.tile_x);
    *z = lz_of(pending->target.tile_y);
    for (int p = 0; p < PAD_COUNT; p++)
        if (*x == g_pads[p].x - 2 && *z == g_pads[p].z + 4) return p;
    return pad_at(*x, *z);
}

static RcInteractionHandlerResult op_flip(RcWorld *world, RcPlayer *player,
                                          const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid;
    ScabState *s = active_state(world, &raid);
    int x, z, pad = s ? target_pad(pending, &x, &z) : -1;
    if (pad < 0 || s->pads[pad].kind != PUZZLE_LIGHTS || s->pads[pad].done)
        return rc_interaction_result_complete();
    if (!pad_active(s, pad)) {
        raid_message(world, "This device won't function yet.");
        return rc_interaction_result_complete();
    }
    int k = ring_plate(pad, x, z);
    if (k < 0) return rc_interaction_result_complete();
    // One plate, for a flat 20 (wiki; op 5 is not recorded).
    toa_hit_player(world, raid, FLIP_DAMAGE);
    flip_plates(world, raid, s, pad, (uint8_t)(1u << k));
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_inspect(RcWorld *world, RcPlayer *player,
                                             const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    ScabState *s = active_state(world, NULL);
    int x, z, pad = s ? target_pad(pending, &x, &z) : -1;
    if (pad < 0 || s->pads[pad].kind != PUZZLE_ADDITION) return rc_interaction_result_complete();
    if (!pad_active(s, pad)) {
        raid_message(world, "This device won't function yet.");
        return rc_interaction_result_complete();
    }
    raid_message(world, "The number <col=ff3045>%d</col> has been hastily chipped into the stone.",
                 s->pads[pad].target);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_push(RcWorld *world, RcPlayer *player,
                                          const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    ScabState *s = active_state(world, NULL);
    int x, z, pad = s ? target_pad(pending, &x, &z) : -1;
    if (pad < 0 || s->pads[pad].kind != PUZZLE_SIMON || s->pads[pad].done)
        return rc_interaction_result_complete();
    if (!pad_active(s, pad)) {
        raid_message(world, "This device won't function yet.");
        return rc_interaction_result_complete();
    }
    simon_push(world, s, pad);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_activate(RcWorld *world, RcPlayer *player,
                                              const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    ScabState *s = active_state(world, NULL);
    int board, plate = s ? memory_plate_at(s, lx_of(pending->target.tile_x),
                                           lz_of(pending->target.tile_y), &board) : -1;
    if (plate >= 0) memory_open(world, s, board, plate);
    return rc_interaction_result_complete();
}

// "Hit": the raider's own attack on it; the room reads the hits.
static RcInteractionHandlerResult op_hit(RcWorld *world, RcPlayer *player,
                                         const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid;
    ScabState *s = active_state(world, &raid);
    if (!s) return rc_interaction_result_complete();
    int role = toa_room_npc_role(scab_room(raid), (RcNpcId)pending->target.entity_uid);
    int pad = (role - ROLE_OBELISK) / 8;
    if (role < ROLE_OBELISK || pad >= PAD_COUNT) return rc_interaction_result_complete();
    if (!pad_active(s, pad)) {
        raid_message(world, "This device won't function yet.");
        return rc_interaction_result_complete();
    }
    rc_combat_start_player_vs_npc(world, 0, pending->target.entity_uid);
    return rc_interaction_result_complete();
}

// The crawl hole: from (28,28) out on (28,36), from (28,36) out on (28,28),
// two ticks later.
static RcInteractionHandlerResult op_crawl(RcWorld *world, RcPlayer *player,
                                           const RcPendingInteraction *pending, void *ctx) {
    (void)ctx;
    ScabState *s = active_state(world, NULL);
    if (!s) return rc_interaction_result_complete();
    bool south = lz_of(pending->target.tile_y) == HOLE_SOUTH_Z;
    (void)player;
    rc_world_delay_player(world, 2);
    s->cross_at = world->tick + 2;
    s->cross_x = HOLE_X;
    s->cross_z = south ? HOLE_NORTH_Z + 1 : HOLE_SOUTH_Z - 1;
    return rc_interaction_result_complete();
}

// The stepping stone: onto it, and two ticks later to the far side.
static RcInteractionHandlerResult op_jump(RcWorld *world, RcPlayer *player,
                                          const RcPendingInteraction *pending, void *ctx) {
    (void)pending; (void)ctx;
    ScabState *s = active_state(world, NULL);
    if (!s) return rc_interaction_result_complete();
    int z = lz_of(player->y);
    if (lx_of(player->x) != STONE_X || (z != STONE_Z - 3 && z != STONE_Z + 3))
        return rc_interaction_result_complete();
    rc_world_relocate_player(world, wx(STONE_X), wz(STONE_Z), 0);
    rc_world_delay_player(world, 2);
    s->cross2_at = world->tick + 2;
    s->cross2_x = STONE_X;
    s->cross2_z = z < STONE_Z ? STONE_Z + 3 : STONE_Z - 3;
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void scab_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    ScabState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    // The four pad puzzles shuffled over the four pads.
    int kinds[PUZZLE_KINDS] = {PUZZLE_LIGHTS, PUZZLE_ADDITION, PUZZLE_SIMON, PUZZLE_OBELISKS};
    for (int i = PUZZLE_KINDS - 1; i > 0; i--) {
        int j = raid_rand(world, i + 1);
        int t = kinds[i]; kinds[i] = kinds[j]; kinds[j] = t;
    }
    for (int p = 0; p < PAD_COUNT; p++) {
        s->pads[p].kind = (uint8_t)kinds[p];
        s->pads[p].shown = -1;
        add_loc(world, LOC_BARRIER, 10, 3, g_pads[p].gate_x, g_pads[p].gate_z);
        switch (kinds[p]) {
        case PUZZLE_LIGHTS: build_lights(world, s, p); break;
        case PUZZLE_ADDITION: build_addition(world, s, p); break;
        case PUZZLE_SIMON: build_simon(world, s, p); break;
        case PUZZLE_OBELISKS: build_obelisks(world, raid, s, p); break;
        }
    }
    for (int z = WALL_Z0; z <= WALL_Z1; z++) add_loc(world, LOC_BARRIER, 10, 3, WALL_X, z);
    build_memory(world, s);
}

static void scab_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid;
    ScabState *s = state_of(room);
    s->start = world->tick;
    s->next_scarabs = world->tick + SCARAB_FIRST;
}

static void scab_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    ScabState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_ENTERED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    if (s->complete_at) {
        if (world->tick < s->complete_at) return;
        s->complete_at = 0;
        for (int i = 0; i < MAX_SCARABS; i++) {
            if (s->scarabs[i] && rc_npc_resolve(world, s->scarabs[i]))
                rc_npc_remove(world, s->scarabs[i]);
            s->scarabs[i] = 0;
        }
        for (int i = 0; i < TOA_MAX_HAZARDS; i++)
            if (raid->hazards[i].room == TOA_SCABARAS) raid->hazards[i].kind = 0;
        toa_complete_room(world, raid, TOA_SCABARAS);
        return;
    }
    if (s->cross_at && world->tick >= s->cross_at) {
        s->cross_at = 0;
        rc_world_relocate_player(world, wx(s->cross_x), wz(s->cross_z), 0);
    }
    if (s->cross2_at && world->tick >= s->cross2_at) {
        s->cross2_at = 0;
        rc_world_relocate_player(world, wx(s->cross2_x), wz(s->cross2_z), 0);
    }
    tick_steps(world, raid, s);
    for (int p = 0; p < PAD_COUNT; p++) {
        ScabPad *pd = &s->pads[p];
        if (pd->hit_at && world->tick >= pd->hit_at) {
            pd->hit_at = 0;
            puzzle_hit(world, raid);
        }
        if (pd->kind == PUZZLE_SIMON) simon_tick(world, raid, s, p);
        if (pd->kind == PUZZLE_OBELISKS) obelisk_tick(world, raid, s, p);
    }
    memory_tick(world, raid, s);
    if (room->flags & TOA_ROOM_STARTED) tick_scarabs(world, raid, s);
}

static void scab_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                         const RcPendingHit *hit, int damage) {
    (void)hit; (void)damage;
    if (role < ROLE_OBELISK) return;
    ScabState *s = state_of(room);
    int pad = (role - ROLE_OBELISK) / 8, i = (role - ROLE_OBELISK) % 8;
    if (pad >= PAD_COUNT || i >= 6) return;
    // The obelisk never falls; the raider's attack ends with the hit.
    npc->current_hp = npc->spawn_hp;
    rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                         RC_COMBAT_STATE_CANCELLED);
    if (pad_active(s, pad)) obelisk_hit(world, raid, s, pad, i);
}

static void scab_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role) {
    (void)world; (void)raid; (void)room;
    // A scarab is removed 4 after its death.
    if (role == ROLE_SCARAB) npc->death_timer = 4;
}

const ToaRoomOps toa_scabaras_ops = {
    .enter = scab_enter,
    .start = scab_start,
    .tick = scab_tick,
    .npc_hit = scab_npc_hit,
    .npc_died = scab_npc_died,
};

int toa_scabaras_register(RcWorld *world) {
    int ok = raid_register_object(world, LOC_LIGHT, OP_FLIP, op_flip)
        && raid_register_object(world, LOC_TABLET, 0, op_inspect)
        && raid_register_object(world, LOC_BUTTON, 0, op_push)
        && raid_register_object(world, LOC_HOLE, 0, op_crawl)
        && raid_register_object_approach(world, LOC_STONE, 0, 3, op_jump)
        && raid_register_npc(world, NPC_OBELISK, 1, op_hit);
    for (int n = 0; ok && n < 9; n++) ok = raid_register_object(world, LOC_MEMORY + n, 0, op_activate);
    return ok;
}
