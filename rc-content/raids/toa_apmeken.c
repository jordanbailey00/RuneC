#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/coordinates.h"
#include "../../rc-core/interaction.h"
#include "../../rc-core/items.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"

#include <string.h>

// Path of Apmeken: eight waves of baboons and Apmeken's Sight, the room's
// faults to fix in time. Read from RSProx recordings
// (rsprox-analysis/toa/apmeken.md, 41 visits) with the wiki's rules where
// nothing was recorded (ENCOUNTERS.md section 8). Solo: two of each wave's
// pairs, one vent or one pillar a fault, and no corruption (party only).
// Tiles are square-local (59_82).

enum {
    NPC_BRAWLER = 11709, NPC_THROWER = 11710, NPC_MAGE = 11711,
    NPC_BRAWLER_L = 11712, NPC_THROWER_L = 11713, NPC_MAGE_L = 11714,
    NPC_SHAMAN = 11715, NPC_VOLATILE = 11716, NPC_CURSED = 11717,
    NPC_THRALL = 11718,
    LOC_VENOM = 45493,
    LOC_PILLAR = 45494,
    LOC_PILLAR_SHAKING = 45495,
    LOC_HAMMERS = 45497,
    LOC_POTIONS = 45498,
    LOC_VENT = 45499,
    LOC_PATH_BARRIER = 45135,
    LOC_NONBLOCKING = 29733,
    OBJ_POTION = 27297,
    OBJ_HAMMER = 2347,
    EXIT_BARRIER_X = 44,
    WAVE_COUNT = 8,
    MAX_BABOONS = 40,
    MAX_VENOM = 64,
    VENOM_LIFE = 30,
    SIGHT_FIRST = 30,
    SIGHT_ANSWER = 20,
    SIGHT_MISS = 20,             // recorded at Entry solo (fumes, 1 of 1)
    ROLE_BABOON = 1,
};

typedef enum { B_BRAWLER, B_THROWER, B_MAGE, B_SHAMAN, B_THRALL, B_VOLATILE,
               B_CURSED } BaboonKind;

// Per kind: hitpoints small/large (recorded; shaman and cursed by the
// recordings, not the cache), wiki max hit small/large, reach, cadence and
// the style its counter is.
static const struct {
    int npc_small, npc_large;
    int8_t hp_small, hp_large;
    int8_t max_small, max_large;
    int8_t reach, rate;
    uint8_t style;
    uint8_t counter;
} g_kinds[] = {
    [B_BRAWLER] = {NPC_BRAWLER, NPC_BRAWLER_L, 25, 30, 5, 7, 1, 4, COMBAT_MELEE_CRUSH, COMBAT_MAGIC},
    [B_THROWER] = {NPC_THROWER, NPC_THROWER_L, 30, 35, 5, 7, 5, 4, COMBAT_RANGED, COMBAT_MELEE_CRUSH},
    [B_MAGE] = {NPC_MAGE, NPC_MAGE_L, 20, 25, 5, 7, 5, 4, COMBAT_MAGIC, COMBAT_RANGED},
    [B_SHAMAN] = {NPC_SHAMAN, NPC_SHAMAN, 16, 16, 7, 7, 7, 8, COMBAT_MAGIC, COMBAT_RANGED},
    [B_THRALL] = {NPC_THRALL, NPC_THRALL, 2, 2, 5, 5, 1, 4, COMBAT_MELEE_CRUSH, COMBAT_NONE},
    [B_VOLATILE] = {NPC_VOLATILE, NPC_VOLATILE, 8, 8, 0, 0, 1, 0, COMBAT_NONE, COMBAT_RANGED},
    [B_CURSED] = {NPC_CURSED, NPC_CURSED, 10, 10, 0, 0, 0, 0, COMBAT_NONE, COMBAT_RANGED},
};

