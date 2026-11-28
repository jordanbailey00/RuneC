#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"
#include "../../rc-core/prayer.h"

#include <stdlib.h>
#include <string.h>

// Kephri, the Path of Scabaras's boss: three shields, two stuns with their
// swarms, bomber scarabs and guardians, then her body. Her cast clock (the
// radial fireballs and the specials), the dung strike's throw and line, the
// eggs and their agile scarabs, and the guardians are read from RSProx
// recordings (rsprox-analysis/toa/kephri.md, 8 kills), the wiki and NR where
// nothing was recorded; values and gaps in rc-content/README.md 2.3. Tiles
// are square-local (55_84): the arena is x 23-39, y 24-40, her middle (31, 32).

enum {
    NPC_KEPHRI = 11719,
    NPC_KEPHRI_STUNNED = 11720,
    NPC_KEPHRI_ENRAGED = 11721,
    NPC_KEPHRI_DEAD = 11722,
    NPC_SWARM = 11723,
    NPC_SOLDIER = 11724,          // toa_kephri_guardian_melee
    NPC_SPITTING = 11725,         // toa_kephri_guardian_ranged
    NPC_ARCANE = 11726,           // toa_kephri_guardian_mage
    NPC_AGILE = 11727,            // toa_kephri_scarab_rangekite
    NPC_EGG_EXPLODE = 11728,
    NPC_EGG_HATCH = 11729,
    LOC_DUNG = 45504,
    LOC_BLOCKER = 32740,          // invisible_type8_blocking_size5
    HOME_X = 29, HOME_Y = 30,     // her 5x5's south-west tile
    MID_X = 31, MID_Y = 32,
    ARENA_X0 = 23, ARENA_X1 = 39, ARENA_Y0 = 24, ARENA_Y1 = 40,
    FIRST_CAST = 6,               // radials on S + 6 and every 6
    CAST_GAP = 6,
    FIRST_RADIALS = 3,            // S + 6, 12, 18; the first mark on S + 24
    RADIAL_RELEASE = 3,           // the fireball leaves 3 after the cast
    DUNG_MARK = 5,                // the mark 5 before the strike
    DUNG_LINE = 2,                // the line drawn 2 after the strike
    DUNG_FIRST = 4,               // its first three tiles land 4 after, the rest 5
    DUNG_NEXT = 8,                // the next cast 8 after the strike
    EGGS_LAND = 4,
    EGG_LIFE = 15,
    EGGS_NEXT = 6,
    KITE_LIMIT = 4,               // eggs give way to a strike above this (solo)
    STUN_FIRST = 54,              // solo; 51 the second
    STUN_SECOND = 51,
    WAKE_CAST = 7,
    SWARM_FIRST = 5,
    SWARM_WALK = 3,               // stands 3, walks, is absorbed on +10
    SWARM_ABSORB = 10,
    SWARM_HEAL_PCT = 11,          // of the pool (recorded ~11 %)
    SHIELD_CAP_PCT = 115,
    BOMBER_FIRST = 4,             // D + 4..9, then every 12
    BOMBER_GAP = 12,
    BOMBER_FLIGHT = 4,
    RADIAL_MAX = 24,              // wiki, x the damage factor
    MAGIC_PROTECTED_PCT = 34,     // Protect from Magic takes about two thirds
    DUNG_HIT = 8,                 // scaled: 8 recorded at Entry
    EGG_BLAST = 10,               // estimate, scaled
    SPIT_MAX = 10,                // wiki, scaled
    SPIT_RATE = 3,
    SPIT_RANGE = 12,
    SPIT_PROTECTED_PCT = 20,      // Protect from Missiles only cuts it
    SOLDIER_MAX = 17,             // wiki: slash, every 7
    SOLDIER_RATE = 7,
    SOLDIER_HEAL = 6,             // solo, every 4
    SOLDIER_HEAL_GAP = 4,
    ARCANE_MAX = 65,              // wiki: through everything
    ARCANE_FIRST_RING = 5,
    ARCANE_RING_GAP = 3,
    ARCANE_RINGS = 8,
    ARCANE_MOVE_HIT = 39,
    AGILE_MAX = 5,                // wiki; agile scarabs do not scale
    AGILE_RATE = 4,
    AGILE_FIRST = 4,
    GUARDIAN_HP = 40,
    MAX_SWARMS = 32, MAX_EGGS = 12, MAX_BLASTS = 32, MAX_AGILE = 16, MAX_DUNG = 160,
};

enum { PHASE_SHIELD = 0, PHASE_STUN, PHASE_ENRAGED, PHASE_DEAD };
enum { ROLE_KEPHRI = 1, ROLE_SWARM, ROLE_EGG, ROLE_AGILE, ROLE_SPITTING, ROLE_SOLDIER,
       ROLE_ARCANE };
enum { BLAST_FIREBALL = 1, BLAST_BOMBER, BLAST_EGG };

// The swarms' eight spawn points round the wall (NR), clockwise.
static const int8_t g_swarm_points[8][2] = {{23, 28}, {23, 34}, {27, 40}, {33, 40},
                                            {39, 34}, {39, 28}, {33, 24}, {27, 24}};
