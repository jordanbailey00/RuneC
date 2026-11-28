#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/coordinates.h"
#include "../../rc-core/interaction.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"

#include <string.h>

// Zebak, the Path of Crondis's boss. The rhythm, attacks, lobs, waves,
// jugs, boulders and roar are read from RSProx recordings
// (rsprox-analysis/toa/zebak.md, invocations.md, damage.md). Where a
// recording gives no table (most lob layouts, pool and roar damage) the
// value is an estimate, marked here and in rc-content/README.md 2.3.
// Tiles are square-local (61_84); Zebak lies in the water to the west and
// the raider fights from the island.

enum {
    NPC_ZEBAK = 11730,
    NPC_TAIL = 11731,
    NPC_ZEBAK_ENRAGED = 11732,
    NPC_ZEBAK_DEAD = 11733,
    NPC_TAIL_DEAD = 11734,
    NPC_JUG = 11735,
    NPC_JUG_ROLLING = 11736,
    NPC_BOULDER = 11737,
    NPC_WAVE = 11738,
    LOC_BLOCKER = 3192,            // invisible_type8_blocking_size9
    LOC_POOL_FIRST = 45570,        // toa_zebak_vomit01..07
    LOC_POOL_COUNT = 7,
    LOC_NONBLOCKING = 29733,
    ZEBAK_X = 14, ZEBAK_Y = 28,
    TAIL_X = 5, TAIL_Y = 27,
    ISLAND_X0 = 23, ISLAND_X1 = 38, ISLAND_Y0 = 22, ISLAND_Y1 = 42,
    WAVE_X0 = 19, WAVE_X1 = 39,
    WAVE_SOUTH_Y = 21, WAVE_NORTH_Y = 43,
    BASIC_GAP = 7, ENRAGED_GAP = 4,
    BASIC_MAX = 16,                // split shot, both styles (wiki 16/16)
    WAVE_MIN = 6, WAVE_MAX = 10,   // times the damage factor
    ROAR_BASE = 20,                // estimate: recorded 22-56 at higher levels
    POOL_BASE = 12,                // estimate: 1 at Entry, 1-29 at a capped raid
    ROLE_ZEBAK = 1, ROLE_TAIL = 2, ROLE_JUG = 3, ROLE_BOULDER = 4, ROLE_WAVE = 5,
    ROLE_DEAD = 6,
    MAX_POOLS = 96, MAX_JUGS = 16, MAX_BOULDERS = 4, MAX_WAVES = 3,
};

// Every poison lob throws these five jugs (14 of 14 recorded lobs).
static const int8_t g_poison_jugs[5][2] = {{26, 32}, {27, 32}, {30, 25}, {31, 26}, {33, 38}};
// The first boulder lob's one fully recorded jug layout (RSProx 4292).
static const int8_t g_boulder_jugs[7][2] = {
    {25, 27}, {25, 38}, {32, 30}, {34, 38}, {35, 31}, {36, 32}, {36, 33}};

typedef struct {
    int32_t loc;
    int8_t x, y;
    int8_t rotation;
    bool live;
} ZebakPool;

typedef struct {
    RcNpcId uid;
    int8_t dx, dy;           // rolling, a tile a tick; 0,0 at rest
} ZebakJug;

typedef struct {
    bool active, north;
    int8_t y;                // the row it is on
    int8_t gap_x, gap_w;
    RcNpcId uids[21];
} ZebakWave;

