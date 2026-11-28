#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/coordinates.h"
#include "../../rc-core/interaction.h"
#include "../../rc-core/items.h"
#include "../../rc-core/pathfinding.h"

#include <string.h>

// Path of Crondis: carry water to the Palm of Resourcefulness through two
// trapped corridors while crocodiles bite the palm. Every rule and tile is
// read from RSProx recordings (rsprox-analysis/toa/crondis.md; the palm's
// rev 241 total from raid_4323.md). Tiles are square-local (61_82).

enum {
    NPC_PALM = 11700,             // stages 11700..11704
    NPC_CROCODILE = 11705,
    LOC_PALM_BLOCKER = 32740,     // invisible_type8_blocking_size5
    LOC_SOURCE = 45398,
    LOC_SOURCE_EMPTY = 45399,
    LOC_ORB = 45403,
    LOC_COLUMN_TRAP = 45414,
    LOC_PATH_BARRIER = 45135,
    LOC_NONBLOCKING = 29733,
    OBJ_CONTAINER = 27295,
    PALM_X = 30, PALM_Y = 30, PALM_SIZE = 5,
    PALM_WATER = 175,             // solo, rev 241
    POUR_FULL = 100,
    SOURCE_REFILL = 14,
    CONTAINER_RESPAWN = 25,
    TRAP_PERIOD = 10,
    ORB_PERIOD = 5,
    CROC_WAVE = 46,
    CROC_BITE = 7,
    CROC_HP = 30,
    ROLE_PALM = 1,
    ROLE_CROC = 2,
    EXIT_BARRIER_X = 18,
};

// The 40 spear traps: activator tile and phase (the tick of its first
// firing after the start, less 3). Every trap fires every 10 ticks.
static const struct { int8_t x, y, phase; } g_traps[40] = {
    {21, 10, 2}, {21, 12, 1}, {21, 14, 1}, {21, 16, 0}, {21, 18, 0},
    {21, 45, 0}, {21, 47, 2}, {21, 49, 4}, {21, 51, 6}, {21, 53, 8},
    {28, 11, 2}, {28, 13, 2}, {28, 15, 1}, {28, 17, 1}, {28, 19, 0},
    {28, 46, 0}, {28, 48, 2}, {28, 50, 4}, {28, 52, 6}, {28, 54, 8},
    {35, 10, 1}, {35, 12, 2}, {35, 14, 3}, {35, 16, 4}, {35, 18, 5},
    {35, 45, 2}, {35, 47, 5}, {35, 49, 8}, {35, 51, 1}, {35, 53, 4},
    {42, 11, 5}, {42, 13, 4}, {42, 15, 3}, {42, 17, 2}, {42, 19, 1},
    {42, 46, 2}, {42, 48, 5}, {42, 50, 8}, {42, 52, 1}, {42, 54, 4},
};

// An activator's spear: three tiles in from it (west statues) or two out
// (east statues), three wide.
static int spear_x(int activator_x) {
    switch (activator_x) {
    case 21: return 23;
    case 28: return 25;
    case 35: return 37;
    default: return 39;
    }
}

// Orb columns at a lane end (bits of the lane's five columns) and how often
// each set came up in 766 recorded ends.
static const struct { uint8_t mask; uint16_t weight; } g_orb_sets[] = {
    {0x0E, 133}, {0x15, 98}, {0x0D, 92}, {0x16, 74},
    {0x0C, 70}, {0x06, 66}, {0x05, 59}, {0x14, 52},
    {0x0A, 36}, {0x12, 33}, {0x11, 29}, {0x09, 24},
};

static const int8_t g_lane_x[2] = {23, 37};  // west, east: five columns each
static const int8_t g_source_x[4] = {22, 36, 22, 36};
static const int8_t g_source_y[4] = {2, 2, 58, 58};
static const int8_t g_container_x[2] = {30, 34};
static const int8_t g_container_y[2] = {25, 39};
// Crocodiles rise at the walls and crawl four tiles off them, then three
// diagonal tiles to their stand beside the palm.
static const struct { int8_t x, y, dx, dy; } g_croc_walls[4] = {
    {21, 37, 1, -1}, {21, 26, 1, 1}, {42, 26, -1, 1}, {42, 37, -1, -1},
};