// The arcane scarab's posts in their order (wiki: SE, NW, mid-S, NE).
static const int8_t g_arcane_posts[4][2] = {{36, 25}, {24, 37}, {30, 25}, {36, 37}};
// The eggs' two 12-tile layouts, from her middle (estimates: the recordings
// keep two fixed layouts but not their tiles here).
static const int8_t g_egg_layouts[2][12][2] = {
    {{-4, -4}, {0, -5}, {4, -4}, {-5, 0}, {5, 0}, {-4, 4}, {0, 5}, {4, 4},
     {-6, -2}, {6, 2}, {-2, 6}, {2, -6}},
    {{-5, -2}, {-2, -5}, {2, -5}, {5, -2}, {5, 2}, {2, 5}, {-2, 5}, {-5, 2},
     {-7, 0}, {7, 0}, {0, 7}, {0, -7}},
};

typedef struct {
    RcNpcId uid;
    RcTick rose;
} KSwarm;

typedef struct {
    RcNpcId uid;
    RcTick landed;
    bool hatch;
} KEgg;

typedef struct {
    RcTick land;
    int8_t x, y;
    uint8_t radius;
    uint8_t kind;
} KBlast;

typedef struct {
    RcNpcId uid;
    RcTick next_attack;
} KAgile;

typedef struct {
    uint8_t phase;
    uint8_t breaks;
    int pool, body;
    RcTick start;
    RcTick next_cast;
    int8_t radials_left;
    bool next_is_eggs;
    RcTick release_at;          // a radial's fireball
    // The dung strike.
    RcTick strike_at;
    RcTick line_at, land_at;
    int8_t line_x[16], line_y[16];
    uint8_t line_n;
    int8_t dung_x[MAX_DUNG], dung_y[MAX_DUNG];
    int dung_n;
    // Eggs.
    RcTick eggs_land_at;
    uint8_t egg_layout;
    KEgg eggs[MAX_EGGS];
    // The stun.
    RcTick stun_end;
    RcTick next_swarm;
    uint8_t swarms_out;
    int8_t swarm_point;
    RcTick next_bomber;
    int heals;
    KSwarm swarms[MAX_SWARMS];
    KBlast blasts[MAX_BLASTS];
    KAgile agile[MAX_AGILE];
    // Guardians.
    RcNpcId spitting, soldier, arcane;
    RcTick spit_attack, soldier_attack, soldier_heal;
    RcTick arcane_ring;
    uint8_t arcane_rings, arcane_post;
    RcTick dead_at;
} KephriState;
TOA_STATE_FITS(KephriState);

static KephriState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(KephriState, room); }
static int wx(int lx) { return toa_room_x(TOA_KEPHRI, lx); }
static int wy(int ly) { return toa_room_y(TOA_KEPHRI, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_KEPHRI, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_KEPHRI, 0); }
static int sign(int v) { return v > 0 ? 1 : v < 0 ? -1 : 0; }

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_KEPHRI) / 1000;
}

static void set_form(RcWorld *world, ToaRaid *raid, RcNpc *npc, int npc_id, bool rescale) {
    int idx = rc_npc_def_find(npc_id);
    if (!npc || idx < 0) return;
    rc_npc_set_form(npc, idx);
    if (rescale) toa_rescale_form(world, raid, TOA_KEPHRI, npc);
}

static void act(RcWorld *world, RcNpc *npc, const char *key, int x, int y) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, x, y, COMBAT_NONE, 0, key);
}

static bool in_arena(int x, int y) {
    return x >= ARENA_X0 && x <= ARENA_X1 && y >= ARENA_Y0 && y <= ARENA_Y1;
}

static bool under_her(int x, int y) {
    return x >= HOME_X && x < HOME_X + 5 && y >= HOME_Y && y < HOME_Y + 5;
}

static RcNpc *kephri(RcWorld *world, ToaRoom *room) {
    return toa_room_npc(world, room, ROLE_KEPHRI);
}

static int player_lx(const RcWorld *world) { return lx_of(world->player.x); }
static int player_ly(const RcWorld *world) { return ly_of(world->player.y); }

static void magic_hit(RcWorld *world, ToaRaid *raid, int damage) {
    if (world->player.active_prayers & PRAYER_PROTECT_MAGIC)
        damage = damage * MAGIC_PROTECTED_PCT / 100;
    toa_hit_player(world, raid, damage);
}

static void add_blast(KephriState *s, int x, int y, int radius, int kind, RcTick land) {
    for (int i = 0; i < MAX_BLASTS; i++) {
        if (s->blasts[i].land) continue;
        s->blasts[i] = (KBlast){.land = land, .x = (int8_t)x, .y = (int8_t)y,
                                .radius = (uint8_t)radius, .kind = (uint8_t)kind};
        return;
    }
}

