#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"

#include <string.h>

// Ba-Ba, the Path of Apmeken's boss: her pursuit and attack cycle, the rocks
// and rubble, the shockwave and stomp, the boulder throw and its shields,
// the two digs with their boulder volleys, her baboons and the sarcophagi,
// and Jungle Japes. Timings and tiles are read from RSProx recordings
// (rsprox-analysis/toa/baba.md, 41 kills); the recordings keep most damage
// as unrecorded constants, so those are estimates here, marked, and listed
// in rc-content/README.md 2.3. Tiles are square-local (59_84).

enum {
    NPC_BABA = 11778,
    NPC_BABA_COFFIN = 11779,      // after the second dig; she dies in it
    NPC_BABA_DIGGING = 11780,
    NPC_BABOON = 11781,
    NPC_BOULDER = 11782,
    NPC_BOULDER_WEAK = 11783,
    NPC_RUBBLE = 11784,
    NPC_RUBBLE_HALF = 11785,
    LOC_RUBBLE_BLOCKER = 42838,   // invisible_type8_blocking_size3
    LOC_COFFIN = 45752,
    LOC_COFFIN_OPEN = 45753,
    LOC_PEEL = 45755,
    HOME_X = 39, HOME_Y = 30,     // her 5x5's south-west tile
    FLOOR_X0 = 22, FLOOR_X1 = 42, FLOOR_Y0 = 25, FLOOR_Y1 = 39,
    MOVE_START = 6,               // she faces her target and moves on S + 6
    TURN_GAP = 6,
    LEAP_DELAY = 2,               // from the threshold crossing
    SCREAM_AFTER = 2,             // from the leap
    FIRST_VOLLEY = 4,             // from the leap
    VOLLEY_GAP = 6,               // Boulderdash (8 without)
    UP_AFTER = 46,                // Boulderdash (60 without)
    VOLLEYS = 7,
    BOULDER_DELAY = 2,            // from a volley to its boulders
    BOULDER_X = 37,               // where they come; a tile west a tick
    BOULDER_LIFE = 16,            // gone at x 22
    LANES = 5,                    // 3x3 boulders on lanes y 25, 28, 31, 34, 37
    SCREAM_X = 22,
    SCREAM_HOLD = 6,
    KNOCK_TILES = 6,              // RSProx 4292 (NR: 5 with Boulderdash)
    KNOCK_HOLD = 2,
    SUMMON_COUNT = 2,             // solo
    SWING_MAX = 24,               // wiki
    THROW_BASE = 22,              // estimate: whole 58-60 at Expert
    ROCK_BASE = 10,               // estimate
    SHOCK_BASE = 20,              // estimate; 10 % less a tile out (NR)
    BOULDER_HIT = 14,             // scaled (NR; unrecorded)
    BABOON_THROW = 8,             // estimate
    SKULL_BASE = 8,               // estimate (NR's box; no recorded hit)
    PEEL_SLIP = 10,               // scaled: 16 recorded at raid level 160
    PEEL_STUN = 5,                // NR
    RUBBLE_HP = 10,               // solo
    RUBBLE_SHIELD = 20,           // what rubble shielding a throw takes
    MAX_RUBBLE = 8, MAX_BOULDERS = 24, MAX_BABOONS = 8, MAX_PEELS = 16,
    MAX_SKULLS = 24,
};

enum { ROLE_BABA = 1, ROLE_RUBBLE, ROLE_BOULDER, ROLE_BABOON };

enum { TURN_SWING = 0, TURN_ROCKS, TURN_SHOCKWAVE, TURN_THROW };
// After her first swing her turns run: the rocks, the shockwave, a swing,
// the throw, a swing, and again.
static const uint8_t g_cycle[5] = {TURN_ROCKS, TURN_SHOCKWAVE, TURN_SWING,
                                   TURN_THROW, TURN_SWING};
// The eight sarcophagi: the south row (y 24) faces north, the north row south.
static const int8_t g_coffins[8][2] = {{27, 24}, {32, 24}, {37, 24}, {42, 24},
                                       {27, 40}, {32, 40}, {37, 40}, {42, 40}};

typedef struct {
    RcNpcId uid;
    int8_t x, y;              // south-west tile of the 3x3
} BabaRubble;

typedef struct {
    RcNpcId uid;
    RcTick gone;
    bool struck;              // it has knocked the raider down
} BabaBoulder;

typedef struct {
    RcNpcId uid;
    RcTick next_throw;
    uint8_t throws;
} BabaBaboon;

typedef struct {
    bool live;
    int8_t x, y;
    uint8_t rotation;
    RcTick stepped_at;
} BabaPeel;

typedef struct {
    RcTick land;
    int8_t x, y;
} BabaSkull;

