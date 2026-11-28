#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/combat_hit.h"
#include "../../rc-core/items.h"
#include "../../rc-core/npc.h"

#include <stdlib.h>
#include <string.h>

// The Path of Het: the caster statue's beam, carried round Het's Seal by
// mirrors to the shielded statue, weakens the seal for 24 ticks, when it can
// be mined; orbs of darkness cross the room. From rsprox-analysis/toa/het.md
// (8 visits, one solo) and the wiki. The maze the recorded room raises with
// its walls comes from three templates that are not recorded anywhere here,
// so the walls are not built and the three portable mirrors start on the open
// floor (estimates; rc-content/README.md 2.3). Tiles are square-local
// (57_82): the room is the octagon x 15-41, z 22-42.

enum {
    NPC_SEAL = 11706,             // toa_het_goal (protected)
    NPC_SEAL_WEAK = 11707,        // toa_het_goal_vulnerable
    NPC_ORB = 11708,
    LOC_MIRROR = 45455,           // portable: Pick-up, Rotate both ways, Push
    LOC_MIRROR_FIXED = 45456,
    LOC_TARGET = 45485,           // the shielded statue
    LOC_SOURCE = 45486,           // the caster statue
    LOC_SEAL_DEAD = 45489,
    LOC_PICKAXE_STATUE = 45468,
    LOC_BARRIER = 45135,
    LOC_NONBLOCKING = 29733,
    ITEM_MIRROR = 27296,          // a held mirror; Place
    ITEM_BRONZE_PICKAXE = 1265,
    SOURCE_X = 28, SOURCE_Y = 31, // 3x3s
    TARGET_X = 34, TARGET_Y = 31,
    SEAL_X = 31, SEAL_Y = 31,
    BEAM_X = 27, BEAM_Y = 32,     // the beam leaves west from here
    ROOM_X0 = 15, ROOM_X1 = 41, ROOM_Y0 = 22, ROOM_Y1 = 42,
    EXIT_X = 21,
    SEAL_HP = 130,                // solo (130 + 95 a raider), not scaled
    FIRST_BEAM = 10,              // from the rise, then every 9
    BEAM_GAP = 9,
    WINDOW = 24,                  // the seal's weakened ticks
    RESEAL_GAP = 2,               // the next rise 2 after the reseal
    FIRST_ORBS = 11,              // two every 7
    ORB_GAP = 7,
    ORB_LIFE = 12,
    BEAM_HIT = 5,                 // estimate, scaled ("less" than an orb)
    ORB_HIT = 10,                 // estimate, scaled ("moderate")
    SWING_GAP = 3,
    MAX_ORBS = 16, MAX_MIRRORS = 3,
};

enum { ROLE_SEAL = 1, ROLE_ORB };
enum { DIR_N = 0, DIR_E, DIR_S, DIR_W };
static const int8_t g_dir[4][2] = {{0, 1}, {1, 0}, {0, -1}, {-1, 0}};

// The portable mirrors' starting tiles and rotations (estimates).
static const int8_t g_mirror_start[MAX_MIRRORS][3] = {{39, 27, 0}, {39, 37, 0}, {37, 32, 0}};

// A mirror's rotation turns two travel directions (corner reflectors, the
// estimate here); the other two hit its back and stop the beam. Indexed
// [rotation][travel]: the new travel, or -1.
static const int8_t g_reflect[4][4] = {
    // travel N, E, S, W
    {-1, DIR_N, DIR_W, -1},   // 0: faces north-west
    {-1, -1, DIR_E, DIR_N},   // 1: faces north-east
    {DIR_E, -1, -1, DIR_S},   // 2: faces south-east
    {DIR_W, DIR_S, -1, -1},   // 3: faces south-west
};

typedef struct {
    RcNpcId uid;
    RcTick gone;
    int8_t dir;
} HetOrb;