static void land_blasts(RcWorld *world, ToaRaid *raid, KephriState *s) {
    for (int i = 0; i < MAX_BLASTS; i++) {
        KBlast *b = &s->blasts[i];
        if (!b->land || world->tick < b->land) continue;
        int dx = abs(player_lx(world) - b->x), dy = abs(player_ly(world) - b->y);
        if (!world->player.is_dead && dx <= b->radius && dy <= b->radius) {
            if (b->kind == BLAST_EGG) {
                raid_message(world, "You are damaged by a nearby egg explosion!");
                toa_hit_player(world, raid, 1 + raid_rand(world, scaled(raid, EGG_BLAST)));
            } else {
                magic_hit(world, raid, 1 + raid_rand(world, scaled(raid, RADIAL_MAX)));
            }
        }
        b->land = 0;
    }
}

// ---------------------------------------------------------------------------
// Her radial: one fireball, aimed on the release at the tile the raider stood
// on, a 3x3 with Aerial Assault; flight 120 / 90 / 60 by path level.

static int fireball_flight(const ToaRaid *raid) {
    int level = toa_path_level(raid, TOA_KEPHRI);
    return level >= 3 ? 2 : level == 2 ? 3 : 4;
}

static void release_fireball(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    s->release_at = 0;
    int x = player_lx(world), y = player_ly(world);
    int flight = fireball_flight(raid);
    rc_combat_record_encounter_action(world, k, false, wx(x), wy(y), COMBAT_MAGIC, flight,
                                      "Fireball");
    add_blast(s, x, y, toa_invocation(raid, TOA_INV_AERIAL_ASSAULT) ? 1 : 0, BLAST_FIREBALL,
              world->tick + flight);
}

// ---------------------------------------------------------------------------
// The dung strike: the raider is thrown away from her to the arena's edge or
// the tile before dung, and a line of dung falls from the ring 3 out to them.

static bool dung_at(const KephriState *s, int x, int y) {
    for (int i = 0; i < s->dung_n; i++)
        if (s->dung_x[i] == x && s->dung_y[i] == y) return true;
    return false;
}

// The throw's direction from the raider's offset to her middle: diagonal
// while the shorter offset is more than half the longer, the longer axis
// alone below; at exactly half, an offset to the left of the longer axis
// (looking out) goes straight and one to its right diagonally.
static void throw_direction(int dx, int dy, int *sx, int *sy) {
    int adx = abs(dx), ady = abs(dy);
    int lng = adx > ady ? adx : ady, sht = adx > ady ? ady : adx;
    if (lng == 0) {
        *sx = -1; *sy = 0;
        return;
    }
    bool diagonal = 2 * sht > lng;
    if (2 * sht == lng && sht > 0) {
        // Looking out along the longer axis; its left is a quarter turn
        // anticlockwise.
        int lx = adx >= ady ? sign(dx) : 0, ly = adx >= ady ? 0 : sign(dy);
        int left_x = -ly, left_y = lx;
        int px = adx >= ady ? 0 : dx, py = adx >= ady ? dy : 0;
        diagonal = px * left_x + py * left_y < 0;
    }
    if (diagonal) {
        *sx = sign(dx); *sy = sign(dy);
    } else if (adx >= ady) {
        *sx = sign(dx); *sy = 0;
    } else {
        *sx = 0; *sy = sign(dy);
    }
}

static void rotate_ccw(int *x, int *y) {
    int t = *x;
    *x = -*y;
    *y = t;
}

// The dung line from its origin to the landing tile (that tile left free).
static void draw_line(KephriState *s, int lx, int ly) {
    int dx = lx - MID_X, dy = ly - MID_Y;
    int adx = abs(dx), ady = abs(dy);
    int lng = adx > ady ? adx : ady, sht = adx > ady ? ady : adx;
    int ox, oy;
    if (2 * sht > lng) {
        ox = 3 * sign(dx);
        oy = 3 * sign(dy);
    } else if (adx >= ady) {
        ox = 3 * sign(dx);
        oy = dy < -2 ? -2 : dy > 2 ? 2 : dy;
    } else {
        oy = 3 * sign(dy);
        ox = dx < -2 ? -2 : dx > 2 ? 2 : dx;
    }
    int stx = dx - ox, sty = dy - oy;
    s->line_n = 0;
    if (!stx && !sty) return;
    // Turned so the step points east to north.
    int turns = 0;
    while (!(stx > 0 && sty >= 0)) {
        rotate_ccw(&stx, &sty);
        turns++;
    }
    int n = stx >= sty ? stx : sty;
    for (int k = 0; k < n && s->line_n < 16; k++) {
        int tx, ty;
        if (stx >= sty) {
            tx = k;
            ty = (k * sty + (sty > 0 ? sty - 1 : 0)) / stx;
        } else {
            int bias = sty - 1 < stx ? sty - 1 : stx;
            static const int8_t table[6][3] = {{1, 2, 1}, {1, 5, 1}, {2, 5, 2},
                                               {3, 4, 3}, {3, 5, 4}, {4, 5, 4}};
            for (int t = 0; t < 6; t++)
                if (table[t][0] == stx && table[t][1] == sty) bias = table[t][2];
            ty = k;
            tx = (k * stx + bias) / sty;
        }
        for (int t = 0; t < (4 - turns) % 4; t++) rotate_ccw(&tx, &ty);
        int x = MID_X + ox + tx, y = MID_Y + oy + ty;
        if (in_arena(x, y) && !under_her(x, y)) {
            s->line_x[s->line_n] = (int8_t)x;
            s->line_y[s->line_n] = (int8_t)y;
            s->line_n++;
        }
    }
}