typedef struct {
    RcTick start;
    RcTick next_turn;
    int8_t turn_index;        // -1 before her first swing
    uint8_t under;            // ticks the raider has stood under her
    // The digs.
    uint8_t digs;
    bool digging;
    RcTick leap_at, scream_at, up_at, next_volley, boulders_at;
    uint8_t volleys;
    int8_t weak_lane;
    // Landings on the way.
    RcTick rocks_land;
    int8_t rock_x, rock_y;
    int8_t rubble_x[2], rubble_y[2];
    RcTick shock_land;
    int8_t shock_x, shock_y;
    bool shock_large;
    RcTick throw_land;
    RcTick knock_hit;          // a boulder's hit, the tick after its knock
    RcTick slip_at;            // a peel's slip
    // Her baboons and the sarcophagi.
    bool summoning;
    RcTick next_summon;
    bool goer_chosen;          // this summon's goer is out (not replaced)
    RcNpcId goer;
    int8_t goer_coffin;
    RcTick next_whack;
    uint8_t whacks[8];
    RcTick opens_at[8];        // 2 after the third whack
    RcTick fire_at[8];         // an open coffin's next volley (0 = closed)
    RcTick dead_at;
    BabaRubble rubble[MAX_RUBBLE];
    BabaBoulder boulders[MAX_BOULDERS];
    BabaBaboon baboons[MAX_BABOONS];
    BabaPeel peels[MAX_PEELS];
    BabaSkull skulls[MAX_SKULLS];
} BabaState;
TOA_STATE_FITS(BabaState);

static BabaState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(BabaState, room); }
static int wx(int lx) { return toa_room_x(TOA_BABA, lx); }
static int wy(int ly) { return toa_room_y(TOA_BABA, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_BABA, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_BABA, 0); }
static int px_local(const RcWorld *world) { return lx_of(world->player.x); }
static int py_local(const RcWorld *world) { return ly_of(world->player.y); }

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_BABA) / 1000;
}

static int npc_form(const RcWorld *world, const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(world, npc);
    return def ? def->id : -1;
}

static void set_form(RcWorld *world, ToaRaid *raid, RcNpc *npc, int npc_id,
                     bool rescale) {
    int idx = rc_npc_def_find(npc_id);
    if (!npc || idx < 0) return;
    rc_npc_set_form(npc, idx);
    if (rescale) toa_rescale_form(world, raid, TOA_BABA, npc);
}

static void act(RcWorld *world, RcNpc *npc, const char *key, int x, int y) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, x, y, COMBAT_NONE, 0, key);
}

static bool inside(int x, int y, int size, int px, int py) {
    return px >= x && px < x + size && py >= y && py < y + size;
}

