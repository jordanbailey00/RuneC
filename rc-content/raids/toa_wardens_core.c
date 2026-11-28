#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/npc.h"

#include <stdlib.h>
#include <string.h>

// The Wardens, phases 3 and 4 (61_80, plane 1): the restored Warden's slams,
// its charges at 80 / 60 / 40 / 20 % with their siphons, staggers and
// releases, two bosses' phantoms, then the enrage at 5 % (the floor ripped a
// row at a time, lightning), its death and the crystal to the vault. From
// rsprox-analysis/toa/wardens_p3.md (18 kills); the slams' and siphons' fixed
// tiles and the enrage's rip mask are not recorded here, so those tiles are
// estimates (rc-content/README.md 2.3). Tiles are square-local: the floor is
// the funnel z 37-45 (x 28-36 at its tip to 22-42 at the back), the Warden's
// 5x5 on (30, 32) south of the tip.

enum {
    NPC_ELIDINIS_P3 = 11761, NPC_TUMEKEN_P3 = 11762,
    NPC_ELIDINIS_CHARGING = 11763, NPC_TUMEKEN_CHARGING = 11764,
    NPC_AMASCUT = 11767,
    NPC_SIPHON = 11772, NPC_SIPHON_RED = 11773,
    NPC_PHANTOM_ZEBAK = 11774, NPC_PHANTOM_BABA = 11775,
    NPC_PHANTOM_KEPHRI = 11776, NPC_PHANTOM_AKKHA = 11777,
    LOC_BLOCKING = 26209,         // invisible_type8_blocking
    LOC_CRYSTAL_VAULT = 45138,
    PLANE = 1,
    WARDEN_X = 30, WARDEN_Y = 32,
    MID_X = 32,
    FLOOR_Y0 = 37, FLOOR_Y1 = 45,
    POOL_BASE = 880,
    FIRST_SLAM = 6, SLAM_GAP = 7, SLAM_GAP_LOW = 6,
    SLAM_SIDE_LAND = 3, SLAM_BOTH_LAND = 5,
    SLAM_BASE = 18,               // half to all of 18 x the raid factor (fitted)
    SIPHON_LAND = 6, SIPHON_TIME = 18,
    RELEASE_BASE = 30,            // a siphon left, scaled
    AFTER_CHARGE = 9,
    PHANTOM_GAP = 8, PHANTOM_GAP_ENRAGED = 5,
    ENRAGE_PCT = 5,
    ROW_FIRST = 6, ROW_GAP = 18,
    PUSH_BASE = 11,               // 11 x the damage factor + 0-2
    LIGHTNING_FIRST = 5, LIGHTNING_BOLTS = 9,
    CRYSTAL_AFTER = 13,
    MAX_SIPHONS = 7, MAX_BOLTS = 24,
};

enum { PHASE_THREE = 1, PHASE_CHARGE, PHASE_ENRAGE, PHASE_DEAD };
enum { ROLE_WARDEN = 1, ROLE_SIPHON, ROLE_PHANTOM };
enum { SLAM_EAST = 0, SLAM_WEST, SLAM_BOTH };

// The siphons' tiles (estimates), the first 4 / 5 / 6 / 7 by charge.
static const int8_t g_siphon_tiles[MAX_SIPHONS][2] = {
    {26, 43}, {38, 43}, {29, 39}, {35, 39}, {32, 44}, {24, 44}, {40, 44}};
static const int g_charge_lines[4] = {80, 60, 40, 20};

typedef struct {
    RcNpcId uid;
    bool red;
} CSiphon;

typedef struct {
    int8_t x, y;
} CBolt;