static void throw_raider(RcWorld *world, KephriState *s) {
    int x = player_lx(world), y = player_ly(world);
    int sx, sy;
    throw_direction(x - MID_X, y - MID_Y, &sx, &sy);
    while (in_arena(x + sx, y + sy) && !dung_at(s, x + sx, y + sy)
           && raid_tile_walkable(world, wx(x + sx), wy(y + sy), 0))
        x += sx, y += sy;
    raid_message(world, "Kephri throws you back!");
    rc_world_relocate_player(world, wx(x), wy(y), 0);
    rc_world_delay_player(world, 3);
    s->line_at = world->tick + DUNG_LINE;
}

static void dung_strike(RcWorld *world, KephriState *s, RcNpc *k) {
    act(world, k, "Special", wx(MID_X), wy(MID_Y));
    throw_raider(world, s);
}

static void land_dung(RcWorld *world, ToaRaid *raid, KephriState *s, int from, int to) {
    for (int i = from; i < to && i < s->line_n; i++) {
        int x = s->line_x[i], y = s->line_y[i];
        if (dung_at(s, x, y) || s->dung_n >= MAX_DUNG) continue;
        if (!raid_add_loc(world, LOC_DUNG, 10, raid_rand(world, 4), wx(x), wy(y), 0, NULL))
            continue;
        s->dung_x[s->dung_n] = (int8_t)x;
        s->dung_y[s->dung_n] = (int8_t)y;
        s->dung_n++;
        if (player_lx(world) == x && player_ly(world) == y)
            toa_hit_player(world, raid, scaled(raid, DUNG_HIT));
    }
}

// ---------------------------------------------------------------------------
// Eggs: twelve, two hatching solo (3-6 with Lively Larvae); each is gone 15
// after it lands, a hatching one leaving an agile scarab, an exploding one
// going off over its 3x3.

static void throw_eggs(RcWorld *world, KephriState *s, RcNpc *k) {
    act(world, k, "Special", wx(MID_X), wy(MID_Y));
    s->egg_layout = (uint8_t)raid_rand(world, 2);
    for (int i = 0; i < MAX_EGGS; i++) {
        int x = MID_X + g_egg_layouts[s->egg_layout][i][0];
        int y = MID_Y + g_egg_layouts[s->egg_layout][i][1];
        rc_combat_record_encounter_action(world, k, false, wx(x), wy(y), COMBAT_NONE,
                                          EGGS_LAND, "Eggs");
    }
    s->eggs_land_at = world->tick + EGGS_LAND;
}

static void land_eggs(RcWorld *world, ToaRaid *raid, KephriState *s) {
    s->eggs_land_at = 0;
    int hatch = toa_invocation(raid, TOA_INV_LIVELY_LARVAE) ? 3 + raid_rand(world, 4) : 2;
    bool hatching[MAX_EGGS] = {false};
    for (int n = 0; n < hatch; n++) {
        int i = raid_rand(world, MAX_EGGS);
        while (hatching[i]) i = (i + 1) % MAX_EGGS;
        hatching[i] = true;
    }
    for (int i = 0; i < MAX_EGGS; i++) {
        if (s->eggs[i].uid && rc_npc_resolve(world, s->eggs[i].uid)) continue;
        int x = MID_X + g_egg_layouts[s->egg_layout][i][0];
        int y = MID_Y + g_egg_layouts[s->egg_layout][i][1];
        RcNpc *egg = toa_spawn(world, raid, TOA_KEPHRI,
                               hatching[i] ? NPC_EGG_HATCH : NPC_EGG_EXPLODE, wx(x), wy(y),
                               ROLE_EGG, true, false);
        if (!egg) continue;
        egg->force_player_max_hit = true;
        s->eggs[i] = (KEgg){.uid = egg->uid, .landed = world->tick, .hatch = hatching[i]};
    }
}

static void add_agile(RcWorld *world, ToaRaid *raid, KephriState *s, int x, int y) {
    for (int i = 0; i < MAX_AGILE; i++) {
        if (s->agile[i].uid && rc_npc_resolve(world, s->agile[i].uid)) continue;
        RcNpc *a = toa_spawn(world, raid, TOA_KEPHRI, NPC_AGILE, wx(x), wy(y), ROLE_AGILE,
                             true, false);
        if (a) s->agile[i] = (KAgile){.uid = a->uid, .next_attack = world->tick + AGILE_FIRST};
        return;
    }
}

static void tick_eggs(RcWorld *world, ToaRaid *raid, KephriState *s) {
    for (int i = 0; i < MAX_EGGS; i++) {
        KEgg *e = &s->eggs[i];
        if (!e->uid) continue;
        RcNpc *egg = rc_npc_resolve(world, e->uid);
        if (!egg || egg->is_dead) {
            if (!egg) memset(e, 0, sizeof(*e));
            continue;
        }
        if (world->tick < e->landed + EGG_LIFE) continue;
        int x = lx_of(egg->x), y = ly_of(egg->y);
        if (e->hatch) add_agile(world, raid, s, x, y);
        else add_blast(s, x, y, 1, BLAST_EGG, world->tick);
        rc_npc_remove(world, e->uid);
        memset(e, 0, sizeof(*e));
    }
}