// The waves, solo (c = 2), in spawn order; R is a shaman, volatile or
// cursed, evenly.
enum { W_R = 100, W_LARGE = 50 };
static const int8_t g_waves[WAVE_COUNT][6] = {
    {B_BRAWLER, B_BRAWLER, B_SHAMAN, -1},
    {B_THROWER, B_THROWER, B_VOLATILE, -1},
    {B_MAGE, B_MAGE, B_CURSED, -1},
    {W_LARGE + B_THROWER, W_LARGE + B_THROWER, B_CURSED, B_VOLATILE, W_R, -1},
    {W_LARGE + B_MAGE, W_LARGE + B_MAGE, B_VOLATILE, B_SHAMAN, W_R, -1},
    {W_LARGE + B_BRAWLER, W_LARGE + B_BRAWLER, B_SHAMAN, B_CURSED, W_R, -1},
    {W_LARGE + B_BRAWLER, W_LARGE + B_THROWER, B_SHAMAN, B_CURSED, B_CURSED, -1},
    {B_SHAMAN, B_VOLATILE, B_VOLATILE, W_R, W_R, -1},
};
// The six holes they come from.
static const int8_t g_holes[6][2] = {{24, 24}, {32, 24}, {40, 24}, {24, 40}, {32, 40}, {40, 40}};
static const int8_t g_vents[4][2] = {{24, 28}, {24, 36}, {40, 28}, {40, 36}};
static const int8_t g_pillars[4][2] = {{27, 21}, {27, 41}, {35, 21}, {35, 41}};

typedef struct {
    RcNpcId uid;
    uint8_t kind;
    bool large;
    bool wave;            // counts toward a wave's clearing (not thralls)
    RcTick next_attack;
    RcTick fuse_at;       // volatile: the blast
    RcTick removed_at;
    int8_t last_x, last_y; // cursed: where it stood a tick ago
} Baboon;

typedef struct {
    int8_t x, y;
    RcTick until;
} VenomPool;

enum { SIGHT_NONE = 0, SIGHT_FUMES, SIGHT_ROOF };

typedef struct {
    RcTick start;
    uint8_t waves_out;
    RcTick last_wave;
    RcTick next_sight;
    uint8_t sight;            // the fault asked now
    RcTick sight_due;
    bool fixed;
    uint8_t pool_ticks;       // consecutive ticks in venom
    Baboon baboons[MAX_BABOONS];
    VenomPool venom[MAX_VENOM];
    RcTick pillars_back;
} ApmekenState;
TOA_STATE_FITS(ApmekenState);

static ApmekenState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(ApmekenState, room); }
static int wx(int lx) { return toa_room_x(TOA_APMEKEN, lx); }
static int wy(int ly) { return toa_room_y(TOA_APMEKEN, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_APMEKEN, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_APMEKEN, 0); }

static ApmekenState *apmeken(ToaRaid *raid) { return state_of(&raid->rooms[TOA_APMEKEN]); }

static Baboon *baboon_for(ApmekenState *s, RcNpcId uid) {
    for (int i = 0; i < MAX_BABOONS; i++)
        if (s->baboons[i].uid == uid) return &s->baboons[i];
    return NULL;
}

static int live_wave_baboons(RcWorld *world, ApmekenState *s) {
    int n = 0;
    for (int i = 0; i < MAX_BABOONS; i++)
        if (s->baboons[i].uid && s->baboons[i].wave
                && rc_npc_resolve(world, s->baboons[i].uid))
            n++;
    return n;
}

static int count_kind(RcWorld *world, ApmekenState *s, int kind) {
    int n = 0;
    for (int i = 0; i < MAX_BABOONS; i++)
        if (s->baboons[i].uid && s->baboons[i].kind == kind
                && !s->baboons[i].removed_at && rc_npc_resolve(world, s->baboons[i].uid))
            n++;
    return n;
}

static void face_player(RcWorld *world, RcNpc *npc) {
    int dx = world->player.x > npc->x ? 1 : world->player.x < npc->x ? -1 : 0;
    int dy = world->player.y > npc->y ? 1 : world->player.y < npc->y ? -1 : 0;
    if (!dx && !dy) return;
    npc->facing_entity = 0;
    npc->face_angle = (int16_t)rc_direction_face_angle(rc_direction_from_delta(dx, dy));
    npc->face_angle_seq++;
}