typedef struct {
    uint8_t phase;
    bool elidinis;             // which Warden fights here
    int pool;
    RcTick start;
    RcTick next_slam;
    uint8_t slam_kind;
    RcTick slam_land;
    uint8_t landing_kind;
    uint8_t charges;
    RcTick charge_at, siphons_at, siphons_until, reversed_at;
    CSiphon siphons[MAX_SIPHONS];
    uint8_t siphon_n;
    RcNpcId phantoms[2];
    RcTick phantom_next[2];
    uint8_t phantom_n;
    bool zebak_magic;
    uint8_t akkha_step;
    RcTick phantom_hit[2];
    int phantom_damage[2];
    int8_t phantom_tile[2][2];
    RcTick enraged_at;
    RcTick next_row;
    int8_t row;
    RcTick next_bolts;
    uint8_t bolt_tick;
    CBolt bolts[MAX_BOLTS];
    uint8_t bolt_n;
    RcTick dead_at;
} CoreState;
TOA_STATE_FITS(CoreState);

static CoreState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(CoreState, room); }
static int wx(int lx) { return toa_room_x(TOA_WARDENS_CORE, lx); }
static int wy(int ly) { return toa_room_y(TOA_WARDENS_CORE, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_WARDENS_CORE, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_WARDENS_CORE, 0); }

static int raid_scaled(const ToaRaid *raid, int base) {
    return base * toa_raid_factor(raid) / 1000;
}

static int damage_scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_WARDENS_CORE) / 1000;
}

static void act(RcWorld *world, RcNpc *npc, const char *key) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, npc->x, npc->y, COMBAT_NONE, 0, key);
}

static void set_form(RcWorld *world, RcNpc *npc, int npc_id) {
    int idx = rc_npc_def_find(npc_id);
    if (npc && idx >= 0) rc_npc_set_form(npc, idx);
    (void)world;
}

// The funnel's floor row by row.
static int row_x0(int y) { return y >= 43 ? 22 : 22 + (43 - y); }
static int row_x1(int y) { return y >= 43 ? 42 : 42 - (43 - y); }
static bool on_floor(int x, int y) {
    return y >= FLOOR_Y0 && y <= FLOOR_Y1 && x >= row_x0(y) && x <= row_x1(y);
}

// A slam's tiles (estimates): the east side, the west side, or both sides
// but the middle three columns.
static bool slam_hits(int kind, int x) {
    switch (kind) {
    case SLAM_EAST: return x >= MID_X + 1;
    case SLAM_WEST: return x <= MID_X - 1;
    default: return x <= MID_X - 2 || x >= MID_X + 2;
    }
}

static RcNpc *core_warden(RcWorld *world, ToaRoom *room) {
    return toa_room_npc(world, room, ROLE_WARDEN);
}

// ---------------------------------------------------------------------------
// The way in from phase 2.

void toa_wardens_core_begin(RcWorld *world, ToaRaid *raid, bool elidinis_survived) {
    ToaRoom *room = &raid->rooms[TOA_WARDENS_CORE];
    // Every raider on (31..33, 41..42).
    toa_relocate(world, raid, wx(31 + raid_rand(world, 3)), wy(41 + raid_rand(world, 2)), PLANE);
    CoreState *s = state_of(room);
    s->elidinis = !elidinis_survived;
    toa_hand_over_room(world, raid, TOA_WARDENS, TOA_WARDENS_CORE);
}

static void core_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)world; (void)raid;
    CoreState *s = state_of(room);
    bool elidinis = s->elidinis;
    memset(s, 0, sizeof(*s));
    s->elidinis = elidinis;
}

static void core_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CoreState *s = state_of(room);
    s->phase = PHASE_THREE;
    s->start = world->tick;
    s->pool = toa_hitpoints(raid, TOA_WARDENS_CORE, POOL_BASE);
    RcNpc *w = toa_spawn(world, raid, TOA_WARDENS_CORE, s->elidinis ? NPC_ELIDINIS_P3 : NPC_TUMEKEN_P3,
                         wx(WARDEN_X), wy(WARDEN_Y), ROLE_WARDEN, true, true);
    if (w) w->spawn_hp = w->current_hp = s->pool;
    for (int dx = 0; dx < 5; dx++)
        for (int dy = 0; dy < 5; dy++)
            raid_add_loc(world, LOC_BLOCKING, 10, 0, wx(WARDEN_X + dx), wy(WARDEN_Y + dy), PLANE, NULL);
    toa_spawn(world, raid, TOA_WARDENS_CORE, NPC_AMASCUT, wx(28), wy(7), 0, true, false);
    s->next_slam = world->tick + FIRST_SLAM;
    s->slam_kind = SLAM_EAST;
}