static int live_agile(RcWorld *world, KephriState *s) {
    int n = 0;
    for (int i = 0; i < MAX_AGILE; i++) {
        RcNpc *a = s->agile[i].uid ? rc_npc_resolve(world, s->agile[i].uid) : NULL;
        if (a && !a->is_dead) n++;
    }
    return n;
}

// Agile scarabs keep 5 or 6 from the raider, two tiles a tick, and shoot
// every 4.
static void tick_agile(RcWorld *world, ToaRaid *raid, KephriState *s) {
    (void)raid;
    const RcPlayer *p = &world->player;
    for (int i = 0; i < MAX_AGILE; i++) {
        RcNpc *a = s->agile[i].uid ? rc_npc_resolve(world, s->agile[i].uid) : NULL;
        if (!a || a->is_dead || p->is_dead) continue;
        int d = raid_player_distance(world, a);
        if (d <= 4) {
            int tx = lx_of(a->x) + 2 * sign(a->x - p->x), ty = ly_of(a->y) + 2 * sign(a->y - p->y);
            tx = tx < ARENA_X0 ? ARENA_X0 : tx > ARENA_X1 ? ARENA_X1 : tx;
            ty = ty < ARENA_Y0 ? ARENA_Y0 : ty > ARENA_Y1 ? ARENA_Y1 : ty;
            RcRouteTarget target = rc_route_target_point(wx(tx), wy(ty));
            rc_npc_route_request(world, a, &target, RC_NPC_ROUTE_SCRIPTED, true);
            rc_npc_movement_tick(world, a);
        } else if (d >= 7) {
            RcRouteTarget target = rc_route_target_rectangle(p->x, p->y, 1, 1, 5, 6, false, false);
            rc_npc_route_request(world, a, &target, RC_NPC_ROUTE_CHASE, false);
            rc_npc_movement_tick(world, a);
        }
        if (world->tick < s->agile[i].next_attack || d > 10) continue;
        RcNpcScriptedAttack atk = {.style = COMBAT_RANGED, .max_hit = AGILE_MAX,
                                   .delay = (50 + 5 * d) / 30, .protected_pct = 0,
                                   .key = "Ranged"};
        rc_combat_npc_scripted_attack(world, a, &atk);
        s->agile[i].next_attack = world->tick + AGILE_RATE;
    }
}

// ---------------------------------------------------------------------------
// The stun: swarms walk from the wall and heal her shield, bomber scarabs
// fall on the raider, and guardians come.

static RcNpc *spawn_guardian(RcWorld *world, ToaRaid *raid, int npc_id, int x, int y, int role) {
    RcNpc *g = toa_spawn(world, raid, TOA_KEPHRI, npc_id, wx(x), wy(y), role, true, false);
    if (!g) return NULL;
    // Their hitpoints scale; their defence and accuracy do not (overlords).
    RcNpcCombatOverride o;
    memset(&o, 0, sizeof(o));
    o.hitpoints = toa_hitpoints(raid, TOA_KEPHRI, GUARDIAN_HP);
    rc_npc_apply_combat_override(g, &o);
    if (npc_id != NPC_ARCANE) act(world, g, "Spawn", g->x, g->y);
    return g;
}

static int swarm_gap(int n) {
    return n < 4 ? 4 : n < 8 ? 3 : n < 12 ? 2 : 1;
}

static void spawn_swarm(RcWorld *world, ToaRaid *raid, KephriState *s) {
    s->swarm_point = (int8_t)((s->swarm_point + 1 + raid_rand(world, 2)) % 8);
    int x = g_swarm_points[s->swarm_point][0], y = g_swarm_points[s->swarm_point][1];
    for (int i = 0; i < MAX_SWARMS; i++) {
        if (s->swarms[i].uid && rc_npc_resolve(world, s->swarms[i].uid)) continue;
        RcNpc *sw = toa_spawn(world, raid, TOA_KEPHRI, NPC_SWARM, wx(x), wy(y), ROLE_SWARM,
                              true, false);
        if (sw) {
            act(world, sw, "Spawn", sw->x, sw->y);
            s->swarms[i] = (KSwarm){.uid = sw->uid, .rose = world->tick};
        }
        break;
    }
    s->next_swarm = world->tick + swarm_gap(s->swarms_out);
    s->swarms_out++;
}

static void tick_swarms(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    for (int i = 0; i < MAX_SWARMS; i++) {
        KSwarm *sw = &s->swarms[i];
        if (!sw->uid) continue;
        RcNpc *npc = rc_npc_resolve(world, sw->uid);
        if (!npc) {
            memset(sw, 0, sizeof(*sw));
            continue;
        }
        if (npc->is_dead) continue;
        RcTick age = world->tick - sw->rose;
        if (age >= SWARM_ABSORB) {
            // Absorbed: her shield gains about 11 % of the pool.
            act(world, npc, "Absorb", wx(MID_X), wy(MID_Y));
            s->heals += s->pool * SWARM_HEAL_PCT / 100;
            rc_npc_remove(world, sw->uid);
            memset(sw, 0, sizeof(*sw));
            continue;
        }
        if (age >= SWARM_WALK) {
            // A tile a tick at her, through raiders and adds.
            int dx = sign(MID_X - lx_of(npc->x)), dy = sign(MID_Y - ly_of(npc->y));
            int nx = lx_of(npc->x) + dx, ny = ly_of(npc->y) + dy;
            if (!under_her(nx, ny)) {
                npc->x = wx(nx);
                npc->y = wy(ny);
            }
        }
    }
    (void)raid; (void)k;
}