typedef struct {
    RcNpcId uid;
    uint8_t wall;
    uint8_t step;        // tiles crawled (7 = at the stand)
    RcTick next_move;
    RcTick next_bite;
    RcTick removed_at;   // dead: removed this tick
} CrondisCroc;

typedef struct {
    uint8_t lane, north;
    uint8_t mask;
    RcTick orb_tick;
} CrondisEnd;

typedef struct {
    int water;               // on the palm
    int carried;             // in the raider's container
    int stage;
    RcTick start;
    RcTick source_full_at[4];
    RcTick container_back_at[2];
    RcTick spear_safe_until, beam_safe_until;
    RcTick next_orbs;
    RcTick next_wave;
    // This cycle's lane ends and the last one's: a beam outlives its cycle.
    CrondisEnd ends[2][4];
    CrondisCroc crocs[8];
} CrondisState;
TOA_STATE_FITS(CrondisState);

static CrondisState *state_of(ToaRoom *room) {
    return TOA_ROOM_STATE(CrondisState, room);
}

static int wx(int lx) { return toa_room_x(TOA_CRONDIS, lx); }
static int wy(int ly) { return toa_room_y(TOA_CRONDIS, ly); }

static ToaRoom *crondis_room(ToaRaid *raid) { return &raid->rooms[TOA_CRONDIS]; }

static bool has_container(const RcWorld *world) {
    return raid_inventory_count(&world->player, OBJ_CONTAINER) > 0;
}

static int container_on_floor(const RcWorld *world, int i) {
    for (int g = 0; g < RC_MAX_GROUND_ITEMS; g++) {
        const RcGroundItem *it = &world->ground_items[g];
        if (it->active && it->item_id == OBJ_CONTAINER
                && it->x == wx(g_container_x[i]) && it->y == wy(g_container_y[i]))
            return g;
    }
    return -1;
}

static void place_containers(RcWorld *world) {
    for (int i = 0; i < 2; i++)
        if (container_on_floor(world, i) < 0)
            rc_ground_item_spawn(world, OBJ_CONTAINER, 1, wx(g_container_x[i]),
                                 wy(g_container_y[i]), 0, RC_GROUND_OWNER_NONE);
}

static void face_point(RcNpc *npc, int x, int y) {
    int dx = x > npc->x ? 1 : x < npc->x ? -1 : 0;
    int dy = y > npc->y ? 1 : y < npc->y ? -1 : 0;
    if (!dx && !dy) return;
    npc->facing_entity = -1;
    npc->face_angle = (int16_t)rc_direction_face_angle(rc_direction_from_delta(dx, dy));
    npc->face_angle_seq++;
}

// The palm's stage: 1 + 4 x water / total, a new form on change.
static void set_palm_stage(RcWorld *world, ToaRoom *room, CrondisState *s) {
    int stage = 1 + 4 * s->water / PALM_WATER;
    if (stage > 5) stage = 5;
    if (stage == s->stage) return;
    s->stage = stage;
    RcNpc *palm = toa_room_npc(world, room, ROLE_PALM);
    int idx = rc_npc_def_find(NPC_PALM + stage - 1);
    if (palm && idx >= 0) rc_npc_set_form(palm, idx);
}

// ---------------------------------------------------------------------------
// Entry and the start.