typedef struct {
    RcTick next_attack;
    int basics_left;
    bool boulder_next;        // the next special
    int poison_lobs, boulder_lobs;
    bool enraged;
    RcTick dead_at;
    // A lob in flight: what lands on `land`.
    RcTick lob_land;
    bool lob_boulders;
    int8_t land_x[24], land_y[24];
    uint8_t land_count;
    int8_t jug_x[10], jug_y[10];
    uint8_t jug_count;
    int8_t boulder_x[3], boulder_y[3];
    uint8_t boulder_count;
    RcTick hop_tick;          // the landings' hops pool the tick after
    int8_t hop_x[64], hop_y[64];
    uint8_t hop_count;
    // The tail attack, rock fall and three waves after a poison lob.
    RcTick tail_tick;
    RcTick wave_tick[3];
    bool waves_north;
    ZebakWave waves[MAX_WAVES];
    // Boulders and the roar.
    RcTick roar_tick;
    RcTick boulders_gone;
    // Knockbacks and hits that land the tick after.
    RcTick hit_tick;
    int hit_damage;
    ZebakPool pools[MAX_POOLS];
    ZebakJug jugs[MAX_JUGS];
    RcNpcId boulders[MAX_BOULDERS];
} ZebakState;
TOA_STATE_FITS(ZebakState);

static ZebakState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(ZebakState, room); }
static int wx(int lx) { return toa_room_x(TOA_ZEBAK, lx); }
static int wy(int ly) { return toa_room_y(TOA_ZEBAK, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_ZEBAK, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_ZEBAK, 0); }

static bool on_island(int x, int y) {
    return x >= ISLAND_X0 && x <= ISLAND_X1 && y >= ISLAND_Y0 && y <= ISLAND_Y1;
}

static void set_form(RcNpc *npc, int npc_id) {
    int idx = rc_npc_def_find(npc_id);
    if (npc && idx >= 0) rc_npc_set_form(npc, idx);
}

static void act(RcWorld *world, RcNpc *npc, const char *key) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, npc->x, npc->y,
                                          COMBAT_NONE, 0, key);
}

// Zebak and his tail always play their sequences on the same tick.
static void both_act(RcWorld *world, ToaRoom *room, const char *key) {
    act(world, toa_room_npc(world, room, ROLE_ZEBAK), key);
    act(world, toa_room_npc(world, room, ROLE_TAIL), key);
}

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_ZEBAK) / 1000;
}

// ---------------------------------------------------------------------------
// Pools.

static ZebakPool *pool_at(ZebakState *s, int x, int y) {
    for (int i = 0; i < MAX_POOLS; i++)
        if (s->pools[i].live && s->pools[i].x == x && s->pools[i].y == y)
            return &s->pools[i];
    return NULL;
}

static void add_pool(RcWorld *world, ZebakState *s, int x, int y) {
    if (!on_island(x, y) || pool_at(s, x, y)) return;
    for (int i = 0; i < MAX_POOLS; i++) {
        ZebakPool *p = &s->pools[i];
        if (p->live) continue;
        p->x = (int8_t)x;
        p->y = (int8_t)y;
        p->loc = LOC_POOL_FIRST + raid_rand(world, LOC_POOL_COUNT);
        p->rotation = (int8_t)raid_rand(world, 4);
        p->live = raid_add_loc(world, p->loc, 10, p->rotation, wx(x), wy(y), 0, NULL);
        return;
    }
}

// A wave or a jug's splash reaching the tile clears its pool.
static void clear_pool(RcWorld *world, ZebakState *s, int x, int y) {
    ZebakPool *p = pool_at(s, x, y);
    if (!p) return;
    raid_remove_loc(world, p->loc, wx(x), wy(y), 0);
    p->live = false;
}

// Each landing pools and spits more: with Upset Stomach six tiles of the
// 5x5 around it, without it four of the eight beside it.
static void poison_landing(RcWorld *world, ToaRaid *raid, ZebakState *s, int x, int y) {
    add_pool(world, s, x, y);
    bool upset = toa_invocation(raid, TOA_INV_UPSET_STOMACH);
    int want = upset ? 6 : 4;
    int reach = upset ? 2 : 1;
    for (int tries = 0; tries < 40 && want > 0 && s->hop_count < 64; tries++) {
        int hx = x - reach + raid_rand(world, 2 * reach + 1);
        int hy = y - reach + raid_rand(world, 2 * reach + 1);
        if ((hx == x && hy == y) || !on_island(hx, hy)) continue;
        bool dup = false;
        for (int i = 0; i < s->hop_count; i++)
            if (s->hop_x[i] == hx && s->hop_y[i] == hy) dup = true;
        if (dup) continue;
        s->hop_x[s->hop_count] = (int8_t)hx;
        s->hop_y[s->hop_count] = (int8_t)hy;
        s->hop_count++;
        want--;
    }
}