// On a side of a square footprint (not a corner).
static bool beside(int x, int y, int size, int px, int py) {
    bool col = px >= x && px < x + size;
    bool row = py >= y && py < y + size;
    return (col && (py == y - 1 || py == y + size))
        || (row && (px == x - 1 || px == x + size));
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------------------------------------------------------------------------
// Rubble: a 3x3 on its own blocker, 10 hitpoints solo.

static RcNpc *add_rubble(RcWorld *world, ToaRaid *raid, BabaState *s, int x, int y) {
    for (int i = 0; i < MAX_RUBBLE; i++) {
        if (s->rubble[i].uid) continue;
        RcNpc *r = toa_spawn(world, raid, TOA_BABA, NPC_RUBBLE, wx(x), wy(y), ROLE_RUBBLE,
                             true, false);
        if (!r) return NULL;
        RcNpcCombatOverride o;
        memset(&o, 0, sizeof(o));
        o.hitpoints = RUBBLE_HP;
        rc_npc_apply_combat_override(r, &o);
        r->player_untargetable = true;
        raid_add_loc(world, LOC_RUBBLE_BLOCKER, 10, 0, wx(x), wy(y), 0, NULL);
        s->rubble[i] = (BabaRubble){.uid = r->uid, .x = (int8_t)x, .y = (int8_t)y};
        return r;
    }
    return NULL;
}

static void remove_rubble(RcWorld *world, BabaRubble *r) {
    if (rc_npc_resolve(world, r->uid)) rc_npc_remove(world, r->uid);
    raid_remove_loc(world, LOC_RUBBLE_BLOCKER, wx(r->x), wy(r->y), 0);
    memset(r, 0, sizeof(*r));
}

static void hurt_rubble(RcWorld *world, ToaRaid *raid, BabaRubble *r, int damage) {
    RcNpc *npc = rc_npc_resolve(world, r->uid);
    if (!npc || npc->current_hp <= damage) {
        remove_rubble(world, r);
        return;
    }
    npc->current_hp -= damage;
    if (npc->current_hp * 2 <= npc->spawn_hp) set_form(world, raid, npc, NPC_RUBBLE_HALF, false);
}

static void clear_rubble(RcWorld *world, BabaState *s) {
    for (int i = 0; i < MAX_RUBBLE; i++)
        if (s->rubble[i].uid) remove_rubble(world, &s->rubble[i]);
}

// ---------------------------------------------------------------------------
// Her turns.

// Her swing, from a side of her 5x5; Protect from Melee blocks it whole.
static void swing(RcWorld *world, ToaRaid *raid, RcNpc *baba) {
    RcNpcScriptedAttack a = {.style = COMBAT_MELEE_CRUSH,
                             .max_hit = scaled(raid, SWING_MAX), .delay = 1,
                             .protected_pct = 0, .key = "Melee"};
    rc_combat_npc_scripted_attack(world, baba, &a);
}

static bool rubble_fits(const RcWorld *world, const BabaState *s, const RcNpc *baba, int x,
                        int y, int skip) {
    if (x < FLOOR_X0 || x + 2 > FLOOR_X1 || y < FLOOR_Y0 || y + 2 > FLOOR_Y1) return false;
    if (raid_chebyshev(x, y, 3, lx_of(baba->x), ly_of(baba->y), 5) <= 1) return false;
    for (int i = 0; i < MAX_RUBBLE; i++)
        if (s->rubble[i].uid && raid_chebyshev(x, y, 3, s->rubble[i].x, s->rubble[i].y, 3) == 0)
            return false;
    for (int i = 0; i < skip; i++)
        if (s->rubble_x[i] >= 0 && raid_chebyshev(x, y, 3, s->rubble_x[i], s->rubble_y[i], 3) == 0)
            return false;
    // Not on a baboon.
    for (int i = 0; i < MAX_BABOONS; i++) {
        const RcNpc *ba = s->baboons[i].uid
            ? rc_npc_resolve_const(world, s->baboons[i].uid) : NULL;
        if (ba && inside(x, y, 3, lx_of(ba->x), ly_of(ba->y))) return false;
    }
    for (int dx = 0; dx < 3; dx++)
        for (int dy = 0; dy < 3; dy++)
            if (!raid_tile_walkable(world, wx(x + dx), wy(y + dy), 0)) return false;
    return true;
}

// The rocks: on the raider's tile, and on two more where rubble lands, 6
// later (4 from Apmeken path level 2).
static void rocks(RcWorld *world, ToaRaid *raid, BabaState *s, RcNpc *baba) {
    act(world, baba, "Rocks", world->player.x, world->player.y);
    s->rock_x = (int8_t)px_local(world);
    s->rock_y = (int8_t)py_local(world);
    int speed = toa_path_level(raid, TOA_BABA) >= 2 ? 1 : 0;
    s->rocks_land = world->tick + 6 - 2 * speed;
    for (int i = 0; i < 2; i++) {
        s->rubble_x[i] = s->rubble_y[i] = -1;
        for (int tries = 0; tries < 40; tries++) {
            int x = FLOOR_X0 + raid_rand(world, FLOOR_X1 - FLOOR_X0 - 1);
            int y = FLOOR_Y0 + raid_rand(world, FLOOR_Y1 - FLOOR_Y0 - 1);
            if (rubble_fits(world, s, baba, x, y, i)) {
                s->rubble_x[i] = (int8_t)x;
                s->rubble_y[i] = (int8_t)y;
                break;
            }
        }
    }
}

// A raider under landing rubble is moved a tile out of it, unhurt.
static void push_out(RcWorld *world, int x, int y) {
    int px = px_local(world), py = py_local(world);
    int dx = px - (x + 1), dy = py - (y + 1);
    if (!dx && !dy) dx = 1;
    int tx = dx > 0 ? x + 3 : dx < 0 ? x - 1 : px;
    int ty = dy > 0 ? y + 3 : dy < 0 ? y - 1 : py;
    raid_message(world, "You are knocked back from the rubble.");
    rc_world_relocate_player(world, wx(tx), wy(ty), 0);
}

static void land_rocks(RcWorld *world, ToaRaid *raid, BabaState *s) {
    s->rocks_land = 0;
    if (px_local(world) == s->rock_x && py_local(world) == s->rock_y)
        toa_hit_player(world, raid, scaled(raid, ROCK_BASE));
    for (int i = 0; i < 2; i++) {
        int x = s->rubble_x[i], y = s->rubble_y[i];
        if (x < 0) continue;
        if (inside(x, y, 3, px_local(world), py_local(world))) push_out(world, x, y);
        add_rubble(world, raid, s, x, y);
    }
}

// The shockwave on a tile: the 3x3 and the four tiles 2 out; the stomp's
// the 5x5 and the four tiles 3 out. Its hit falls 10 % a tile out (NR).
static void land_shockwave(RcWorld *world, ToaRaid *raid, BabaState *s, RcNpc *baba) {
    s->shock_land = 0;
    act(world, baba, "Slam", wx(s->shock_x), wy(s->shock_y));
    int r = s->shock_large ? 2 : 1;
    int dx = px_local(world) - s->shock_x, dy = py_local(world) - s->shock_y;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    bool in_square = adx <= r && ady <= r;
    bool on_arm = (adx == r + 1 && ady == 0) || (adx == 0 && ady == r + 1);
    if (!in_square && !on_arm) return;
    int dist = adx > ady ? adx : ady;
    toa_hit_player(world, raid, scaled(raid, SHOCK_BASE) * (10 - dist) / 10);
}

// The throw lands 7 later (6 in her last form) wherever the raider stands.
static void throw_boulder(RcWorld *world, BabaState *s, RcNpc *baba) {
    int delay = npc_form(world, baba) == NPC_BABA_COFFIN ? 6 : 7;
    raid_message(world, "<col=ff289d>Ba-Ba throws a large boulder at you.</col>");
    rc_combat_record_encounter_action(world, baba, true, world->player.x, world->player.y,
                                      COMBAT_RANGED, delay, "Throw");
    s->throw_land = world->tick + delay;
}

// Whole in the open; beside rubble an eighth (the rubble takes 20); beside
// a closed sarcophagus or a baboon half.
static void land_throw(RcWorld *world, ToaRaid *raid, BabaState *s) {
    s->throw_land = 0;
    int px = px_local(world), py = py_local(world);
    int damage = scaled(raid, THROW_BASE);
    for (int i = 0; i < MAX_RUBBLE; i++) {
        BabaRubble *r = &s->rubble[i];
        if (!r->uid || !beside(r->x, r->y, 3, px, py)) continue;
        hurt_rubble(world, raid, r, RUBBLE_SHIELD);
        toa_hit_player(world, raid, damage / 8);
        return;
    }
    bool half = false;
    for (int c = 0; c < 8 && !half; c++)
        half = !s->fire_at[c] && !s->opens_at[c]
            && beside(g_coffins[c][0], g_coffins[c][1], 1, px, py);
    for (int i = 0; i < MAX_BABOONS && !half; i++) {
        RcNpc *ba = s->baboons[i].uid ? rc_npc_resolve(world, s->baboons[i].uid) : NULL;
        half = ba && !ba->is_dead && beside(lx_of(ba->x), ly_of(ba->y), 1, px, py);
    }
    toa_hit_player(world, raid, half ? damage / 2 : damage);
}

// ---------------------------------------------------------------------------
// The digs: at 66 % and 33 % she leaps home, screams the raider back west
// and sends seven volleys of five boulders down the lanes, one of them weak.

static void begin_dig(RcWorld *world, BabaState *s) {
    s->digs++;
    s->leap_at = world->tick + LEAP_DELAY;
    // The rubble breaks on the crossing, and what was to land with the
    // rocks does not.
    clear_rubble(world, s);
    s->rubble_x[0] = s->rubble_x[1] = -1;
}

static void leap(RcWorld *world, BabaState *s, RcNpc *baba) {
    s->leap_at = 0;
    act(world, baba, "Leap", wx(HOME_X + 2), wy(HOME_Y + 2));
    rc_npc_route_clear(baba, RC_MOVEMENT_ARRIVED);
    baba->x = wx(HOME_X);
    baba->y = wy(HOME_Y);
    s->digging = true;
    s->scream_at = world->tick + SCREAM_AFTER;
    s->next_volley = world->tick + FIRST_VOLLEY;
    s->up_at = world->tick + UP_AFTER;
    s->volleys = 0;
    s->boulders_at = 0;
}

static void scream(RcWorld *world, ToaRaid *raid, BabaState *s, RcNpc *baba) {
    s->scream_at = 0;
    set_form(world, raid, baba, NPC_BABA_DIGGING, false);
    raid_message(world, "Ba-Ba screams and knocks you back!");
    int row = clamp(py_local(world), FLOOR_Y0, FLOOR_Y1);
    rc_world_relocate_player(world, wx(SCREAM_X), wy(row), 0);
    rc_world_delay_player(world, SCREAM_HOLD);
}

static void volley(RcWorld *world, BabaState *s, RcNpc *baba) {
    act(world, baba, "Volley", wx(BOULDER_X), wy(HOME_Y + 2));
    // The weak boulder's lane: one of the middle three first, then at most
    // two lanes from the last.
    if (s->volleys == 0) s->weak_lane = (int8_t)(1 + raid_rand(world, 3));
    else s->weak_lane = (int8_t)clamp(s->weak_lane - 2 + raid_rand(world, 5), 0, LANES - 1);
    s->volleys++;
    s->next_volley = world->tick + VOLLEY_GAP;
    s->boulders_at = world->tick + BOULDER_DELAY;
}

static void add_boulders(RcWorld *world, ToaRaid *raid, BabaState *s) {
    s->boulders_at = 0;
    int level = toa_path_level(raid, TOA_BABA);
    int weak_hp = level >= 4 ? 31 : level >= 2 ? 27 : 25;
    for (int lane = 0; lane < LANES; lane++) {
        int slot = -1;
        for (int b = 0; b < MAX_BOULDERS && slot < 0; b++)
            if (!s->boulders[b].uid) slot = b;
        if (slot < 0) return;
        bool weak = lane == s->weak_lane;
        RcNpc *boulder = toa_spawn(world, raid, TOA_BABA, weak ? NPC_BOULDER_WEAK : NPC_BOULDER,
                                   wx(BOULDER_X), wy(FLOOR_Y0 + 3 * lane), ROLE_BOULDER,
                                   true, false);
        if (!boulder) continue;
        if (weak) {
            RcNpcCombatOverride o;
            memset(&o, 0, sizeof(o));
            o.hitpoints = weak_hp;
            rc_npc_apply_combat_override(boulder, &o);
            // Ranged attacks on it always hit their max (wiki).
            boulder->force_player_max_hit = true;
        } else {
            boulder->player_untargetable = true;
        }
        s->boulders[slot] = (BabaBoulder){.uid = boulder->uid,
                                          .gone = world->tick + BOULDER_LIFE};
    }
}

static void baboon_died(RcWorld *world, ToaRaid *raid, BabaState *s, BabaBaboon *bb,
                        RcNpc *ba);

// Each boulder rolls a tile west a tick. Reaching the raider (its front two
// columns) it knocks them 6 tiles west, holds them and hits them the tick
// after; it kills the baboons and breaks the rubble in its way.
static void roll_boulders(RcWorld *world, ToaRaid *raid, BabaState *s) {
    for (int b = 0; b < MAX_BOULDERS; b++) {
        BabaBoulder *bd = &s->boulders[b];
        if (!bd->uid) continue;
        RcNpc *boulder = rc_npc_resolve(world, bd->uid);
        if (!boulder || boulder->is_dead || world->tick >= bd->gone) {
            if (boulder && !boulder->is_dead) rc_npc_remove(world, bd->uid);
            memset(bd, 0, sizeof(*bd));
            continue;
        }
        if (lx_of(boulder->x) > SCREAM_X) boulder->x--;
        int bx = lx_of(boulder->x), by = ly_of(boulder->y);
        int px = px_local(world), py = py_local(world);
        bool hits = !world->player.is_dead && px >= bx && px <= bx + 1 && py >= by
            && py <= by + 2;
        if (hits && !bd->struck) {
            bd->struck = true;
            int tx = px - KNOCK_TILES < SCREAM_X ? SCREAM_X : px - KNOCK_TILES;
            if (px > SCREAM_X) rc_world_relocate_player(world, wx(tx), wy(py), 0);
            rc_world_delay_player(world, KNOCK_HOLD);
            s->knock_hit = world->tick + 1;
        }
        for (int i = 0; i < MAX_BABOONS; i++) {
            BabaBaboon *bb = &s->baboons[i];
            RcNpc *ba = bb->uid ? rc_npc_resolve(world, bb->uid) : NULL;
            if (!ba || ba->is_dead) continue;
            int ax = lx_of(ba->x), ay = ly_of(ba->y);
            if (ax >= bx && ax <= bx + 1 && ay >= by && ay <= by + 2) {
                ba->current_hp = 0;
                ba->is_dead = true;
                ba->death_timer = 2;
                baboon_died(world, raid, s, bb, ba);
            }
        }
        for (int i = 0; i < MAX_RUBBLE; i++) {
            BabaRubble *r = &s->rubble[i];
            if (r->uid && raid_chebyshev(bx, by, 3, r->x, r->y, 3) == 0)
                remove_rubble(world, r);
        }
    }
}

static void end_dig(RcWorld *world, ToaRaid *raid, BabaState *s, RcNpc *baba) {
    s->digging = false;
    s->leap_at = s->scream_at = s->up_at = s->next_volley = s->boulders_at = 0;
    set_form(world, raid, baba, s->digs >= 2 ? NPC_BABA_COFFIN : NPC_BABA, s->digs >= 2);
    act(world, baba, "Up", baba->x, baba->y);
    s->next_turn = world->tick + TURN_GAP;
}

// ---------------------------------------------------------------------------
// Her baboons and the sarcophagi.

static void summon(RcWorld *world, ToaRaid *raid, BabaState *s, RcNpc *baba) {
    int bx = lx_of(baba->x), by = ly_of(baba->y);
    for (int n = 0; n < SUMMON_COUNT; n++) {
        int slot = -1;
        for (int i = 0; i < MAX_BABOONS && slot < 0; i++)
            if (!s->baboons[i].uid) slot = i;
        if (slot < 0) break;
        // Beside her west side, then her south or north one.
        int x = bx - 1, y = by + raid_rand(world, 5);
        if (n == 1) {
            x = bx + raid_rand(world, 5);
            y = raid_rand(world, 2) ? by - 1 : by + 5;
        }
        x = clamp(x, FLOOR_X0, FLOOR_X1);
        y = clamp(y, FLOOR_Y0, FLOOR_Y1);
        RcNpc *ba = toa_spawn(world, raid, TOA_BABA, NPC_BABOON, wx(x), wy(y), ROLE_BABOON,
                              true, false);
        if (!ba) continue;
        // Players always hit them for their max (wiki).
        ba->force_player_max_hit = true;
        act(world, ba, "Spawn", ba->x, ba->y);
        s->baboons[slot] = (BabaBaboon){.uid = ba->uid,
                                        .next_throw = world->tick + 4 + raid_rand(world, 2)};
    }
    s->goer_chosen = false;
}

static int nearest_closed_coffin(const BabaState *s, int x, int y, int *out_d) {
    int best = -1, best_d = 1 << 30;
    for (int c = 0; c < 8; c++) {
        if (s->fire_at[c] || s->opens_at[c]) continue;
        int dx = g_coffins[c][0] - x, dy = g_coffins[c][1] - y;
        int d = dx * dx + dy * dy;
        if (d < best_d) {
            best_d = d;
            best = c;
        }
    }
    if (out_d) *out_d = best_d;
    return best;
}

// After three throws the summon's baboon nearest a closed sarcophagus goes
// for it; it is not replaced when it dies.
static void choose_goer(RcWorld *world, BabaState *s) {
    int best = -1, best_d = 1 << 30, coffin = -1;
    for (int i = 0; i < MAX_BABOONS; i++) {
        RcNpc *ba = s->baboons[i].uid ? rc_npc_resolve(world, s->baboons[i].uid) : NULL;
        if (!ba || ba->is_dead) continue;
        int d, c = nearest_closed_coffin(s, lx_of(ba->x), ly_of(ba->y), &d);
        if (c >= 0 && d < best_d) {
            best_d = d;
            best = i;
            coffin = c;
        }
    }
    s->goer_chosen = true;
    if (best < 0) return;
    s->goer = s->baboons[best].uid;
    s->goer_coffin = (int8_t)coffin;
    s->next_whack = 0;
}

static void baboon_died(RcWorld *world, ToaRaid *raid, BabaState *s, BabaBaboon *bb,
                        RcNpc *ba) {
    if (bb->uid == s->goer) s->goer = 0;
    // Jungle Japes: two peels, on its tile and the one north.
    if (toa_invocation(raid, TOA_INV_JUNGLE_JAPES)) {
        int rotation = raid_rand(world, 4);
        for (int k = 0; k < 2; k++) {
            int x = lx_of(ba->x), y = ly_of(ba->y) + k;
            bool taken = false;
            for (int p = 0; p < MAX_PEELS; p++)
                taken |= s->peels[p].live && s->peels[p].x == x && s->peels[p].y == y;
            for (int p = 0; p < MAX_PEELS && !taken; p++) {
                if (s->peels[p].live) continue;
                if (raid_add_loc(world, LOC_PEEL, 22, rotation, wx(x), wy(y), 0, NULL))
                    s->peels[p] = (BabaPeel){.live = true, .x = (int8_t)x, .y = (int8_t)y,
                                             .rotation = (uint8_t)rotation};
                break;
            }
        }
    }
    memset(bb, 0, sizeof(*bb));
}

static void tick_baboons(RcWorld *world, ToaRaid *raid, BabaState *s) {
    for (int i = 0; i < MAX_BABOONS; i++) {
        BabaBaboon *bb = &s->baboons[i];
        if (!bb->uid) continue;
        RcNpc *ba = rc_npc_resolve(world, bb->uid);
        if (!ba) {
            if (bb->uid == s->goer) s->goer = 0;
            memset(bb, 0, sizeof(*bb));
            continue;
        }
        if (ba->is_dead) continue;
        if (bb->uid == s->goer) {
            int c = s->goer_coffin;
            int cx = g_coffins[c][0], cy = g_coffins[c][1];
            int ty = cy < 32 ? cy + 1 : cy - 1;
            if (lx_of(ba->x) != cx || ly_of(ba->y) != ty) {
                RcRouteTarget target = rc_route_target_point(wx(cx), wy(ty));
                rc_npc_route_request(world, ba, &target, RC_NPC_ROUTE_SCRIPTED, true);
            } else if (world->tick >= s->next_whack) {
                act(world, ba, "Melee", wx(cx), wy(cy));
                s->next_whack = world->tick + 4;
                if (++s->whacks[c] >= 3) {
                    s->opens_at[c] = world->tick + 2;
                    // On to the next closed one.
                    int next = nearest_closed_coffin(s, cx, ty, NULL);
                    if (next >= 0) s->goer_coffin = (int8_t)next;
                    else s->goer = 0;
                }
            }
            continue;
        }
        if (world->tick >= bb->next_throw && !world->player.is_dead) {
            RcNpcScriptedAttack a = {.style = COMBAT_RANGED,
                                     .max_hit = scaled(raid, BABOON_THROW), .delay = 3,
                                     .protected_pct = 0, .key = "Ranged"};
            rc_combat_npc_scripted_attack(world, ba, &a);
            bb->next_throw = world->tick + 3;
            if (++bb->throws >= 3 && !s->goer_chosen) choose_goer(world, s);
        }
    }
}

// An open sarcophagus fires 2-3 skulls every 3 at the floor in front of it,
// from 5 after it opens; each lands 3 later.
static void tick_coffins(RcWorld *world, ToaRaid *raid, BabaState *s) {
    for (int c = 0; c < 8; c++) {
        int cx = g_coffins[c][0], cy = g_coffins[c][1];
        if (s->opens_at[c] && world->tick >= s->opens_at[c]) {
            s->opens_at[c] = 0;
            raid_replace_loc(world, LOC_COFFIN, wx(cx), wy(cy), 0, LOC_COFFIN_OPEN);
            s->fire_at[c] = world->tick + 5;
        }
        if (!s->fire_at[c] || world->tick < s->fire_at[c]) continue;
        s->fire_at[c] = world->tick + 3;
        int n = 2 + raid_rand(world, 2);
        int ahead = cy < 32 ? 1 : -1;
        for (int k = 0; k < n; k++) {
            for (int i = 0; i < MAX_SKULLS; i++) {
                if (s->skulls[i].land) continue;
                s->skulls[i] = (BabaSkull){.land = world->tick + 3,
                    .x = (int8_t)(cx - 2 + raid_rand(world, 5)),
                    .y = (int8_t)(cy + ahead * (1 + raid_rand(world, 4)))};
                break;
            }
        }
    }
    for (int i = 0; i < MAX_SKULLS; i++) {
        BabaSkull *sk = &s->skulls[i];
        if (!sk->land || world->tick < sk->land) continue;
        if (px_local(world) == sk->x && py_local(world) == sk->y)
            toa_hit_player(world, raid, scaled(raid, SKULL_BASE));
        sk->land = 0;
    }
}

// Jungle Japes: a peel stepped on at T goes at T + 1, and on T + 2 the
// raider slips: hit 10 scaled and stunned (NR's 5 ticks).
static void tick_peels(RcWorld *world, ToaRaid *raid, BabaState *s) {
    int px = px_local(world), py = py_local(world);
    for (int i = 0; i < MAX_PEELS; i++) {
        BabaPeel *peel = &s->peels[i];
        if (!peel->live) continue;
        if (peel->stepped_at && world->tick > peel->stepped_at) {
            raid_remove_loc(world, LOC_PEEL, wx(peel->x), wy(peel->y), 0);
            memset(peel, 0, sizeof(*peel));
            continue;
        }
        if (!peel->stepped_at && !s->slip_at && !world->player.is_dead && px == peel->x
                && py == peel->y) {
            peel->stepped_at = world->tick;
            s->slip_at = world->tick + 2;
        }
    }
    if (s->slip_at && world->tick >= s->slip_at) {
        s->slip_at = 0;
        raid_message(world, "You slip and fall on a banana skin!");
        toa_hit_player(world, raid, scaled(raid, PEEL_SLIP));
        rc_world_delay_player(world, PEEL_STUN);
    }
}

static void clear_leftovers(RcWorld *world, BabaState *s) {
    clear_rubble(world, s);
    for (int b = 0; b < MAX_BOULDERS; b++) {
        if (s->boulders[b].uid && rc_npc_resolve(world, s->boulders[b].uid))
            rc_npc_remove(world, s->boulders[b].uid);
        memset(&s->boulders[b], 0, sizeof(s->boulders[b]));
    }
    for (int i = 0; i < MAX_BABOONS; i++) {
        if (s->baboons[i].uid && rc_npc_resolve(world, s->baboons[i].uid))
            rc_npc_remove(world, s->baboons[i].uid);
        memset(&s->baboons[i], 0, sizeof(s->baboons[i]));
    }
    for (int c = 0; c < 8; c++) {
        if (s->fire_at[c])
            raid_replace_loc(world, LOC_COFFIN_OPEN, wx(g_coffins[c][0]),
                             wy(g_coffins[c][1]), 0, LOC_COFFIN);
        s->fire_at[c] = s->opens_at[c] = 0;
        s->whacks[c] = 0;
    }
    for (int i = 0; i < MAX_PEELS; i++) {
        if (s->peels[i].live)
            raid_remove_loc(world, LOC_PEEL, wx(s->peels[i].x), wy(s->peels[i].y), 0);
        memset(&s->peels[i], 0, sizeof(s->peels[i]));
    }
    memset(s->skulls, 0, sizeof(s->skulls));
    s->goer = 0;
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void baba_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)world; (void)raid;
    memset(state_of(room), 0, sizeof(BabaState));
}