static void crondis_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CrondisState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    s->stage = 1;
    if (!toa_room_npc(world, room, ROLE_PALM)) {
        toa_spawn(world, raid, TOA_CRONDIS, NPC_PALM, wx(PALM_X), wy(PALM_Y),
                  ROLE_PALM, true, false);
        raid_add_loc(world, LOC_PALM_BLOCKER, 10, 0, wx(PALM_X), wy(PALM_Y), 0, NULL);
    }
    raid_add_loc(world, LOC_COLUMN_TRAP, 10, 0, wx(25), wy(7), 0, NULL);
    raid_add_loc(world, LOC_COLUMN_TRAP, 10, 0, wx(39), wy(7), 0, NULL);
    raid_add_loc(world, LOC_COLUMN_TRAP, 10, 2, wx(25), wy(56), 0, NULL);
    raid_add_loc(world, LOC_COLUMN_TRAP, 10, 2, wx(39), wy(56), 0, NULL);
    place_containers(world);
}

static void crondis_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid;
    CrondisState *s = state_of(room);
    s->start = world->tick;
    s->next_orbs = world->tick + 1;
    s->next_wave = world->tick + CROC_WAVE;
}

// ---------------------------------------------------------------------------
// Traps: what hits a raider standing in a lane.

// Damage 4-7 times the damage factor, Defence -6 and Agility -3, and half
// the water in the container.
static void trap_hit(RcWorld *world, ToaRaid *raid, CrondisState *s) {
    int factor = toa_damage_factor(raid, TOA_CRONDIS);
    int damage = (4 + raid_rand(world, 4)) * factor / 1000;
    toa_hit_player(world, raid, damage);
    RcPlayer *p = &world->player;
    int def = p->skills.boosted_level[SKILL_DEFENCE] - 6;
    int agi = p->skills.boosted_level[SKILL_AGILITY] - 3;
    p->skills.boosted_level[SKILL_DEFENCE] = def > 0 ? def : 0;
    p->skills.boosted_level[SKILL_AGILITY] = agi > 0 ? agi : 0;
    if (s->carried > 0 && has_container(world)) {
        s->carried /= 2;
        raid_message(world, "Water spills out of your container.");
    }
}

// Whether a spear is out over the tile: c 4-6 from its activation.
static bool spear_hot(const CrondisState *s, RcTick tick, int x, int y) {
    for (int i = 0; i < 40; i++) {
        if (g_traps[i].y != y) continue;
        int sx = spear_x(g_traps[i].x);
        if (x < sx || x > sx + 2) continue;
        RcTick first = s->start + 3 + (RcTick)g_traps[i].phase;
        if (tick < first) continue;
        int c = (int)((tick - first) % TRAP_PERIOD);
        if (c >= 4 && c <= 6) return true;
    }
    return false;
}

// A beam reaches row r (0 by its orb) on orb + 4 + (r + 1) / 3.
static bool beam_hot(const CrondisState *s, RcTick tick, int x, int y) {
    for (int e = 0; e < 8; e++) {
        const CrondisEnd *end = &s->ends[e / 4][e % 4];
        if (!end->mask) continue;
        int col = x - g_lane_x[end->lane];
        if (col < 0 || col > 4 || !(end->mask & (1u << col))) continue;
        int row = end->north ? 54 - y : y - 10;
        if (row < 0 || row > 9) continue;
        if (tick == end->orb_tick + 2 + 2 + (RcTick)((row + 1) / 3)) return true;
    }
    return false;
}

static void tick_traps(RcWorld *world, ToaRaid *raid, CrondisState *s) {
    RcPlayer *p = &world->player;
    if (p->is_dead) return;
    // Against the tile the raider stood on before moving this tick.
    int x = p->prev_x - wx(0), y = p->prev_y - wy(0);
    if (world->tick > s->spear_safe_until && spear_hot(s, world->tick, x, y)) {
        trap_hit(world, raid, s);
        s->spear_safe_until = world->tick + 2;
    }
    if (world->tick > s->beam_safe_until && beam_hot(s, world->tick, x, y)) {
        trap_hit(world, raid, s);
        s->beam_safe_until = world->tick + 2;
    }
}