typedef struct {
    RcTick rise;               // R: the maze's rise (the walls are not built)
    RcTick next_beam;
    RcTick struck_at;          // B; 0 while shielded
    RcTick reseal_at;
    RcTick next_orbs;
    RcTick next_swing;
    bool mining;
    RcTick dead_at;
    HetOrb orbs[MAX_ORBS];
} HetState;
TOA_STATE_FITS(HetState);

static HetState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(HetState, room); }
static int wx(int lx) { return toa_room_x(TOA_HET, lx); }
static int wy(int ly) { return toa_room_y(TOA_HET, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_HET, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_HET, 0); }

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_HET) / 1000;
}

static bool in_3x3(int x0, int y0, int x, int y) {
    return x >= x0 && x <= x0 + 2 && y >= y0 && y <= y0 + 2;
}

static bool in_room(int x, int y) {
    return x >= ROOM_X0 && x <= ROOM_X1 && y >= ROOM_Y0 && y <= ROOM_Y1;
}

static ToaRaid *het_raid(RcWorld *world, HetState **out) {
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return NULL;
    ToaRoom *room = &raid->rooms[TOA_HET];
    if (!(room->flags & TOA_ROOM_ENTERED) || (room->flags & TOA_ROOM_COMPLETE)) return NULL;
    if (out) *out = state_of(room);
    return raid;
}