static RcNpc *spawn_baboon(RcWorld *world, ToaRaid *raid, ApmekenState *s, int kind,
                           bool large, int x, int y, bool wave) {
    int slot = -1;
    for (int i = 0; i < MAX_BABOONS && slot < 0; i++)
        if (!s->baboons[i].uid) slot = i;
    if (slot < 0) return NULL;
    int npc_id = large ? g_kinds[kind].npc_large : g_kinds[kind].npc_small;
    RcNpc *npc = toa_spawn(world, raid, TOA_APMEKEN, npc_id, wx(x), wy(y),
                           ROLE_BABOON, true, false);
    if (!npc) return NULL;
    // Baboon health does not scale (the thrall's does: 2 x the raid
    // factor); attacks scale with the damage factor.
    RcNpcCombatOverride o;
    memset(&o, 0, sizeof(o));
    o.hitpoints = kind == B_THRALL ? 2 * toa_raid_factor(raid) / 1000
                : large ? g_kinds[kind].hp_large : g_kinds[kind].hp_small;
    // Hugely defensive against everything but its counter.
    for (int st = 0; st < 5; st++) o.defence_bonus[st] = 1000;
    int counter = g_kinds[kind].counter;
    if (counter == COMBAT_MAGIC) o.defence_bonus[4] = -64;
    else if (counter == COMBAT_RANGED) o.defence_bonus[3] = -64;
    else if (counter != COMBAT_NONE)
        for (int st = 0; st < 3; st++) o.defence_bonus[st] = -64;
    else
        for (int st = 0; st < 5; st++) o.defence_bonus[st] = 0;
    rc_npc_apply_combat_override(npc, &o);
    face_player(world, npc);
    s->baboons[slot] = (Baboon){
        .uid = npc->uid, .kind = (uint8_t)kind, .large = large, .wave = wave,
        // Ranged and magic baboons start 2 after spawning.
        .next_attack = world->tick + 2,
        .last_x = (int8_t)x, .last_y = (int8_t)y,
    };
    return npc;
}

static void spawn_wave(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    if (s->waves_out >= WAVE_COUNT) return;
    const int8_t *row = g_waves[s->waves_out];
    bool used[6] = {false};
    for (int i = 0; row[i] >= 0 && i < 6; i++) {
        int kind = row[i];
        bool large = false;
        if (kind == W_R) {
            static const int8_t r[3] = {B_SHAMAN, B_VOLATILE, B_CURSED};
            kind = r[raid_rand(world, 3)];
        } else if (kind >= W_LARGE) {
            kind -= W_LARGE;
            large = true;
        }
        // Each baboon takes a hole of its own at random.
        int hole = raid_rand(world, 6);
        for (int k = 0; k < 6 && used[hole]; k++) hole = (hole + 1) % 6;
        used[hole] = true;
        spawn_baboon(world, raid, s, kind, large, g_holes[hole][0], g_holes[hole][1], true);
    }
    s->waves_out++;
    s->last_wave = world->tick;
}

// Wave 1 on S + 16; the next on the first tick at least 4 after the last
// that the room is down to MIN wave baboons (solo: 2, 3 before wave 8).
static void tick_waves(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    if (s->waves_out == 0) {
        if (world->tick >= s->start + 16) spawn_wave(world, raid, s);
        return;
    }
    if (s->waves_out >= WAVE_COUNT || world->tick < s->last_wave + 4) return;
    int min = s->waves_out + 1 == WAVE_COUNT ? 3 : 2;
    if (live_wave_baboons(world, s) <= min) spawn_wave(world, raid, s);
}

// ---------------------------------------------------------------------------
// Baboons.

static void chase(RcWorld *world, RcNpc *npc, int reach) {
    RcRouteTarget target = rc_route_target_rectangle(
        world->player.x, world->player.y, 1, 1, 1, reach, false, reach > 1);
    rc_npc_route_request(world, npc, &target, RC_NPC_ROUTE_CHASE, false);
}

static void kill_baboon(RcWorld *world, Baboon *b, int after) {
    RcNpc *npc = rc_npc_resolve(world, b->uid);
    if (npc && !npc->is_dead) {
        npc->current_hp = 0;
        npc->is_dead = true;
    }
    if (!b->removed_at) b->removed_at = world->tick + after;
}

// A volatile beside its raider goes off 4 ticks later: the 3x3 around it
// is hit for damage scaling with what it had left (estimate) and every
// baboon in it dies.
static void volatile_blast(RcWorld *world, ToaRaid *raid, ApmekenState *s, Baboon *b,
                           RcNpc *npc) {
    int left = npc->current_hp > 0 ? npc->current_hp : 0;
    if (raid_chebyshev(npc->x - 1, npc->y - 1, 3, world->player.x, world->player.y, 1) == 0)
        toa_hit_player(world, raid,
                       (left + 4) * toa_damage_factor(raid, TOA_APMEKEN) / 1000);
    for (int i = 0; i < MAX_BABOONS; i++) {
        Baboon *other = &s->baboons[i];
        RcNpc *o = other->uid ? rc_npc_resolve(world, other->uid) : NULL;
        if (!o || other == b || other->removed_at) continue;
        if (raid_chebyshev(npc->x - 1, npc->y - 1, 3, o->x, o->y, 1) == 0)
            kill_baboon(world, other, 3);
    }
    kill_baboon(world, b, 0);
}