static int pick_orb_set(RcWorld *world) {
    int total = 0;
    for (size_t i = 0; i < sizeof(g_orb_sets) / sizeof(g_orb_sets[0]); i++)
        total += g_orb_sets[i].weight;
    int roll = raid_rand(world, total);
    for (size_t i = 0; i < sizeof(g_orb_sets) / sizeof(g_orb_sets[0]); i++) {
        if (roll < g_orb_sets[i].weight) return g_orb_sets[i].mask;
        roll -= g_orb_sets[i].weight;
    }
    return g_orb_sets[0].mask;
}

// Every 5 ticks, orbs at all four lane ends on two or three columns; each
// goes 3 ticks later.
static void tick_orbs(RcWorld *world, CrondisState *s) {
    for (int e = 0; e < 4; e++) {
        CrondisEnd *end = &s->ends[0][e];
        if (end->mask && world->tick == end->orb_tick + 3) {
            int row = end->north ? 55 : 9;
            for (int c = 0; c < 5; c++)
                if (end->mask & (1u << c))
                    raid_remove_loc(world, LOC_ORB, wx(g_lane_x[end->lane] + c),
                                    wy(row), 0);
        }
    }
    if (world->tick < s->next_orbs) return;
    s->next_orbs = world->tick + ORB_PERIOD;
    memcpy(s->ends[1], s->ends[0], sizeof(s->ends[0]));
    for (int e = 0; e < 4; e++) {
        CrondisEnd *end = &s->ends[0][e];
        end->lane = (uint8_t)(e & 1);
        end->north = (uint8_t)(e >> 1);
        end->mask = (uint8_t)pick_orb_set(world);
        end->orb_tick = world->tick;
        int row = end->north ? 55 : 9;
        for (int c = 0; c < 5; c++)
            if (end->mask & (1u << c))
                raid_add_loc(world, LOC_ORB, 10, 0, wx(g_lane_x[end->lane] + c),
                             wy(row), 0, NULL);
    }
}

// ---------------------------------------------------------------------------
// Water.

static void tick_sources(RcWorld *world, CrondisState *s) {
    for (int i = 0; i < 4; i++) {
        if (!s->source_full_at[i] || world->tick < s->source_full_at[i]) continue;
        s->source_full_at[i] = 0;
        raid_replace_loc(world, LOC_SOURCE_EMPTY, wx(g_source_x[i]),
                         wy(g_source_y[i]), 0, LOC_SOURCE);
    }
}

// A taken container comes back 25 ticks later while the raider has none.
static void tick_containers(RcWorld *world, CrondisState *s) {
    bool carrying = has_container(world);
    if (!carrying) s->carried = 0;
    for (int i = 0; i < 2; i++) {
        if (container_on_floor(world, i) >= 0) {
            s->container_back_at[i] = 0;
            continue;
        }
        if (!s->container_back_at[i]) {
            s->container_back_at[i] = world->tick + CONTAINER_RESPAWN;
        } else if (world->tick >= s->container_back_at[i] && !carrying) {
            rc_ground_item_spawn(world, OBJ_CONTAINER, 1, wx(g_container_x[i]),
                                 wy(g_container_y[i]), 0, RC_GROUND_OWNER_NONE);
            s->container_back_at[i] = 0;
        }
    }
}

static void complete(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CrondisState *s = state_of(room);
    toa_complete_room(world, raid, TOA_CRONDIS);
    // The far barrier opens.
    for (int y = 31; y <= 33; y++)
        raid_replace_loc(world, LOC_PATH_BARRIER, wx(EXIT_BARRIER_X), wy(y), 0,
                         LOC_NONBLOCKING);
    // Every crocodile dies; the orbs go.
    for (int i = 0; i < 8; i++) {
        RcNpc *croc = s->crocs[i].uid ? rc_npc_resolve(world, s->crocs[i].uid) : NULL;
        if (croc && !croc->is_dead) {
            croc->current_hp = 0;
            croc->is_dead = true;
            s->crocs[i].removed_at = world->tick + 4;
        }
    }
    for (int e = 0; e < 8; e++) {
        CrondisEnd *end = &s->ends[e / 4][e % 4];
        int row = end->north ? 55 : 9;
        for (int c = 0; c < 5 && end->mask; c++)
            if (end->mask & (1u << c))
                raid_remove_loc(world, LOC_ORB, wx(g_lane_x[end->lane] + c), wy(row), 0);
        end->mask = 0;
    }
}