static void tick_bombers(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    if (!s->next_bomber || world->tick < s->next_bomber) return;
    s->next_bomber = world->tick + BOMBER_GAP;
    int x = player_lx(world), y = player_ly(world);
    rc_combat_record_encounter_action(world, k, false, wx(x), wy(y), COMBAT_MAGIC,
                                      BOMBER_FLIGHT, "Bomber");
    add_blast(s, x, y, toa_invocation(raid, TOA_INV_AERIAL_ASSAULT) ? 1 : 0, BLAST_BOMBER,
              world->tick + BOMBER_FLIGHT);
}

static void break_shield(RcWorld *world, ToaRaid *raid, ToaRoom *room, KephriState *s,
                         RcNpc *k);

static void begin_stun(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    s->phase = PHASE_STUN;
    set_form(world, raid, k, NPC_KEPHRI_STUNNED, false);
    act(world, k, "Stun", k->x, k->y);
    k->current_hp = 1;
    s->heals = 0;
    s->stun_end = world->tick + (s->breaks == 1 ? STUN_FIRST : STUN_SECOND);
    s->next_swarm = world->tick + SWARM_FIRST;
    s->swarms_out = 0;
    s->swarm_point = (int8_t)raid_rand(world, 8);
    s->next_bomber = world->tick + BOMBER_FIRST + raid_rand(world, 6);
    s->release_at = s->strike_at = 0;
    // Solo: the spitting scarab on the first, the soldier and the arcane on
    // the second.
    if (s->breaks == 1) {
        RcNpc *g = spawn_guardian(world, raid, NPC_SPITTING, 36, 37, ROLE_SPITTING);
        if (g) s->spitting = g->uid;
        s->spit_attack = world->tick + 5;
    } else {
        RcNpc *g = spawn_guardian(world, raid, NPC_SOLDIER, 36, 31, ROLE_SOLDIER);
        if (g) s->soldier = g->uid;
        s->soldier_attack = world->tick + 2;
        s->soldier_heal = world->tick + SOLDIER_HEAL_GAP;
        g = spawn_guardian(world, raid, NPC_ARCANE, g_arcane_posts[0][0], g_arcane_posts[0][1],
                           ROLE_ARCANE);
        if (g) s->arcane = g->uid;
        s->arcane_post = 0;
        s->arcane_rings = 0;
        s->arcane_ring = world->tick + ARCANE_FIRST_RING;
    }
}

static int pick_radials(RcWorld *world) {
    int r = raid_rand(world, 12);
    return r < 7 ? 5 : r < 10 ? 4 : 2;
}

static void wake(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    act(world, k, "Wake", k->x, k->y);
    set_form(world, raid, k, NPC_KEPHRI, false);
    int shield = 1 + s->heals;
    int cap = s->pool * SHIELD_CAP_PCT / 100;
    k->current_hp = shield > cap ? cap : shield;
    // Every swarm still walking fades.
    for (int i = 0; i < MAX_SWARMS; i++) {
        if (s->swarms[i].uid && rc_npc_resolve(world, s->swarms[i].uid))
            rc_npc_remove(world, s->swarms[i].uid);
        memset(&s->swarms[i], 0, sizeof(s->swarms[i]));
    }
    s->phase = PHASE_SHIELD;
    s->next_bomber = 0;
    s->next_cast = world->tick + WAKE_CAST;
    s->radials_left = (int8_t)pick_radials(world);
}

// ---------------------------------------------------------------------------
// Guardians.