// ---------------------------------------------------------------------------
// Slams.

static void slam(RcWorld *world, ToaRaid *raid, CoreState *s, RcNpc *w) {
    static const char *keys[3] = {"SlamEast", "SlamWest", "SlamBoth"};
    act(world, w, keys[s->slam_kind]);
    s->landing_kind = s->slam_kind;
    s->slam_land = world->tick + (s->slam_kind == SLAM_BOTH ? SLAM_BOTH_LAND : SLAM_SIDE_LAND);
    s->slam_kind = (uint8_t)((s->slam_kind + 1) % 3);
    bool low = w->current_hp * 2 < s->pool;
    s->next_slam = world->tick + (low ? SLAM_GAP_LOW : SLAM_GAP);
    (void)raid;
}

static void land_slam(RcWorld *world, ToaRaid *raid, CoreState *s) {
    s->slam_land = 0;
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    if (world->player.is_dead || !on_floor(px, py) || !slam_hits(s->landing_kind, px)) return;
    int top = raid_scaled(raid, SLAM_BASE);
    toa_hit_player(world, raid, top / 2 + raid_rand(world, top - top / 2 + 1));
}

// ---------------------------------------------------------------------------
// Charges, siphons, staggers and releases.

static void phantom_arrives(RcWorld *world, ToaRaid *raid, CoreState *s) {
    if (s->phantom_n >= 2) return;
    int i = s->phantom_n++;
    // Tumeken's phase three brings Zebak's then Ba-Ba's; Elidinis' Akkha's
    // then Kephri's.
    int id = s->elidinis ? (i == 0 ? NPC_PHANTOM_AKKHA : NPC_PHANTOM_KEPHRI)
                         : (i == 0 ? NPC_PHANTOM_ZEBAK : NPC_PHANTOM_BABA);
    int x = i == 0 ? 39 : 21;
    RcNpc *ph = toa_spawn(world, raid, TOA_WARDENS_CORE, id, wx(x), wy(33), ROLE_PHANTOM, true,
                          false);
    if (!ph) return;
    ph->player_untargetable = true;
    s->phantoms[i] = ph->uid;
    s->phantom_next[i] = world->tick + PHANTOM_GAP;
    if (i == 0) s->zebak_magic = true;
}

static void begin_charge(RcWorld *world, ToaRaid *raid, CoreState *s, RcNpc *w) {
    s->phase = PHASE_CHARGE;
    act(world, w, "Charge");
    set_form(world, w, s->elidinis ? NPC_ELIDINIS_CHARGING : NPC_TUMEKEN_CHARGING);
    s->charge_at = world->tick;
    s->siphons_at = world->tick + SIPHON_LAND;
    s->siphon_n = (uint8_t)(4 + s->charges);
    s->charges++;
    // The second and third charges bring the phantoms (C + 2).
    (void)raid;
}

static void land_siphons(RcWorld *world, ToaRaid *raid, CoreState *s) {
    s->siphons_at = 0;
    s->siphons_until = world->tick + SIPHON_TIME;
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    for (int i = 0; i < s->siphon_n; i++) {
        int x = g_siphon_tiles[i][0], y = g_siphon_tiles[i][1];
        // A raider on its tile is pushed off, unhurt (wiki).
        if (px == x && py == y) toa_relocate(world, raid, wx(x), wy(y + 1), PLANE);
        RcNpc *sp = toa_spawn(world, raid, TOA_WARDENS_CORE, NPC_SIPHON, wx(x), wy(y),
                              ROLE_SIPHON, true, false);
        s->siphons[i] = (CSiphon){.uid = sp ? sp->uid : 0, .red = false};
    }
}

static void clear_siphons(RcWorld *world, CoreState *s) {
    for (int i = 0; i < MAX_SIPHONS; i++) {
        if (s->siphons[i].uid && rc_npc_resolve(world, s->siphons[i].uid))
            rc_npc_remove(world, s->siphons[i].uid);
        memset(&s->siphons[i], 0, sizeof(s->siphons[i]));
    }
}