static void pour(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CrondisState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE))
        return;
    if (!has_container(world) || s->carried <= 0) {
        raid_message(world, "Your container is empty.");
        return;
    }
    int amount = s->carried;
    s->carried = 0;
    raid_message(world, amount >= POUR_FULL
                 ? "You empty a lot of water onto the palm!"
                 : "You empty a reasonable amount of water onto the palm.");
    s->water += amount;
    if (s->water > PALM_WATER) s->water = PALM_WATER;
    set_palm_stage(world, room, s);
    if (s->water >= PALM_WATER) complete(world, raid, room);
}

static RcInteractionHandlerResult water_palm(RcWorld *world, RcPlayer *player,
                                             const RcPendingInteraction *pending,
                                             void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (raid && raid->in_raid) pour(world, raid, crondis_room(raid));
    return rc_interaction_result_complete();
}

static int source_index(int x, int y) {
    for (int i = 0; i < 4; i++)
        if (wx(g_source_x[i]) == x && wy(g_source_y[i]) == y) return i;
    return -1;
}

static RcInteractionHandlerResult fill(RcWorld *world, RcPlayer *player,
                                       const RcPendingInteraction *pending,
                                       void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    int i = source_index(pending->target.tile_x, pending->target.tile_y);
    if (!raid || !raid->in_raid || i < 0) return rc_interaction_result_complete();
    if (!has_container(world))
        return rc_interaction_result_complete();
    CrondisState *s = state_of(crondis_room(raid));
    s->carried = POUR_FULL;
    raid_message(world, "You fill your container.");
    raid_replace_loc(world, LOC_SOURCE, wx(g_source_x[i]), wy(g_source_y[i]), 0,
                     LOC_SOURCE_EMPTY);
    s->source_full_at[i] = world->tick + SOURCE_REFILL;
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult check_container(RcWorld *world, RcPlayer *player,
                                                  const RcPendingInteraction *pending,
                                                  void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    int carried = raid && raid->in_raid ? state_of(crondis_room(raid))->carried : 0;
    raid_message(world, carried >= POUR_FULL ? "The container is full of water."
                 : carried > 0 ? "The container is partly full of water."
                 : "The container is empty.");
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult empty_container(RcWorld *world, RcPlayer *player,
                                                  const RcPendingInteraction *pending,
                                                  void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (raid && raid->in_raid) state_of(crondis_room(raid))->carried = 0;
    raid_message(world, "You empty the container.");
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// Crocodiles: a wave every 46 ticks, one solo, crawling to the palm and
// biting it every 7 ticks. They never attack the raider.

static bool wall_free(const CrondisState *s, int wall) {
    for (int i = 0; i < 8; i++)
        if (s->crocs[i].uid && s->crocs[i].wall == wall && !s->crocs[i].removed_at)
            return false;
    return true;
}

static void spawn_croc(RcWorld *world, ToaRaid *raid, ToaRoom *room, CrondisState *s) {
    int walls[4], n = 0;
    for (int w = 0; w < 4; w++)
        if (wall_free(s, w)) walls[n++] = w;
    if (!n) return;
    int wall = walls[raid_rand(world, n)];
    int slot = -1;
    for (int i = 0; i < 8 && slot < 0; i++)
        if (!s->crocs[i].uid) slot = i;
    if (slot < 0) return;
    RcNpc *croc = toa_spawn(world, raid, TOA_CRONDIS, NPC_CROCODILE,
                            wx(g_croc_walls[wall].x), wy(g_croc_walls[wall].y),
                            ROLE_CROC, true, false);
    if (!croc) return;
    // 30 hitpoints in every raid: crocodiles do not scale.
    RcNpcCombatOverride o;
    memset(&o, 0, sizeof(o));
    o.hitpoints = CROC_HP;
    rc_npc_apply_combat_override(croc, &o);
    face_point(croc, wx(PALM_X + 2), wy(PALM_Y + 2));
    s->crocs[slot] = (CrondisCroc){.uid = croc->uid, .wall = (uint8_t)wall,
                                   .next_move = world->tick + 5};
    (void)room;
}

static void tick_crocs(RcWorld *world, ToaRaid *raid, ToaRoom *room, CrondisState *s) {
    if (world->tick >= s->next_wave) {
        s->next_wave += CROC_WAVE;
        spawn_croc(world, raid, room, s);
    }
    RcNpc *palm = toa_room_npc(world, room, ROLE_PALM);
    for (int i = 0; i < 8; i++) {
        CrondisCroc *c = &s->crocs[i];
        if (!c->uid) continue;
        RcNpc *croc = rc_npc_resolve(world, c->uid);
        if (c->removed_at) {
            if (world->tick >= c->removed_at) {
                if (croc) rc_npc_remove(world, c->uid);
                memset(c, 0, sizeof(*c));
            }
            continue;
        }
        if (!croc || croc->is_dead) {
            c->removed_at = world->tick + 4;
            continue;
        }
        if (c->step < 7 && world->tick >= c->next_move) {
            int dx = g_croc_walls[c->wall].dx;
            int dy = c->step < 4 ? 0 : g_croc_walls[c->wall].dy;
            RcRouteTarget target = rc_route_target_point(croc->x + dx, croc->y + dy);
            rc_npc_route_request(world, croc, &target, RC_NPC_ROUTE_SCRIPTED, true);
            c->step++;
            c->next_move = world->tick + 2;
            if (c->step == 7) c->next_bite = world->tick + 2 + raid_rand(world, 3);
        } else if (c->step == 7 && world->tick >= c->next_bite && palm) {
            face_point(croc, palm->x + 2, palm->y + 2);
            rc_combat_record_encounter_action(world, croc, false, palm->x, palm->y,
                                              COMBAT_NONE, 0, "Bite");
            int factor = toa_damage_factor(raid, TOA_CRONDIS);
            int bite = (3 + raid_rand(world, 3)) * factor / 1000;
            s->water = s->water > bite ? s->water - bite : 0;
            set_palm_stage(world, room, s);
            c->next_bite = world->tick + CROC_BITE;
        }
    }
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void crondis_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CrondisState *s = state_of(room);
    tick_sources(world, s);
    tick_containers(world, s);
    if (!(room->flags & TOA_ROOM_STARTED)) return;
    if (!(room->flags & TOA_ROOM_COMPLETE)) {
        tick_orbs(world, s);
        tick_traps(world, raid, s);
    }
    tick_crocs(world, raid, room, s);
}

static void crondis_reset(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid; (void)room;
    for (int i = 0; i < 2; i++) {
        int g;
        while ((g = container_on_floor(world, i)) >= 0)
            world->ground_items[g].active = false;
    }
    int n = raid_inventory_count(&world->player, OBJ_CONTAINER);
    if (n > 0) rc_player_inventory_remove_item(world, OBJ_CONTAINER, n);
}

const ToaRoomOps toa_crondis_ops = {
    .enter = crondis_enter,
    .start = crondis_start,
    .tick = crondis_tick,
    .reset = crondis_reset,
};

int toa_crondis_register(RcWorld *world) {
    int ok = raid_register_object(world, LOC_SOURCE, 0, fill);
    ok &= raid_register_item_on_object(world, OBJ_CONTAINER, LOC_SOURCE, fill);
    for (int stage = 0; stage < 4; stage++) {
        ok &= raid_register_npc(world, NPC_PALM + stage, 0, water_palm);
        ok &= raid_register_item_on_npc(world, OBJ_CONTAINER, NPC_PALM + stage,
                                        water_palm);
    }
    ok &= raid_register_item(world, OBJ_CONTAINER, 0, check_container);
    ok &= raid_register_item(world, OBJ_CONTAINER, 1, empty_container);
    return ok;
}