// The mirror on a tile and its rotation, or -1.
static int mirror_rotation(const RcWorld *world, int x, int y, int *loc) {
    for (int id = LOC_MIRROR; id <= LOC_MIRROR_FIXED; id++) {
        for (int i = 0; i < world->object_state_count; i++) {
            const RcObjectState *s = &world->object_states[i];
            if (s->active_obj_id == id && s->active_x == wx(x) && s->active_y == wy(y)
                    && s->active_plane == 0) {
                if (loc) *loc = id;
                return s->active_rotation;
            }
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// The beam: west from the caster, turned by mirrors, stopped by their backs,
// walls and the edge; the shielded statue struck weakens the seal.

static void strike(RcWorld *world, ToaRaid *raid, HetState *s, RcNpc *seal) {
    (void)raid;
    s->struck_at = world->tick;
    s->reseal_at = world->tick + WINDOW;
    raid_message(world, "<col=185820>The statue has been struck! The seal weakens!</col>");
    raid_message(world, "The room begins to shake violently!");
    int idx = rc_npc_def_find(NPC_SEAL_WEAK);
    if (seal && idx >= 0) rc_npc_set_form(seal, idx);
    // Mirrors a raider holds break.
    int held = raid_inventory_count(&world->player, ITEM_MIRROR);
    if (held > 0) {
        rc_player_inventory_remove_item(world, ITEM_MIRROR, held);
        raid_message(world, "The shaking breaks the mirrors you're holding.");
    }
}

static void fire_beam(RcWorld *world, ToaRaid *raid, HetState *s, RcNpc *seal) {
    int x = BEAM_X, y = BEAM_Y, dir = DIR_W;
    bool hit_raider = false;
    for (int steps = 0; steps < 96; steps++) {
        if (in_3x3(TARGET_X, TARGET_Y, x, y)) {
            strike(world, raid, s, seal);
            break;
        }
        if (!in_room(x, y) || in_3x3(SEAL_X, SEAL_Y, x, y) || in_3x3(SOURCE_X, SOURCE_Y, x, y))
            break;
        int rot = mirror_rotation(world, x, y, NULL);
        if (rot >= 0) {
            int turn = g_reflect[rot & 3][dir];
            if (turn < 0) break;
            dir = turn;
        } else if (!raid_tile_walkable(world, wx(x), wy(y), 0)) {
            break;
        }
        if (!hit_raider && lx_of(world->player.x) == x && ly_of(world->player.y) == y
                && !world->player.is_dead) {
            hit_raider = true;
            toa_hit_player(world, raid, 1 + raid_rand(world, scaled(raid, BEAM_HIT)));
        }
        x += g_dir[dir][0];
        y += g_dir[dir][1];
    }
}

// ---------------------------------------------------------------------------
// Orbs of darkness: two every 7 from the room's edge, one tile a tick
// straight in until a wall, a mirror, the edge or the raider.

static void spawn_orbs(RcWorld *world, ToaRaid *raid, HetState *s) {
    for (int n = 0; n < 2; n++) {
        int x = 0, y = 0, dir = 0;
        bool ok = false;
        for (int tries = 0; tries < 60 && !ok; tries++) {
            x = ROOM_X0 + raid_rand(world, ROOM_X1 - ROOM_X0 + 1);
            y = ROOM_Y0 + raid_rand(world, ROOM_Y1 - ROOM_Y0 + 1);
            if (!raid_tile_walkable(world, wx(x), wy(y), 0)) continue;
            // An edge tile: a wall beside it, the way in from it.
            for (int d = 0; d < 4 && !ok; d++) {
                int bx = x - g_dir[d][0], by = y - g_dir[d][1];
                if (!raid_tile_walkable(world, wx(bx), wy(by), 0)
                        && raid_tile_walkable(world, wx(x + g_dir[d][0]), wy(y + g_dir[d][1]), 0)
                        && !in_3x3(SEAL_X - 1, SEAL_Y - 1, bx, by)) {
                    dir = d;
                    ok = true;
                }
            }
        }
        if (!ok) continue;
        for (int i = 0; i < MAX_ORBS; i++) {
            if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid)) continue;
            RcNpc *orb = toa_spawn(world, raid, TOA_HET, NPC_ORB, wx(x), wy(y), ROLE_ORB, true,
                                   false);
            if (orb) {
                orb->player_untargetable = true;
                s->orbs[i] = (HetOrb){.uid = orb->uid,
                                      .gone = world->tick + 1 + raid_rand(world, ORB_LIFE),
                                      .dir = (int8_t)dir};
            }
            break;
        }
    }
}

static void tick_orbs(RcWorld *world, ToaRaid *raid, HetState *s) {
    for (int i = 0; i < MAX_ORBS; i++) {
        HetOrb *o = &s->orbs[i];
        if (!o->uid) continue;
        RcNpc *orb = rc_npc_resolve(world, o->uid);
        if (!orb) {
            memset(o, 0, sizeof(*o));
            continue;
        }
        int x = lx_of(orb->x), y = ly_of(orb->y);
        bool on_raider = x == lx_of(world->player.x) && y == ly_of(world->player.y);
        if (on_raider && !world->player.is_dead)
            toa_hit_player(world, raid, 1 + raid_rand(world, scaled(raid, ORB_HIT)));
        int nx = x + g_dir[o->dir][0], ny = y + g_dir[o->dir][1];
        bool stop = on_raider || world->tick >= o->gone || !in_room(nx, ny)
            || mirror_rotation(world, nx, ny, NULL) >= 0
            || !raid_tile_walkable(world, wx(nx), wy(ny), 0);
        if (stop) {
            rc_npc_remove(world, o->uid);
            memset(o, 0, sizeof(*o));
            continue;
        }
        orb->x = wx(nx);
        orb->y = wy(ny);
    }
}

// ---------------------------------------------------------------------------
// Mining the seal: a swing every 3, the hit the tick after; by the visible
// Mining level and the pickaxe (Mod Ash: base 8 / 15 / 17 for < 85 / < 100 /
// 100+, +2 dragon or better, -3 below rune, then +0-2).

static const struct { int item; int tier; } g_pickaxes[] = {
    {1265, -1}, {1267, -1}, {1269, -1}, {12297, -1}, {1273, -1}, {1271, -1},
    {1275, 0}, {11920, 1}, {12797, 1}, {23677, 1}, {25376, 1}, {20014, 1},
    {13243, 1}, {23680, 1}, {23276, 1}, {25063, 1},
};

static int best_pickaxe_tier(const RcPlayer *p) {
    int best = -2;
    for (size_t k = 0; k < sizeof(g_pickaxes) / sizeof(g_pickaxes[0]); k++) {
        bool has = raid_inventory_count(p, g_pickaxes[k].item) > 0
            || p->equipment[EQUIP_WEAPON].item_id == g_pickaxes[k].item;
        if (has && g_pickaxes[k].tier > best) best = g_pickaxes[k].tier;
    }
    return best;
}

static int mining_damage(RcWorld *world, int tier) {
    int level = world->player.skills.boosted_level[SKILL_MINING];
    int base = level < 85 ? 8 : level < 100 ? 15 : 17;
    base += tier > 0 ? 2 : tier < 0 ? -3 : 0;
    return base + raid_rand(world, 3);
}

static RcNpc *seal_npc(RcWorld *world, ToaRaid *raid) {
    return toa_room_npc(world, &raid->rooms[TOA_HET], ROLE_SEAL);
}

static void tick_mining(RcWorld *world, ToaRaid *raid, HetState *s) {
    if (!s->mining) return;
    RcPlayer *p = &world->player;
    RcNpc *seal = seal_npc(world, raid);
    int tier = best_pickaxe_tier(p);
    if (!seal || seal->is_dead || !s->struck_at || p->movement_step_count > 0 || tier < -1
            || raid_player_distance(world, seal) > 1) {
        s->mining = false;
        return;
    }
    if (world->tick < s->next_swing) return;
    s->next_swing = world->tick + SWING_GAP;
    int damage = mining_damage(world, tier);
    rc_queue_hit_meta(seal->pending_hits, &seal->num_pending_hits, damage, 1, COMBAT_NONE,
                      RC_HIT_SOURCE_PLAYER, 0, world->tick, 0, damage);
}

// ---------------------------------------------------------------------------
// Ops.

static RcInteractionHandlerResult op_destroy(RcWorld *world, RcPlayer *player,
                                             const RcPendingInteraction *pending, void *ctx) {
    (void)pending; (void)ctx;
    HetState *s;
    ToaRaid *raid = het_raid(world, &s);
    if (!raid) return rc_interaction_result_complete();
    if (best_pickaxe_tier(player) < -1) {
        raid_message(world, "You need a pickaxe to break the seal.");
        return rc_interaction_result_complete();
    }
    if (!s->struck_at) {
        raid_message(world, "A strange force is protecting the seal from damage. It must be "
                            "weakened somehow.");
        return rc_interaction_result_complete();
    }
    raid_message(world, "You swing your pick at the seal.");
    s->mining = true;
    s->next_swing = world->tick + 2;
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_take_pickaxe(RcWorld *world, RcPlayer *player,
                                                  const RcPendingInteraction *pending,
                                                  void *ctx) {
    (void)pending; (void)ctx;
    if (!het_raid(world, NULL)) return rc_interaction_result_complete();
    if (best_pickaxe_tier(player) >= -1) {
        raid_message(world, "You already have a pickaxe.");
        return rc_interaction_result_complete();
    }
    // Nothing stored: Het provides a bronze one (wiki).
    (void)player;
    if (rc_player_inventory_add(world, ITEM_BRONZE_PICKAXE, 1, 0).code != RC_ITEM_RESULT_OK) {
        raid_message(world, "You don't have enough inventory space.");
        return rc_interaction_result_complete();
    }
    raid_message(world, "You take the Bronze pickaxe.");
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_pickup(RcWorld *world, RcPlayer *player,
                                            const RcPendingInteraction *pending, void *ctx) {
    (void)ctx;
    if (!het_raid(world, NULL)) return rc_interaction_result_complete();
    (void)player;
    if (rc_player_inventory_add(world, ITEM_MIRROR, 1, 0).code != RC_ITEM_RESULT_OK) {
        raid_message(world, "You don't have enough inventory space.");
        return rc_interaction_result_complete();
    }
    raid_remove_loc(world, LOC_MIRROR, pending->target.tile_x, pending->target.tile_y, 0);
    return rc_interaction_result_complete();
}

static void turn_mirror(RcWorld *world, int x, int y, int by) {
    int rot = mirror_rotation(world, lx_of(x), ly_of(y), NULL);
    if (rot < 0) return;
    raid_remove_loc(world, LOC_MIRROR, x, y, 0);
    raid_add_loc(world, LOC_MIRROR, 11, (rot + by + 4) & 3, x, y, 0, NULL);
}

static RcInteractionHandlerResult op_rotate_cw(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    if (het_raid(world, NULL)) turn_mirror(world, pending->target.tile_x, pending->target.tile_y, 1);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult op_rotate_ccw(RcWorld *world, RcPlayer *player,
                                                const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)ctx;
    if (het_raid(world, NULL)) turn_mirror(world, pending->target.tile_x, pending->target.tile_y, -1);
    return rc_interaction_result_complete();
}

static bool free_tile(const RcWorld *world, int x, int y) {
    int lx = lx_of(x), ly = ly_of(y);
    return in_room(lx, ly) && raid_tile_walkable(world, x, y, 0)
        && mirror_rotation(world, lx, ly, NULL) < 0
        && !(world->player.x == x && world->player.y == y);
}

// Push: a tile on, away from the raider.
static RcInteractionHandlerResult op_push(RcWorld *world, RcPlayer *player,
                                          const RcPendingInteraction *pending, void *ctx) {
    (void)ctx;
    if (!het_raid(world, NULL)) return rc_interaction_result_complete();
    int x = pending->target.tile_x, y = pending->target.tile_y;
    int dx = x > player->x ? 1 : x < player->x ? -1 : 0;
    int dy = y > player->y ? 1 : y < player->y ? -1 : 0;
    if (dx && dy) dy = 0;
    int rot = mirror_rotation(world, lx_of(x), ly_of(y), NULL);
    if (rot < 0 || !free_tile(world, x + dx, y + dy)) {
        raid_message(world, "There isn't enough room to push that there.");
        return rc_interaction_result_complete();
    }
    raid_remove_loc(world, LOC_MIRROR, x, y, 0);
    raid_add_loc(world, LOC_MIRROR, 11, rot, x + dx, y + dy, 0, NULL);
    return rc_interaction_result_complete();
}

// Place: on the tile in front of the raider (the way they last stepped).
static RcInteractionHandlerResult op_place(RcWorld *world, RcPlayer *player,
                                           const RcPendingInteraction *pending, void *ctx) {
    (void)ctx;
    if (!het_raid(world, NULL)) return rc_interaction_result_complete();
    int slot = pending->target.inventory_slot;
    if (slot < 0 || slot >= RC_INVENTORY_SIZE || player->inventory[slot].item_id != ITEM_MIRROR)
        return rc_interaction_result_complete();
    int dx = player->x - player->prev_x, dy = player->y - player->prev_y;
    dx = dx > 0 ? 1 : dx < 0 ? -1 : 0;
    dy = dy > 0 ? 1 : dy < 0 ? -1 : 0;
    if (dx && dy) dy = 0;
    if (!dx && !dy) dy = -1;
    int x = player->x + dx, y = player->y + dy;
    if (!free_tile(world, x, y)) {
        raid_message(world, "There isn't enough room to put that here.");
        return rc_interaction_result_complete();
    }
    if (!raid_add_loc(world, LOC_MIRROR, 11, 0, x, y, 0, NULL))
        return rc_interaction_result_complete();
    rc_player_inventory_remove_item(world, ITEM_MIRROR, 1);
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void het_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    HetState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    raid_add_loc(world, LOC_SOURCE, 10, 1, wx(SOURCE_X), wy(SOURCE_Y), 0, NULL);
    raid_add_loc(world, LOC_TARGET, 10, 3, wx(TARGET_X), wy(TARGET_Y), 0, NULL);
    RcNpc *seal = toa_spawn(world, raid, TOA_HET, NPC_SEAL, wx(SEAL_X), wy(SEAL_Y), ROLE_SEAL,
                            true, false);
    if (seal) {
        RcNpcCombatOverride o;
        memset(&o, 0, sizeof(o));
        o.hitpoints = SEAL_HP;
        rc_npc_apply_combat_override(seal, &o);
    }
    for (int i = 0; i < MAX_MIRRORS; i++)
        raid_add_loc(world, LOC_MIRROR, 11, g_mirror_start[i][2], wx(g_mirror_start[i][0]),
                     wy(g_mirror_start[i][1]), 0, NULL);
}

static void het_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid;
    HetState *s = state_of(room);
    s->rise = world->tick;
    s->next_beam = world->tick + FIRST_BEAM;
    s->next_orbs = world->tick + FIRST_ORBS;
}

static void het_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    HetState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    if (s->dead_at) {
        if (world->tick < s->dead_at) return;
        s->dead_at = 0;
        for (int i = 0; i < MAX_ORBS; i++) {
            if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid))
                rc_npc_remove(world, s->orbs[i].uid);
            memset(&s->orbs[i], 0, sizeof(s->orbs[i]));
        }
        for (int y = 31; y <= 33; y++)
            raid_replace_loc(world, LOC_BARRIER, wx(EXIT_X), wy(y), 0, LOC_NONBLOCKING);
        toa_complete_room(world, raid, TOA_HET);
        return;
    }
    RcNpc *seal = seal_npc(world, raid);
    tick_orbs(world, raid, s);
    tick_mining(world, raid, s);
    if (world->tick >= s->next_orbs) {
        spawn_orbs(world, raid, s);
        s->next_orbs = world->tick + ORB_GAP;
    }
    if (s->struck_at) {
        if (world->tick >= s->reseal_at) {
            // The seal closes; the next rise 2 later.
            s->struck_at = 0;
            s->mining = false;
            int idx = rc_npc_def_find(NPC_SEAL);
            if (seal && idx >= 0) rc_npc_set_form(seal, idx);
            s->rise = world->tick + RESEAL_GAP;
            s->next_beam = s->rise + FIRST_BEAM;
        }
        return;
    }
    if (world->tick >= s->next_beam) {
        s->next_beam = world->tick + BEAM_GAP;
        fire_beam(world, raid, s, seal);
    }
}