static void tick_guardians(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    const RcPlayer *p = &world->player;
    RcNpc *spit = s->spitting ? rc_npc_resolve(world, s->spitting) : NULL;
    if (spit && !spit->is_dead && !p->is_dead && world->tick >= s->spit_attack) {
        s->spit_attack = world->tick + SPIT_RATE;
        int d = raid_player_distance(world, spit);
        if (d <= SPIT_RANGE) {
            RcNpcScriptedAttack a = {.style = COMBAT_RANGED, .max_hit = scaled(raid, SPIT_MAX),
                                     .delay = (45 + 5 * d < 55 ? 55 : 45 + 5 * d) / 30,
                                     .protected_pct = SPIT_PROTECTED_PCT, .key = "Ranged"};
            rc_combat_npc_scripted_attack(world, spit, &a);
        }
    }
    RcNpc *sol = s->soldier ? rc_npc_resolve(world, s->soldier) : NULL;
    if (sol && !sol->is_dead && !p->is_dead) {
        RcRouteTarget target = rc_route_target_rectangle(p->x, p->y, 1, 1, 1, 1, false, false);
        rc_npc_route_request(world, sol, &target, RC_NPC_ROUTE_CHASE, false);
        if (world->tick >= s->soldier_attack && raid_player_distance(world, sol) == 1) {
            RcNpcScriptedAttack a = {.style = COMBAT_MELEE_SLASH,
                                     .max_hit = scaled(raid, SOLDIER_MAX), .delay = 1,
                                     .protected_pct = 0, .key = "Melee"};
            rc_combat_npc_scripted_attack(world, sol, &a);
            s->soldier_attack = world->tick + SOLDIER_RATE;
        }
        if (world->tick >= s->soldier_heal && k) {
            s->soldier_heal = world->tick + SOLDIER_HEAL_GAP;
            act(world, sol, "Heal", wx(MID_X), wy(MID_Y));
            if (s->phase == PHASE_STUN) s->heals += SOLDIER_HEAL;
            else {
                int top = s->phase == PHASE_ENRAGED ? s->body : s->pool * SHIELD_CAP_PCT / 100;
                k->current_hp = k->current_hp + SOLDIER_HEAL > top ? top
                              : k->current_hp + SOLDIER_HEAL;
            }
        }
    }
    RcNpc *arc = s->arcane ? rc_npc_resolve(world, s->arcane) : NULL;
    if (arc && !arc->is_dead && !p->is_dead && world->tick >= s->arcane_ring) {
        s->arcane_ring = world->tick + ARCANE_RING_GAP;
        if (++s->arcane_rings >= ARCANE_RINGS) {
            // The full charge, through everything; then it moves on.
            act(world, arc, "Magic", p->x, p->y);
            magic_hit(world, raid, 1 + raid_rand(world, ARCANE_MAX));
            s->arcane_rings = 0;
            s->arcane_post = (uint8_t)((s->arcane_post + 1) % 4);
            arc->x = wx(g_arcane_posts[s->arcane_post][0]);
            arc->y = wy(g_arcane_posts[s->arcane_post][1]);
            s->arcane_ring = world->tick + ARCANE_FIRST_RING;
        }
    }
}

// ---------------------------------------------------------------------------
// Her cast clock.

static void cast(RcWorld *world, ToaRaid *raid, KephriState *s, RcNpc *k) {
    if (s->radials_left > 0) {
        s->radials_left--;
        act(world, k, "Radial", wx(MID_X), wy(MID_Y));
        s->release_at = world->tick + RADIAL_RELEASE;
        s->next_cast = world->tick + CAST_GAP;
        return;
    }
    // The special: dung and eggs by turns, dung while the kites are many.
    bool eggs = s->next_is_eggs && live_agile(world, s) <= KITE_LIMIT;
    s->radials_left = (int8_t)(s->phase == PHASE_ENRAGED ? 2 : 5);
    if (eggs) {
        throw_eggs(world, s, k);
        s->next_is_eggs = false;
        s->next_cast = world->tick + EGGS_NEXT;
    } else {
        // The mark 5 before the strike.
        s->strike_at = world->tick + DUNG_MARK;
        s->next_is_eggs = true;
        s->next_cast = s->strike_at + DUNG_NEXT;
    }
    (void)raid;
}

static void break_shield(RcWorld *world, ToaRaid *raid, ToaRoom *room, KephriState *s,
                         RcNpc *k) {
    (void)room;
    s->breaks++;
    rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                         RC_COMBAT_STATE_CANCELLED);
    if (s->breaks < 3) {
        begin_stun(world, raid, s, k);
        return;
    }
    // The third: no stun; her body, and a strike on everyone at once.
    s->phase = PHASE_ENRAGED;
    set_form(world, raid, k, NPC_KEPHRI_ENRAGED, true);
    k->spawn_hp = k->current_hp = s->body;
    act(world, k, "Special", wx(MID_X), wy(MID_Y));
    throw_raider(world, s);
    s->next_cast = world->tick + DUNG_NEXT;
    s->radials_left = 2;
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void kephri_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)world; (void)raid;
    memset(state_of(room), 0, sizeof(KephriState));
}

static void kephri_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    KephriState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    s->start = world->tick;
    s->pool = toa_hitpoints(raid, TOA_KEPHRI, 150);
    s->body = toa_hitpoints(raid, TOA_KEPHRI, 80);
    s->next_cast = world->tick + FIRST_CAST;
    s->radials_left = FIRST_RADIALS;
    RcNpc *k = toa_spawn(world, raid, TOA_KEPHRI, NPC_KEPHRI, wx(HOME_X), wy(HOME_Y),
                         ROLE_KEPHRI, true, true);
    if (k) {
        k->spawn_hp = k->current_hp = s->pool;
        raid_add_loc(world, LOC_BLOCKER, 10, 0, wx(HOME_X), wy(HOME_Y), 0, NULL);
    }
}

static void clear_adds(RcWorld *world, ToaRoom *room, KephriState *s) {
    for (int i = 0; i < room->npc_count; i++) {
        if (room->npcs[i].role == ROLE_KEPHRI) continue;
        if (rc_npc_resolve(world, room->npcs[i].uid)) rc_npc_remove(world, room->npcs[i].uid);
    }
    memset(s->swarms, 0, sizeof(s->swarms));
    memset(s->eggs, 0, sizeof(s->eggs));
    memset(s->agile, 0, sizeof(s->agile));
    memset(s->blasts, 0, sizeof(s->blasts));
    s->spitting = s->soldier = s->arcane = 0;
}