static void baba_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    BabaState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    s->start = world->tick;
    s->turn_index = -1;
    s->next_turn = world->tick + MOVE_START;
    s->rubble_x[0] = s->rubble_x[1] = -1;
    RcNpc *baba = toa_spawn(world, raid, TOA_BABA, NPC_BABA, wx(HOME_X), wy(HOME_Y),
                            ROLE_BABA, true, true);
    if (baba) act(world, baba, "Spawn", baba->x, baba->y);
}

// Her chase: two tiles a tick after the raider, to a side of her 5x5. The
// movement phase took this tick's first step; the second is taken here.
static void chase(RcWorld *world, RcNpc *baba) {
    const RcPlayer *p = &world->player;
    RcRouteTarget target = rc_route_target_rectangle(p->x, p->y, 1, 1, 1, 1, false, false);
    rc_npc_route_request(world, baba, &target, RC_NPC_ROUTE_CHASE, false);
    if (raid_player_distance(world, baba) > 2) rc_npc_movement_tick(world, baba);
}

static void baba_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    BabaState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    if (s->dead_at) {
        if (world->tick >= s->dead_at) {
            s->dead_at = 0;
            RcNpc *baba = toa_room_npc(world, room, ROLE_BABA);
            if (baba) rc_npc_remove(world, baba->uid);
            clear_leftovers(world, s);
            toa_complete_room(world, raid, TOA_BABA);
        }
        return;
    }
    RcNpc *baba = toa_room_npc(world, room, ROLE_BABA);
    if (!baba || baba->is_dead) return;

    if (s->knock_hit && world->tick >= s->knock_hit) {
        s->knock_hit = 0;
        toa_hit_player(world, raid, scaled(raid, BOULDER_HIT));
    }
    if (s->rocks_land && world->tick >= s->rocks_land) land_rocks(world, raid, s);
    if (s->shock_land && world->tick >= s->shock_land) land_shockwave(world, raid, s, baba);
    if (s->throw_land && world->tick >= s->throw_land) land_throw(world, raid, s);
    roll_boulders(world, raid, s);
    tick_baboons(world, raid, s);
    tick_coffins(world, raid, s);
    tick_peels(world, raid, s);

    // Her baboons from 75 % (NR), every ~200.
    if (!s->summoning && baba->current_hp * 4 <= baba->spawn_hp * 3) {
        s->summoning = true;
        s->next_summon = world->tick;
    }
    if (s->summoning && world->tick >= s->next_summon) {
        summon(world, raid, s, baba);
        s->next_summon = world->tick + 197 + raid_rand(world, 54);
    }

    // The digs, at 66 % and 33 % of her pool.
    if (s->digging) {
        if (s->scream_at && world->tick >= s->scream_at) scream(world, raid, s, baba);
        if (s->boulders_at && world->tick >= s->boulders_at) add_boulders(world, raid, s);
        if (s->volleys < VOLLEYS && world->tick >= s->next_volley) volley(world, s, baba);
        if (world->tick >= s->up_at) end_dig(world, raid, s, baba);
        return;
    }
    if (s->leap_at) {
        if (world->tick >= s->leap_at) leap(world, s, baba);
        return;
    }
    if (s->digs < 2) {
        int threshold = s->digs == 0 ? 66 : 33;
        if (baba->current_hp * 100 <= baba->spawn_hp * threshold) {
            begin_dig(world, s);
            return;
        }
    }

    if (world->tick < s->start + MOVE_START || world->player.is_dead) return;
    chase(world, baba);
    int bx = lx_of(baba->x), by = ly_of(baba->y);
    int px = px_local(world), py = py_local(world);
    // The stomp: a raider under her 2 ticks brings a shockwave on her
    // middle, the larger one, 2 later.
    s->under = inside(bx, by, 5, px, py) ? (uint8_t)(s->under + 1) : 0;
    if (s->under >= 2 && !s->shock_land) {
        s->under = 0;
        s->shock_x = (int8_t)(bx + 2);
        s->shock_y = (int8_t)(by + 2);
        s->shock_large = true;
        s->shock_land = world->tick + 2;
    }
    if (world->tick < s->next_turn) return;
    int turn = s->turn_index < 0 ? TURN_SWING : g_cycle[s->turn_index];
    // A swing and the shockwave need the raider beside her.
    bool near = beside(bx, by, 5, px, py);
    if ((turn == TURN_SWING || turn == TURN_SHOCKWAVE) && !near) return;
    s->next_turn = world->tick + TURN_GAP;
    s->turn_index = (int8_t)((s->turn_index + 1) % 5);
    switch (turn) {
    case TURN_SWING: swing(world, raid, baba); break;
    case TURN_ROCKS: rocks(world, raid, s, baba); break;
    case TURN_SHOCKWAVE:
        if (!s->shock_land) {
            s->shock_x = (int8_t)px;
            s->shock_y = (int8_t)py;
            s->shock_large = false;
            s->shock_land = world->tick + 4;
        }
        break;
    case TURN_THROW: throw_boulder(world, s, baba); break;
    }
}