static void het_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role) {
    (void)raid;
    HetState *s = state_of(room);
    if (role != ROLE_SEAL || s->dead_at) return;
    // The broken seal stays; the room completes the tick after.
    raid_add_loc(world, LOC_SEAL_DEAD, 10, 0, wx(SEAL_X), wy(SEAL_Y), 0, NULL);
    rc_npc_remove(world, npc->uid);
    s->mining = false;
    s->dead_at = world->tick + 1;
}

const ToaRoomOps toa_het_ops = {
    .enter = het_enter,
    .start = het_start,
    .tick = het_tick,
    .npc_died = het_npc_died,
};

// The pickaxe statue is a multiloc on varbit 14440 (the stored pickaxe);
// every form takes the op.
static const int g_statue_forms[] = {LOC_PICKAXE_STATUE, 45470, 45471, 45472, 45473, 45474,
                                     45475, 45476, 45477, 45478, 45479, 45480, 45481, 45482,
                                     45483, 45484, 55808, 55809};

int toa_het_register(RcWorld *world) {
    for (size_t i = 0; i < sizeof(g_statue_forms) / sizeof(g_statue_forms[0]); i++)
        if (!raid_register_object(world, g_statue_forms[i], 0, op_take_pickaxe)) return 0;
    return raid_register_npc(world, NPC_SEAL, 0, op_destroy)
        && raid_register_npc(world, NPC_SEAL_WEAK, 0, op_destroy)
        && raid_register_object(world, LOC_MIRROR, 0, op_pickup)
        && raid_register_object(world, LOC_MIRROR, 1, op_rotate_cw)
        && raid_register_object(world, LOC_MIRROR, 2, op_rotate_ccw)
        && raid_register_object(world, LOC_MIRROR, 3, op_push)
        && raid_register_item(world, ITEM_MIRROR, 0, op_place);
}