static void end_charge(RcWorld *world, CoreState *s, RcNpc *w) {
    s->phase = PHASE_THREE;
    s->siphons_until = s->reversed_at = 0;
    set_form(world, w, s->elidinis ? NPC_ELIDINIS_P3 : NPC_TUMEKEN_P3);
    // The slams again 9 later, from the east.
    s->slam_kind = SLAM_EAST;
    s->next_slam = world->tick + AFTER_CHARGE;
}

static void tick_charge(RcWorld *world, ToaRaid *raid, CoreState *s, RcNpc *w) {
    if (world->tick == s->charge_at + 2 && (s->charges == 2 || s->charges == 3))
        phantom_arrives(world, raid, s);
    if (s->siphons_at && world->tick >= s->siphons_at) land_siphons(world, raid, s);
    if (s->reversed_at && world->tick >= s->reversed_at) {
        // A stagger: a twentieth of the pool, at least 50.
        act(world, w, "Stagger");
        int hit = (s->pool / 20 + 5) / 10 * 10;
        if (hit < 50) hit = 50;
        w->current_hp -= hit;
        if (w->current_hp < 1) w->current_hp = 1;
        end_charge(world, s, w);
        return;
    }
    if (s->siphons_until && world->tick >= s->siphons_until) {
        // Not in time: the floor erupts, 30 scaled a siphon left.
        int left = 0;
        for (int i = 0; i < s->siphon_n; i++) left += s->siphons[i].uid && !s->siphons[i].red;
        act(world, w, "Release");
        clear_siphons(world, s);
        if (left && !world->player.is_dead && on_floor(lx_of(world->player.x), ly_of(world->player.y)))
            toa_hit_player(world, raid, damage_scaled(raid, RELEASE_BASE) * left);
        end_charge(world, s, w);
    }
}

// ---------------------------------------------------------------------------
// The phantoms.

static void tick_phantoms(RcWorld *world, ToaRaid *raid, CoreState *s) {
    int gap = s->phase == PHASE_ENRAGE ? PHANTOM_GAP_ENRAGED : PHANTOM_GAP;
    for (int i = 0; i < s->phantom_n; i++) {
        if (s->phantom_hit[i] && world->tick >= s->phantom_hit[i]) {
            s->phantom_hit[i] = 0;
            int px = lx_of(world->player.x), py = ly_of(world->player.y);
            if (!world->player.is_dead && abs(px - s->phantom_tile[i][0]) <= 1
                    && abs(py - s->phantom_tile[i][1]) <= 1)
                toa_hit_player(world, raid, s->phantom_damage[i]);
        }
        RcNpc *ph = s->phantoms[i] ? rc_npc_resolve(world, s->phantoms[i]) : NULL;
        if (!ph || world->tick < s->phantom_next[i] || world->player.is_dead) continue;
        s->phantom_next[i] = world->tick + gap;
        int id = s->elidinis ? (i == 0 ? NPC_PHANTOM_AKKHA : NPC_PHANTOM_KEPHRI)
                             : (i == 0 ? NPC_PHANTOM_ZEBAK : NPC_PHANTOM_BABA);
        if (id == NPC_PHANTOM_ZEBAK || id == NPC_PHANTOM_AKKHA) {
            // Zebak's split shot (runs of one style, magic first) or Akkha's
            // throws: through the right prayer, nothing.
            bool magic = id == NPC_PHANTOM_ZEBAK ? s->zebak_magic : (s->akkha_step / 4) % 2 == 1;
            if (id == NPC_PHANTOM_ZEBAK && raid_rand(world, 3) == 0) s->zebak_magic = !s->zebak_magic;
            if (id == NPC_PHANTOM_AKKHA && s->akkha_step++ % 4 == 3) continue;
            RcNpcScriptedAttack a = {.style = magic ? COMBAT_MAGIC : COMBAT_RANGED,
                                     .max_hit = damage_scaled(raid, 16), .delay = 7,
                                     .protected_pct = 0, .key = magic ? "Magic" : "Ranged"};
            rc_combat_npc_scripted_attack(world, ph, &a);
        } else {
            // Ba-Ba's rocks or Kephri's fireball on the raider's tile.
            act(world, ph, id == NPC_PHANTOM_BABA ? "Rocks" : "Radial");
            s->phantom_tile[i][0] = (int8_t)lx_of(world->player.x);
            s->phantom_tile[i][1] = (int8_t)ly_of(world->player.y);
            s->phantom_hit[i] = world->tick + (id == NPC_PHANTOM_BABA ? 6 : 7);
            s->phantom_damage[i] = 1 + raid_rand(world, damage_scaled(raid, id == NPC_PHANTOM_BABA ? 10 : 24));
        }
    }
}