// A melee hit while she digs brings her up.
static void baba_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                         const RcPendingHit *hit, int damage) {
    (void)damage;
    BabaState *s = state_of(room);
    if (role != ROLE_BABA || !s->digging || s->scream_at || !hit || npc->is_dead) return;
    int style = hit->attack_style;
    if (style == COMBAT_MELEE_STAB || style == COMBAT_MELEE_SLASH || style == COMBAT_MELEE_CRUSH)
        end_dig(world, raid, s, npc);
}

static void baba_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc,
                          int role) {
    BabaState *s = state_of(room);
    if (role == ROLE_RUBBLE) {
        for (int i = 0; i < MAX_RUBBLE; i++)
            if (s->rubble[i].uid == npc->uid) remove_rubble(world, &s->rubble[i]);
        return;
    }
    if (role == ROLE_BABOON) {
        for (int i = 0; i < MAX_BABOONS; i++)
            if (s->baboons[i].uid == npc->uid) baboon_died(world, raid, s, &s->baboons[i], npc);
        return;
    }
    if (role != ROLE_BABA || s->dead_at) return;
    // Her death animation; removed 4 later, when the room completes with
    // everything she left cleared and the sarcophagi closed.
    act(world, npc, "Death", npc->x, npc->y);
    s->dead_at = world->tick + 4;
    s->rocks_land = s->shock_land = s->throw_land = s->knock_hit = s->slip_at = 0;
    s->summoning = s->digging = false;
    s->leap_at = s->scream_at = s->up_at = s->boulders_at = 0;
    s->volleys = VOLLEYS;
}

const ToaRoomOps toa_baba_ops = {
    .enter = baba_enter,
    .start = baba_start,
    .tick = baba_tick,
    .npc_hit = baba_npc_hit,
    .npc_died = baba_npc_died,
};