// ---------------------------------------------------------------------------
// Jugs.

static ZebakJug *jug_for(ZebakState *s, RcNpcId uid) {
    for (int i = 0; i < MAX_JUGS; i++)
        if (s->jugs[i].uid == uid) return &s->jugs[i];
    return NULL;
}

static void add_jug(RcWorld *world, ToaRaid *raid, ZebakState *s, int x, int y) {
    for (int i = 0; i < MAX_JUGS; i++) {
        if (s->jugs[i].uid) continue;
        RcNpc *jug = toa_spawn(world, raid, TOA_ZEBAK, NPC_JUG, wx(x), wy(y),
                               ROLE_JUG, true, false);
        if (jug) s->jugs[i] = (ZebakJug){.uid = jug->uid};
        return;
    }
}

// A broken jug splashes the 3x3 around it (5x5 without Upset Stomach) and
// clears the pools there.
static void break_jug(RcWorld *world, ToaRaid *raid, ZebakState *s, ZebakJug *j) {
    RcNpc *jug = rc_npc_resolve(world, j->uid);
    if (jug) {
        int x = lx_of(jug->x), y = ly_of(jug->y);
        int r = toa_invocation(raid, TOA_INV_UPSET_STOMACH) ? 1 : 2;
        for (int dy = -r; dy <= r; dy++)
            for (int dx = -r; dx <= r; dx++) clear_pool(world, s, x + dx, y + dy);
        rc_npc_remove(world, j->uid);
    }
    memset(j, 0, sizeof(*j));
}

static bool jug_tile_free(RcWorld *world, ZebakState *s, int x, int y) {
    if (!on_island(x, y) || !raid_tile_walkable(world, wx(x), wy(y), 0)) return false;
    for (int i = 0; i < MAX_JUGS; i++) {
        RcNpc *other = s->jugs[i].uid ? rc_npc_resolve(world, s->jugs[i].uid) : NULL;
        if (other && lx_of(other->x) == x && ly_of(other->y) == y) return false;
    }
    return true;
}

static void move_npc(RcWorld *world, RcNpc *npc, int x, int y) {
    RcRouteTarget target = rc_route_target_point(x, y);
    rc_npc_route_request(world, npc, &target, RC_NPC_ROUTE_SCRIPTED, true);
}

// Pushed or pulled, a jug rolls a tile a tick until something stops it.
static void tick_jugs(RcWorld *world, ZebakState *s) {
    for (int i = 0; i < MAX_JUGS; i++) {
        ZebakJug *j = &s->jugs[i];
        if (!j->uid || (!j->dx && !j->dy)) continue;
        RcNpc *jug = rc_npc_resolve(world, j->uid);
        if (!jug) {
            memset(j, 0, sizeof(*j));
            continue;
        }
        int nx = lx_of(jug->x) + j->dx, ny = ly_of(jug->y) + j->dy;
        if (!jug_tile_free(world, s, nx, ny)) {
            j->dx = j->dy = 0;
            set_form(jug, NPC_JUG);
            continue;
        }
        move_npc(world, jug, wx(nx), wy(ny));
    }
}