// ---------------------------------------------------------------------------
// The enrage: the floor ripped a row at a time from the back, lightning.

static void begin_enrage(RcWorld *world, ToaRaid *raid, CoreState *s, RcNpc *w) {
    s->phase = PHASE_ENRAGE;
    s->enraged_at = world->tick;
    act(world, w, "Enrage");
    clear_siphons(world, s);
    s->siphons_at = s->siphons_until = s->reversed_at = 0;
    set_form(world, w, s->elidinis ? NPC_ELIDINIS_P3 : NPC_TUMEKEN_P3);
    // A fifth of the pool back on what is left.
    w->current_hp += s->pool / 5;
    s->next_row = world->tick + ROW_FIRST;
    s->row = FLOOR_Y1;
    s->next_bolts = world->tick + LIGHTNING_FIRST;
    for (int i = 0; i < s->phantom_n; i++) s->phantom_next[i] = world->tick + PHANTOM_GAP_ENRAGED;
    (void)raid;
}

static void rip_row(RcWorld *world, ToaRaid *raid, CoreState *s) {
    int y = s->row;
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    if (py == y && px >= row_x0(y) && px <= row_x1(y) && !world->player.is_dead) {
        // Pushed off, a tile south-west, and hit.
        raid_message(world, "You are pushed off.");
        toa_relocate(world, raid, wx(px - 1), wy(py - 1), PLANE);
        toa_hit_player(world, raid, damage_scaled(raid, PUSH_BASE) + raid_rand(world, 3));
    }
    for (int x = row_x0(y); x <= row_x1(y); x++)
        raid_add_loc(world, LOC_BLOCKING, 10, 0, wx(x), wy(y), PLANE, NULL);
    s->row--;
    s->next_row = world->tick + ROW_GAP;
}

static void tick_lightning(RcWorld *world, ToaRaid *raid, CoreState *s) {
    if (world->tick < s->next_bolts) return;
    // In sixes: three ticks of shadows, then three of strikes on the same
    // tiles, the bolts walking a tile or two a tick.
    int t = s->bolt_tick++;
    if (t == 0) {
        s->bolt_n = 0;
        for (int i = 0; i < LIGHTNING_BOLTS && s->bolt_n < MAX_BOLTS; i++) {
            int y = FLOOR_Y0 + raid_rand(world, s->row - FLOOR_Y0 + 1);
            int x = row_x0(y) + raid_rand(world, row_x1(y) - row_x0(y) + 1);
            s->bolts[s->bolt_n++] = (CBolt){(int8_t)x, (int8_t)y};
        }
    }
    if (t >= 3) {
        int px = lx_of(world->player.x), py = ly_of(world->player.y);
        bool struck = false;
        for (int i = 0; i < s->bolt_n; i++) struck |= s->bolts[i].x == px && s->bolts[i].y == py;
        if (struck && !world->player.is_dead) {
            int top = raid_scaled(raid, SLAM_BASE);
            toa_hit_player(world, raid, top / 3 + raid_rand(world, top - top / 3 + 1));
        }
    }
    for (int i = 0; i < s->bolt_n; i++) {
        s->bolts[i].x = (int8_t)(s->bolts[i].x - 1 + raid_rand(world, 3));
        s->bolts[i].y = (int8_t)(s->bolts[i].y - 1 + raid_rand(world, 3));
    }
    if (s->bolt_tick >= 6) {
        s->bolt_tick = 0;
        s->next_bolts = world->tick + 1;
    }
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void core_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    CoreState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED)) return;
    if (s->phase == PHASE_DEAD) {
        if (s->dead_at && world->tick >= s->dead_at + CRYSTAL_AFTER) {
            s->dead_at = 0;
            raid_add_loc(world, LOC_CRYSTAL_VAULT, 10, 0, wx(MID_X), wy(34), PLANE, NULL);
        }
        return;
    }
    if (room->flags & TOA_ROOM_COMPLETE) return;
    RcNpc *w = core_warden(world, room);
    if (!w) return;
    if (s->slam_land && world->tick >= s->slam_land) land_slam(world, raid, s);
    tick_phantoms(world, raid, s);
    if (s->phase == PHASE_CHARGE) {
        tick_charge(world, raid, s, w);
        return;
    }
    if (s->phase == PHASE_ENRAGE) {
        if (world->tick >= s->next_row && s->row >= FLOOR_Y0 + 3) rip_row(world, raid, s);
        tick_lightning(world, raid, s);
        return;
    }
    if (world->tick + 1 >= s->next_slam && s->charges < 4
            && w->current_hp * 100 <= s->pool * g_charge_lines[s->charges]) {
        // A charge on the tick before the next slam.
        begin_charge(world, raid, s, w);
        return;
    }
    if (world->tick >= s->next_slam) slam(world, raid, s, w);
}