static void baboon_attack(RcWorld *world, ToaRaid *raid, ApmekenState *s, Baboon *b,
                          RcNpc *npc) {
    int kind = b->kind;
    if (kind == B_SHAMAN && count_kind(world, s, B_THRALL) < 4) {
        rc_combat_record_encounter_action(world, npc, true, world->player.x,
                                          world->player.y, COMBAT_NONE, 0, "Summon");
        for (int tries = 0; tries < 12; tries++) {
            int x = lx_of(npc->x) - 3 + raid_rand(world, 7);
            int y = ly_of(npc->y) - 3 + raid_rand(world, 7);
            if (raid_tile_walkable(world, wx(x), wy(y), 0)) {
                spawn_baboon(world, raid, s, B_THRALL, false, x, y, false);
                break;
            }
        }
        return;
    }
    int max = b->large ? g_kinds[kind].max_large : g_kinds[kind].max_small;
    static const char *keys[] = {"Melee", "Ranged", "Magic"};
    int style = g_kinds[kind].style;
    RcNpcScriptedAttack a = {
        .style = (RcCombatStyle)style,
        .max_hit = max * toa_damage_factor(raid, TOA_APMEKEN) / 1000,
        .delay = style == COMBAT_MELEE_CRUSH ? 1 : 3,
        .protected_pct = 0,
        .key = keys[style == COMBAT_RANGED ? 1 : style == COMBAT_MAGIC ? 2 : 0],
    };
    rc_combat_npc_scripted_attack(world, npc, &a);
}

static void tick_baboons(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    RcPlayer *p = &world->player;
    for (int i = 0; i < MAX_BABOONS; i++) {
        Baboon *b = &s->baboons[i];
        if (!b->uid) continue;
        RcNpc *npc = rc_npc_resolve(world, b->uid);
        if (b->removed_at) {
            if (world->tick >= b->removed_at) {
                if (npc) rc_npc_remove(world, b->uid);
                memset(b, 0, sizeof(*b));
            }
            continue;
        }
        if (!npc || npc->is_dead) {
            // Removed 3 after death (1 for a killed volatile).
            kill_baboon(world, b, b->kind == B_VOLATILE ? 1 : 3);
            continue;
        }
        int dist = raid_player_distance(world, npc);
        if (b->kind == B_CURSED) {
            // It wanders, leaving venom where it stood a tick ago.
            int lx = lx_of(npc->x), ly = ly_of(npc->y);
            bool pooled = false;
            for (int v = 0; v < MAX_VENOM; v++)
                if (s->venom[v].until && s->venom[v].x == b->last_x
                        && s->venom[v].y == b->last_y)
                    pooled = true;
            if (!pooled && (b->last_x != lx || b->last_y != ly)) {
                for (int v = 0; v < MAX_VENOM; v++) {
                    if (s->venom[v].until) continue;
                    if (raid_add_loc(world, LOC_VENOM, 10, raid_rand(world, 3),
                                     wx(b->last_x), wy(b->last_y), 0, NULL))
                        s->venom[v] = (VenomPool){b->last_x, b->last_y,
                                                  world->tick + VENOM_LIFE};
                    break;
                }
            }
            b->last_x = (int8_t)lx;
            b->last_y = (int8_t)ly;
            if (npc->route_len == 0) {
                int tx = 22 + raid_rand(world, 21), ty = 22 + raid_rand(world, 21);
                RcRouteTarget target = rc_route_target_point(wx(tx), wy(ty));
                rc_npc_route_request(world, npc, &target, RC_NPC_ROUTE_SCRIPTED, true);
            }
            continue;
        }
        if (b->kind == B_VOLATILE) {
            if (b->fuse_at) {
                if (world->tick == b->fuse_at - 2)
                    rc_combat_record_encounter_action(world, npc, false, npc->x, npc->y,
                                                      COMBAT_NONE, 0, "Explode");
                if (world->tick >= b->fuse_at) volatile_blast(world, raid, s, b, npc);
            } else if (dist <= 1) {
                b->fuse_at = world->tick + 4;
            } else {
                chase(world, npc, 1);
            }
            continue;
        }
        int reach = g_kinds[b->kind].reach;
        if (dist > reach) {
            chase(world, npc, reach);
        } else if (world->tick >= b->next_attack && !p->is_dead) {
            face_player(world, npc);
            baboon_attack(world, raid, s, b, npc);
            b->next_attack = world->tick + g_kinds[b->kind].rate;
        }
    }
}