static void kephri_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    KephriState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    RcNpc *k = kephri(world, room);
    if (!k) return;
    if (s->phase == PHASE_DEAD) {
        if (world->tick < s->dead_at) return;
        // Her adds and dung go 3 after her death, and the room completes.
        clear_adds(world, room, s);
        for (int i = 0; i < s->dung_n; i++)
            raid_remove_loc(world, LOC_DUNG, wx(s->dung_x[i]), wy(s->dung_y[i]), 0);
        s->dung_n = 0;
        toa_complete_room(world, raid, TOA_KEPHRI);
        return;
    }
    land_blasts(world, raid, s);
    if (s->line_at && world->tick >= s->line_at) {
        s->line_at = 0;
        draw_line(s, player_lx(world), player_ly(world));
        s->land_at = world->tick + (DUNG_FIRST - DUNG_LINE);
    }
    if (s->land_at && world->tick >= s->land_at) {
        if (world->tick == s->land_at) {
            land_dung(world, raid, s, 0, 3);
        } else {
            land_dung(world, raid, s, 3, s->line_n);
            s->land_at = 0;
        }
    }
    if (s->eggs_land_at && world->tick >= s->eggs_land_at) land_eggs(world, raid, s);
    tick_eggs(world, raid, s);
    tick_agile(world, raid, s);
    tick_guardians(world, raid, s, k);

    if (s->phase == PHASE_STUN) {
        tick_swarms(world, raid, s, k);
        tick_bombers(world, raid, s, k);
        if (world->tick >= s->next_swarm && world->tick + 3 < s->stun_end)
            spawn_swarm(world, raid, s);
        if (world->tick >= s->stun_end) wake(world, raid, s, k);
        return;
    }
    if (s->release_at && world->tick >= s->release_at) release_fireball(world, raid, s, k);
    if (s->strike_at && world->tick >= s->strike_at) {
        s->strike_at = 0;
        dung_strike(world, s, k);
    }
    if (world->tick >= s->next_cast && !s->strike_at) cast(world, raid, s, k);
}

static void kephri_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                           const RcPendingHit *hit, int damage) {
    KephriState *s = state_of(room);
    if (role == ROLE_ARCANE && damage >= ARCANE_MOVE_HIT && !npc->is_dead
            && npc->current_hp > 0) {
        // A heavy hit moves it on.
        s->arcane_post = (uint8_t)((s->arcane_post + 1) % 4);
        npc->x = wx(g_arcane_posts[s->arcane_post][0]);
        npc->y = wy(g_arcane_posts[s->arcane_post][1]);
        s->arcane_rings = 0;
        s->arcane_ring = world->tick + ARCANE_FIRST_RING;
        return;
    }
    if (role != ROLE_KEPHRI || !hit) return;
    // A hit still flying when she was stunned or killed does nothing.
    if (s->phase == PHASE_STUN || s->phase == PHASE_DEAD) {
        if (npc->current_hp <= 0) npc->current_hp = 1;
        return;
    }
    if (s->phase == PHASE_SHIELD && npc->current_hp <= 0) {
        npc->current_hp = 1;
        break_shield(world, raid, room, s, npc);
    } else if (s->phase == PHASE_ENRAGED && npc->current_hp <= 0) {
        // Her death: the dead body stays; she is not removed.
        npc->current_hp = 1;
        set_form(world, raid, npc, NPC_KEPHRI_DEAD, false);
        act(world, npc, "Death", npc->x, npc->y);
        npc->player_untargetable = true;
        rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                             RC_COMBAT_STATE_CANCELLED);
        s->phase = PHASE_DEAD;
        s->dead_at = world->tick + 3;
        s->release_at = s->strike_at = s->line_at = s->land_at = s->eggs_land_at = 0;
        memset(s->blasts, 0, sizeof(s->blasts));
    }
}

static void kephri_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role) {
    (void)raid;
    KephriState *s = state_of(room);
    if (role == ROLE_EGG) {
        // A killed egg pops harmlessly and is gone the tick after.
        for (int i = 0; i < MAX_EGGS; i++)
            if (s->eggs[i].uid == npc->uid) memset(&s->eggs[i], 0, sizeof(s->eggs[i]));
        npc->death_timer = 1;
    } else if (role == ROLE_SWARM) {
        npc->death_timer = 2;
    } else if (role == ROLE_AGILE) {
        npc->death_timer = 3;
    } else if (role == ROLE_SPITTING || role == ROLE_SOLDIER || role == ROLE_ARCANE) {
        npc->death_timer = 4;
        if (npc->uid == s->spitting) s->spitting = 0;
        if (npc->uid == s->soldier) s->soldier = 0;
        if (npc->uid == s->arcane) s->arcane = 0;
    }
    (void)world;
}

const ToaRoomOps toa_kephri_ops = {
    .enter = kephri_enter,
    .start = kephri_start,
    .tick = kephri_tick,
    .npc_hit = kephri_npc_hit,
    .npc_died = kephri_npc_died,
};