static void core_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                         const RcPendingHit *hit, int damage) {
    CoreState *s = state_of(room);
    if (role == ROLE_SIPHON) {
        int style = hit ? hit->attack_style : COMBAT_NONE;
        bool melee = style == COMBAT_MELEE_STAB || style == COMBAT_MELEE_SLASH
            || style == COMBAT_MELEE_CRUSH;
        int i = -1;
        for (int k = 0; k < s->siphon_n; k++) if (s->siphons[k].uid == npc->uid) i = k;
        // Melee alone empties a blue siphon (wiki); a red one takes nothing.
        if (i < 0 || !melee || s->siphons[i].red) {
            npc->current_hp += damage;
            return;
        }
        if (npc->current_hp > 0) return;
        npc->current_hp = 1;
        s->siphons[i].red = true;
        set_form(world, npc, NPC_SIPHON_RED);
        npc->player_untargetable = true;
        bool all = true;
        for (int k = 0; k < s->siphon_n; k++) all &= s->siphons[k].red;
        if (all) {
            clear_siphons(world, s);
            s->siphons_until = 0;
            s->reversed_at = world->tick + 2;
        }
        return;
    }
    if (role != ROLE_WARDEN) return;
    if (s->phase == PHASE_DEAD) {
        npc->current_hp += damage;
        return;
    }
    if (s->phase != PHASE_ENRAGE && npc->current_hp * 100 <= s->pool * ENRAGE_PCT) {
        if (npc->current_hp < 1) npc->current_hp = 1;
        begin_enrage(world, raid, s, npc);
        return;
    }
    if (npc->current_hp <= 0) {
        // Its death: the Warden goes, the room completes, the crystal 13 on.
        npc->current_hp = 1;
        rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                             RC_COMBAT_STATE_CANCELLED);
        s->phase = PHASE_DEAD;
        s->dead_at = world->tick;
        for (int i = 0; i < s->phantom_n; i++)
            if (s->phantoms[i] && rc_npc_resolve(world, s->phantoms[i]))
                rc_npc_remove(world, s->phantoms[i]);
        rc_npc_remove(world, npc->uid);
        for (int dx = 0; dx < 5; dx++)
            for (int dy = 0; dy < 5; dy++)
                raid_remove_loc(world, LOC_BLOCKING, wx(WARDEN_X + dx), wy(WARDEN_Y + dy), PLANE);
        toa_complete_room(world, raid, TOA_WARDENS_CORE);
    }
}

const ToaRoomOps toa_wardens_core_ops = {
    .enter = core_enter,
    .start = core_start,
    .tick = core_tick,
    .npc_hit = core_npc_hit,
};