// Venom: a raider in a pool takes a venom splat the tick after, every tick
// they stay, rising 6 to 16; pools last 30 ticks.
static void tick_venom(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    RcPlayer *p = &world->player;
    bool in_pool = false;
    for (int v = 0; v < MAX_VENOM; v++) {
        VenomPool *pool = &s->venom[v];
        if (!pool->until) continue;
        if (world->tick >= pool->until) {
            raid_remove_loc(world, LOC_VENOM, wx(pool->x), wy(pool->y), 0);
            memset(pool, 0, sizeof(*pool));
            continue;
        }
        if (pool->x == lx_of(p->prev_x) && pool->y == ly_of(p->prev_y)) in_pool = true;
    }
    if (!in_pool || p->is_dead) {
        s->pool_ticks = 0;
        return;
    }
    if (s->pool_ticks == 0) raid_message(world, "You have been poisoned by venom!");
    int damage = 6 + 2 * (s->pool_ticks < 5 ? s->pool_ticks : 5);
    s->pool_ticks++;
    toa_hit_player(world, raid, damage);
}

// ---------------------------------------------------------------------------
// Apmeken's Sight: the first fault on S + 30, each next 50 after the last
// less 2 for every two waves out; answered within 20 ticks or it hurts.

static void sight_warning(RcWorld *world, ApmekenState *s) {
    s->sight = raid_rand(world, 2) ? SIGHT_ROOF : SIGHT_FUMES;
    s->sight_due = world->tick + SIGHT_ANSWER;
    s->fixed = false;
    raid_message(world, s->sight == SIGHT_FUMES
                 ? "<col=a53fff>You sense some strange fumes coming from holes in the floor."
                 : "<col=a53fff>You sense an issue with the roof supports.");
    int gap = 50 - 2 * (s->waves_out / 2);
    s->next_sight = world->tick + (RcTick)gap;
}

static void sight_fail(RcWorld *world, ToaRaid *raid, ApmekenState *s, int fault) {
    if (fault == SIGHT_FUMES) {
        raid_message(world, "<col=ff3045>The fumes filling the room suddenly ignite!");
    } else {
        raid_message(world, "<col=ff3045>Damaged roof supports cause some debris to "
                     "fall on you!");
        for (int i = 0; i < 4; i++)
            raid_replace_loc(world, LOC_PILLAR, wx(g_pillars[i][0]), wy(g_pillars[i][1]),
                             0, LOC_PILLAR_SHAKING);
        s->pillars_back = world->tick + 4;
    }
    toa_hit_player(world, raid, SIGHT_MISS);
}

static void tick_sight(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    if (s->pillars_back && world->tick >= s->pillars_back) {
        for (int i = 0; i < 4; i++)
            raid_replace_loc(world, LOC_PILLAR_SHAKING, wx(g_pillars[i][0]),
                             wy(g_pillars[i][1]), 0, LOC_PILLAR);
        s->pillars_back = 0;
    }
    if (s->sight && world->tick >= s->sight_due) {
        if (!s->fixed) sight_fail(world, raid, s, s->sight);
        s->sight = SIGHT_NONE;
    }
    if (world->tick >= s->next_sight) sight_warning(world, s);
}

// A fix: the fault asked is answered; the wrong one goes off on its own.
static void fix(RcWorld *world, ToaRaid *raid, int fault) {
    ApmekenState *s = apmeken(raid);
    if (s->sight == fault && !s->fixed) {
        s->fixed = true;
        raid_message(world, fault == SIGHT_FUMES
                     ? "<col=229628>You neutralise the fumes coming from the hole."
                     : "<col=229628>You repair the damaged roof support.");
        raid_message(world, fault == SIGHT_FUMES
                     ? "<col=3366ff>Apmeken's Sight guides you into neutralising some dangerous fumes."
                     : "<col=3366ff>Apmeken's Sight guides you into repairing the roof supports.");
        return;
    }
    if (s->sight == fault && s->fixed) {
        raid_message(world, fault == SIGHT_FUMES
                     ? "The fumes from this hole have already been neutralised."
                     : "This roof support has already been repaired.");
        return;
    }
    sight_fail(world, raid, s, fault);
}