static RcInteractionHandlerResult jug_op(RcWorld *world, RcPlayer *player,
                                         const RcPendingInteraction *pending,
                                         void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    ZebakState *s = state_of(&raid->rooms[TOA_ZEBAK]);
    ZebakJug *j = jug_for(s, (RcNpcId)pending->target.entity_uid);
    RcNpc *jug = j ? rc_npc_resolve(world, j->uid) : NULL;
    if (!jug) return rc_interaction_result_complete();
    int option = (int)pending->op - (int)RC_INTERACTION_OP1;
    if (option == 3) {  // Hit: it breaks
        break_jug(world, raid, s, j);
        return rc_interaction_result_complete();
    }
    int dx = jug->x > player->x ? 1 : jug->x < player->x ? -1 : 0;
    int dy = jug->y > player->y ? 1 : jug->y < player->y ? -1 : 0;
    if (option == 2) {  // Pull: towards the raider
        dx = -dx;
        dy = -dy;
    }
    if (dx && dy) dy = 0;  // a jug rolls straight
    j->dx = (int8_t)dx;
    j->dy = (int8_t)dy;
    set_form(jug, NPC_JUG_ROLLING);
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// Lobs: jugs, poison and (after the boulder lob) boulders, all landing 5
// ticks after leaving Zebak.

static void random_island_tiles(RcWorld *world, ZebakState *s, int count) {
    for (int tries = 0; tries < 200 && count > 0 && s->land_count < 24; tries++) {
        int x = ISLAND_X0 + raid_rand(world, ISLAND_X1 - ISLAND_X0 + 1);
        int y = ISLAND_Y0 + raid_rand(world, ISLAND_Y1 - ISLAND_Y0 + 1);
        bool dup = false;
        for (int i = 0; i < s->land_count; i++)
            if (s->land_x[i] == x && s->land_y[i] == y) dup = true;
        if (dup) continue;
        s->land_x[s->land_count] = (int8_t)x;
        s->land_y[s->land_count] = (int8_t)y;
        s->land_count++;
        count--;
    }
}

// The first poison lob's acid is ten tiles, the second's sixteen
// (recorded counts; the tiles are not in the notes, so they are drawn).
static void poison_lob(RcWorld *world, ToaRaid *raid, ToaRoom *room, ZebakState *s) {
    (void)raid;
    both_act(world, room, "Lob");
    s->lob_land = world->tick + 5;
    s->lob_boulders = false;
    s->land_count = 0;
    random_island_tiles(world, s, s->poison_lobs == 0 ? 10 : 16);
    s->jug_count = 5;
    for (int i = 0; i < 5; i++) {
        s->jug_x[i] = g_poison_jugs[i][0];
        s->jug_y[i] = g_poison_jugs[i][1];
    }
    s->boulder_count = 0;
    s->poison_lobs++;
    // The tail attack 5 after, rock fall 2 after that, waves 7 apart.
    s->tail_tick = world->tick + 5;
    for (int w = 0; w < 3; w++) s->wave_tick[w] = s->tail_tick + 9 + 7 * (RcTick)w;
    // The first set from the south, the second from the north (5 of 5
    // kills); later sets alternate (not recorded).
    s->waves_north = s->poison_lobs % 2 == 0;
    s->next_attack = world->tick + 15;
}

static void boulder_lob(RcWorld *world, ToaRaid *raid, ToaRoom *room, ZebakState *s) {
    (void)raid;
    both_act(world, room, "Lob");
    s->lob_land = world->tick + 5;
    s->lob_boulders = true;
    s->land_count = 0;
    random_island_tiles(world, s, s->boulder_lobs == 0 ? 6 : 8);
    if (s->boulder_lobs == 0) {
        s->jug_count = 7;
        for (int i = 0; i < 7; i++) {
            s->jug_x[i] = g_boulder_jugs[i][0];
            s->jug_y[i] = g_boulder_jugs[i][1];
        }
    } else {
        s->jug_count = 0;
        for (int i = 0; i < 8; i++) {
            s->jug_x[i] = (int8_t)(ISLAND_X0 + 2 + raid_rand(world, 12));
            s->jug_y[i] = (int8_t)(ISLAND_Y0 + 2 + raid_rand(world, 17));
            s->jug_count++;
        }
    }
    // 2-3 boulders: the first lob's in x 23..25, z 29..35; later x 28..30,
    // z 27..37.
    s->boulder_count = (uint8_t)(2 + raid_rand(world, 2));
    for (int i = 0; i < s->boulder_count; i++) {
        bool first = s->boulder_lobs == 0;
        s->boulder_x[i] = (int8_t)((first ? 23 : 28) + raid_rand(world, 3));
        s->boulder_y[i] = (int8_t)(first ? 29 + raid_rand(world, 7) : 27 + raid_rand(world, 11));
    }
    s->boulder_lobs++;
    s->roar_tick = world->tick + 31;
    s->next_attack = world->tick + 10;
}

static void land_lob(RcWorld *world, ToaRaid *raid, ZebakState *s) {
    s->lob_land = 0;
    s->hop_count = 0;
    for (int i = 0; i < s->land_count; i++)
        poison_landing(world, raid, s, s->land_x[i], s->land_y[i]);
    s->hop_tick = world->tick + 1;
    for (int i = 0; i < s->jug_count; i++)
        if (jug_tile_free(world, s, s->jug_x[i], s->jug_y[i]))
            add_jug(world, raid, s, s->jug_x[i], s->jug_y[i]);
    for (int i = 0; i < s->boulder_count; i++) {
        for (int b = 0; b < MAX_BOULDERS; b++) {
            if (s->boulders[b]) continue;
            RcNpc *boulder = toa_spawn(world, raid, TOA_ZEBAK, NPC_BOULDER,
                                       wx(s->boulder_x[i]), wy(s->boulder_y[i]),
                                       ROLE_BOULDER, true, false);
            if (boulder) s->boulders[b] = boulder->uid;
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Waves: 21 tiles of the row less a 2-tile gap (3 one time in four), a tile a
// tick across the island. A raider ending a tick on one is thrown three
// tiles on and hit the tick after.

static void start_wave(RcWorld *world, ToaRaid *raid, ZebakState *s, bool north) {
    for (int w = 0; w < MAX_WAVES; w++) {
        ZebakWave *wave = &s->waves[w];
        if (wave->active) continue;
        memset(wave, 0, sizeof(*wave));
        wave->active = true;
        wave->north = north;
        wave->y = (int8_t)(north ? WAVE_NORTH_Y : WAVE_SOUTH_Y);
        wave->gap_w = (int8_t)(raid_rand(world, 4) == 0 ? 3 : 2);
        wave->gap_x = (int8_t)(WAVE_X0 + raid_rand(world, WAVE_X1 - WAVE_X0 + 2 - wave->gap_w));
        for (int x = WAVE_X0; x <= WAVE_X1; x++) {
            if (x >= wave->gap_x && x < wave->gap_x + wave->gap_w) continue;
            RcNpc *npc = toa_spawn(world, raid, TOA_ZEBAK, NPC_WAVE, wx(x), wy(wave->y),
                                   ROLE_WAVE, true, false);
            if (npc) wave->uids[x - WAVE_X0] = npc->uid;
        }
        return;
    }
}

static bool in_wave(const ZebakWave *wave, int x, int y) {
    return wave->active && y == wave->y && x >= WAVE_X0 && x <= WAVE_X1
        && !(x >= wave->gap_x && x < wave->gap_x + wave->gap_w);
}

static void tick_waves(RcWorld *world, ToaRaid *raid, ZebakState *s) {
    RcPlayer *p = &world->player;
    for (int w = 0; w < MAX_WAVES; w++) {
        ZebakWave *wave = &s->waves[w];
        if (!wave->active) continue;
        int step = wave->north ? -1 : 1;
        int ny = wave->y + step;
        bool gone = wave->north ? ny < WAVE_SOUTH_Y - 2 : ny > WAVE_NORTH_Y + 2;
        for (int x = WAVE_X0; x <= WAVE_X1; x++) {
            RcNpcId uid = wave->uids[x - WAVE_X0];
            RcNpc *npc = uid ? rc_npc_resolve(world, uid) : NULL;
            if (!npc) continue;
            if (gone) rc_npc_remove(world, uid);
            else move_npc(world, npc, wx(x), wy(ny));
        }
        if (gone) {
            memset(wave, 0, sizeof(*wave));
            continue;
        }
        wave->y = (int8_t)ny;
        // The row it reaches: pools cleared, jugs carried along.
        for (int x = WAVE_X0; x <= WAVE_X1; x++) {
            if (!in_wave(wave, x, ny)) continue;
            clear_pool(world, s, x, ny);
            for (int j = 0; j < MAX_JUGS; j++) {
                RcNpc *jug = s->jugs[j].uid ? rc_npc_resolve(world, s->jugs[j].uid) : NULL;
                if (!jug || lx_of(jug->x) != x || ly_of(jug->y) != ny) continue;
                if (on_island(x, ny + step)) move_npc(world, jug, jug->x, wy(ny + step));
                else break_jug(world, raid, s, &s->jugs[j]);
            }
        }
        if (!p->is_dead && in_wave(wave, lx_of(p->x), ly_of(p->y)) && !s->hit_tick) {
            int ty = ly_of(p->y) + 3 * step;
            if (ty > ISLAND_Y1) ty = ISLAND_Y1;
            if (ty < ISLAND_Y0) ty = ISLAND_Y0;
            s->hit_tick = world->tick + 1;
            s->hit_damage = scaled(raid, WAVE_MIN + raid_rand(world, WAVE_MAX - WAVE_MIN + 1));
            rc_world_relocate_player(world, p->x, wy(ty), 0);
        }
    }
}

// ---------------------------------------------------------------------------
// The roar: three sweeps of the island 3, 5 and 7 ticks after it. A raider
// not sheltered behind a boulder (the three tiles east of it) is knocked a
// tile or two and hit the tick after. Jugs break on the second sweep;
// boulders crumble 9 after the roar and go at 12.

static bool sheltered(const RcWorld *world, const ZebakState *s, int x, int y) {
    for (int b = 0; b < MAX_BOULDERS; b++) {
        const RcNpc *boulder = s->boulders[b]
            ? rc_npc_resolve_const(world, s->boulders[b]) : NULL;
        if (!boulder) continue;
        int bx = lx_of(boulder->x), by = ly_of(boulder->y);
        if (y == by && x > bx && x <= bx + 3) return true;
    }
    return false;
}

static void roar_sweep(RcWorld *world, ToaRaid *raid, ZebakState *s) {
    RcPlayer *p = &world->player;
    int x = lx_of(p->x), y = ly_of(p->y);
    if (p->is_dead || !on_island(x, y) || sheltered(world, s, x, y) || s->hit_tick)
        return;
    static const int8_t pushes[6][2] = {{1, 0}, {-1, 0}, {0, 2}, {0, -2}, {1, 2}, {2, 0}};
    for (int tries = 0; tries < 6; tries++) {
        const int8_t *d = pushes[raid_rand(world, 6)];
        if (on_island(x + d[0], y + d[1])) {
            rc_world_relocate_player(world, wx(x + d[0]), wy(y + d[1]), 0);
            break;
        }
    }
    s->hit_tick = world->tick + 1;
    s->hit_damage = scaled(raid, ROAR_BASE);
}

static void tick_roar(RcWorld *world, ToaRaid *raid, ToaRoom *room, ZebakState *s) {
    if (!s->roar_tick) return;
    RcTick r = s->roar_tick;
    if (world->tick == r) {
        both_act(world, room, "Roar");
        // Then the cycle again: 3-4 basics and a poison lob.
        s->basics_left = 3 + raid_rand(world, 2);
        s->boulder_next = false;
        s->next_attack = r + 11;
    }
    if (world->tick == r + 3 || world->tick == r + 5 || world->tick == r + 7)
        roar_sweep(world, raid, s);
    if (world->tick == r + 5)
        for (int j = 0; j < MAX_JUGS; j++)
            if (s->jugs[j].uid) break_jug(world, raid, s, &s->jugs[j]);
    if (world->tick >= r + 12) {
        for (int b = 0; b < MAX_BOULDERS; b++) {
            if (s->boulders[b] && rc_npc_resolve(world, s->boulders[b]))
                rc_npc_remove(world, s->boulders[b]);
            s->boulders[b] = 0;
        }
        s->roar_tick = 0;
    }
}

// ---------------------------------------------------------------------------
// Attacks.

// The split shot: magic or ranged, the hit 8 ticks after the swing. A
// matching protection prayer blocks it.
static void basic_attack(RcWorld *world, ToaRaid *raid, ToaRoom *room, ZebakState *s) {
    RcNpc *zebak = toa_room_npc(world, room, ROLE_ZEBAK);
    if (!zebak) return;
    bool magic = raid_rand(world, 2) == 0;
    RcNpcScriptedAttack a = {
        .style = magic ? COMBAT_MAGIC : COMBAT_RANGED,
        .max_hit = scaled(raid, BASIC_MAX),
        .delay = 8,
        .protected_pct = 0,
        .key = magic ? "Magic" : "Ranged",
    };
    rc_combat_npc_scripted_attack(world, zebak, &a);
    act(world, toa_room_npc(world, room, ROLE_TAIL), "Swing");
    s->next_attack = world->tick + (s->enraged ? ENRAGED_GAP : BASIC_GAP);
}

static void next_attack(RcWorld *world, ToaRaid *raid, ToaRoom *room, ZebakState *s) {
    // No basic from the roar until 11 ticks after it.
    if (s->roar_tick && world->tick >= s->roar_tick) {
        s->next_attack = s->roar_tick + 11;
        return;
    }
    if (s->basics_left > 0 || s->roar_tick) {
        if (s->basics_left > 0) s->basics_left--;
        basic_attack(world, raid, room, s);
        return;
    }
    if (s->boulder_next) {
        boulder_lob(world, raid, room, s);
    } else {
        poison_lob(world, raid, room, s);
        s->boulder_next = true;
        s->basics_left = 5 + raid_rand(world, 2);
    }
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void zebak_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    ZebakState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    if (toa_room_npc(world, room, ROLE_ZEBAK)) return;
    toa_spawn(world, raid, TOA_ZEBAK, NPC_ZEBAK, wx(ZEBAK_X), wy(ZEBAK_Y), ROLE_ZEBAK,
              true, true);
    toa_spawn(world, raid, TOA_ZEBAK, NPC_TAIL, wx(TAIL_X), wy(TAIL_Y), ROLE_TAIL,
              true, false);
    raid_add_loc(world, LOC_BLOCKER, 10, 0, wx(ZEBAK_X), wy(ZEBAK_Y), 0, NULL);
}

static void zebak_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid;
    ZebakState *s = state_of(room);
    // The first basic 8-11 ticks after the crystal (E+14..17 recorded).
    s->next_attack = world->tick + 8 + raid_rand(world, 4);
    s->basics_left = 3 + raid_rand(world, 2);
    s->boulder_next = false;
}

static void zebak_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    ZebakState *s = state_of(room);
    RcPlayer *p = &world->player;
    if (!(room->flags & TOA_ROOM_STARTED)) return;
    if (s->dead_at) {
        // His body and tail stay as their dead forms.
        if (world->tick == s->dead_at) {
            RcNpc *tail = toa_room_npc(world, room, ROLE_TAIL);
            if (tail) rc_npc_remove(world, tail->uid);
            toa_spawn(world, raid, TOA_ZEBAK, NPC_ZEBAK_DEAD, wx(ZEBAK_X),
                      wy(ZEBAK_Y), ROLE_DEAD, true, false);
            toa_spawn(world, raid, TOA_ZEBAK, NPC_TAIL_DEAD, wx(TAIL_X), wy(TAIL_Y),
                      ROLE_DEAD, true, false);
        }
        return;
    }
    RcNpc *zebak = toa_room_npc(world, room, ROLE_ZEBAK);
    if (!zebak) return;
    // Enraged at a quarter of his hitpoints, with an attack the same tick.
    if (!s->enraged && zebak->current_hp * 4 <= zebak->spawn_hp) {
        s->enraged = true;
        set_form(zebak, NPC_ZEBAK_ENRAGED);
        s->next_attack = world->tick;
    }
    if (s->hit_tick && world->tick >= s->hit_tick) {
        toa_hit_player(world, raid, s->hit_damage);
        s->hit_tick = 0;
    }
    if (world->tick >= s->next_attack && !p->is_dead) next_attack(world, raid, room, s);
    if (s->lob_land && world->tick >= s->lob_land) land_lob(world, raid, s);
    if (s->hop_tick && world->tick >= s->hop_tick) {
        for (int i = 0; i < s->hop_count; i++) add_pool(world, s, s->hop_x[i], s->hop_y[i]);
        s->hop_tick = 0;
        s->hop_count = 0;
    }
    if (s->tail_tick && world->tick == s->tail_tick) {
        both_act(world, room, "Tail");
        s->tail_tick = 0;
    }
    for (int w = 0; w < 3; w++) {
        if (s->wave_tick[w] && world->tick == s->wave_tick[w]) {
            start_wave(world, raid, s, s->waves_north);
            s->wave_tick[w] = 0;
        }
    }
    tick_waves(world, raid, s);
    tick_jugs(world, s);
    tick_roar(world, raid, room, s);
    // A raider in a pool is poisoned and hit every tick they stay.
    ZebakPool *pool = pool_at(s, lx_of(p->prev_x), ly_of(p->prev_y));
    if (pool && !p->is_dead && pool_at(s, lx_of(p->x), ly_of(p->y))) {
        int max = POOL_BASE * (toa_damage_factor(raid, TOA_ZEBAK) - 1000) / 1000 + 1;
        toa_hit_player(world, raid, 1 + raid_rand(world, max > 1 ? max : 1));
    }
}

static void zebak_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc,
                           int role) {
    ZebakState *s = state_of(room);
    if (role == ROLE_JUG) {
        ZebakJug *j = jug_for(s, npc->uid);
        if (j) break_jug(world, raid, s, j);
        return;
    }
    if (role != ROLE_ZEBAK || s->dead_at) return;
    s->dead_at = world->tick + 4;
    act(world, toa_room_npc(world, room, ROLE_TAIL), "Death");
    for (int w = 0; w < MAX_WAVES; w++) {
        for (int x = 0; x < 21; x++)
            if (s->waves[w].uids[x] && rc_npc_resolve(world, s->waves[w].uids[x]))
                rc_npc_remove(world, s->waves[w].uids[x]);
        memset(&s->waves[w], 0, sizeof(s->waves[w]));
    }
    for (int j = 0; j < MAX_JUGS; j++)
        if (s->jugs[j].uid) break_jug(world, raid, s, &s->jugs[j]);
    for (int i = 0; i < MAX_POOLS; i++)
        if (s->pools[i].live) clear_pool(world, s, s->pools[i].x, s->pools[i].y);
    s->roar_tick = 0;
    s->hit_tick = 0;
    toa_complete_room(world, raid, TOA_ZEBAK);
}

const ToaRoomOps toa_zebak_ops = {
    .enter = zebak_enter,
    .start = zebak_start,
    .tick = zebak_tick,
    .npc_died = zebak_npc_died,
};

int toa_zebak_register(RcWorld *world) {
    int ok = 1;
    static const int ops[3] = {0, 2, 3};
    for (int i = 0; i < 3; i++) ok &= raid_register_npc(world, NPC_JUG, ops[i], jug_op);
    return ok;
}