static bool on_vent(const RcPlayer *p) {
    for (int i = 0; i < 4; i++)
        if (lx_of(p->x) == g_vents[i][0] && ly_of(p->y) == g_vents[i][1]) return true;
    return false;
}

static RcInteractionHandlerResult pour_potion(RcWorld *world, RcPlayer *player,
                                              const RcPendingInteraction *pending,
                                              void *ctx) {
    (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid || raid->current_room != TOA_APMEKEN)
        return rc_interaction_result_complete();
    if (!on_vent(player)) {
        raid_message(world, "You pour the potion on the floor, but nothing happens.");
        return rc_interaction_result_complete();
    }
    fix(world, raid, SIGHT_FUMES);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult repair_pillar(RcWorld *world, RcPlayer *player,
                                                const RcPendingInteraction *pending,
                                                void *ctx) {
    (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    if (raid_inventory_count(player, OBJ_HAMMER) <= 0) {
        raid_message(world, "You need a hammer to repair the roof support.");
        return rc_interaction_result_complete();
    }
    fix(world, raid, SIGHT_ROOF);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult take_potions(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending,
                                               void *ctx) {
    (void)player; (void)pending; (void)ctx;
    if (rc_player_inventory_add(world, OBJ_POTION, 1, 0).code == RC_ITEM_RESULT_OK)
        raid_message(world, "You take some potions.");
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult take_hammer(RcWorld *world, RcPlayer *player,
                                              const RcPendingInteraction *pending,
                                              void *ctx) {
    (void)pending; (void)ctx;
    if (raid_inventory_count(player, OBJ_HAMMER) > 0) return rc_interaction_result_complete();
    if (rc_player_inventory_add(world, OBJ_HAMMER, 1, 0).code == RC_ITEM_RESULT_OK)
        raid_message(world, "You take a hammer.");
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void apmeken_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)world; (void)raid;
    memset(state_of(room), 0, sizeof(ApmekenState));
}

static void apmeken_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid;
    ApmekenState *s = state_of(room);
    s->start = world->tick;
    s->next_sight = world->tick + SIGHT_FIRST;
    raid_message(world, "You have been granted Apmeken's Sight.");
}

static void complete(RcWorld *world, ToaRaid *raid, ApmekenState *s) {
    toa_complete_room(world, raid, TOA_APMEKEN);
    for (int y = 31; y <= 33; y++)
        raid_replace_loc(world, LOC_PATH_BARRIER, wx(EXIT_BARRIER_X), wy(y), 0,
                         LOC_NONBLOCKING);
    for (int v = 0; v < MAX_VENOM; v++) {
        if (!s->venom[v].until) continue;
        raid_remove_loc(world, LOC_VENOM, wx(s->venom[v].x), wy(s->venom[v].y), 0);
        memset(&s->venom[v], 0, sizeof(s->venom[v]));
    }
    s->sight = SIGHT_NONE;
}

static void apmeken_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    ApmekenState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    tick_waves(world, raid, s);
    tick_baboons(world, raid, s);
    tick_venom(world, raid, s);
    tick_sight(world, raid, s);
    // Complete when the last baboon of wave 8 (thralls too) is gone.
    if (s->waves_out == WAVE_COUNT) {
        bool any = false;
        for (int i = 0; i < MAX_BABOONS; i++) if (s->baboons[i].uid) any = true;
        if (!any) complete(world, raid, s);
    }
}

static void apmeken_reset(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)raid; (void)room;
    int n = raid_inventory_count(&world->player, OBJ_POTION);
    if (n > 0) rc_player_inventory_remove_item(world, OBJ_POTION, n);
}

const ToaRoomOps toa_apmeken_ops = {
    .enter = apmeken_enter,
    .start = apmeken_start,
    .tick = apmeken_tick,
    .reset = apmeken_reset,
};

int toa_apmeken_register(RcWorld *world) {
    int ok = raid_register_object(world, LOC_POTIONS, 0, take_potions);
    ok &= raid_register_object(world, LOC_HAMMERS, 0, take_hammer);
    ok &= raid_register_object(world, LOC_PILLAR, 0, repair_pillar);
    ok &= raid_register_item(world, OBJ_POTION, 0, pour_potion);
    ok &= raid_register_item_on_object(world, OBJ_POTION, LOC_VENT, pour_potion);
    return ok;
}
