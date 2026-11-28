#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"
#include "../../rc-core/prayer.h"

#include <stdlib.h>
#include <string.h>

// The Wardens, phases 1 and 2 (59_80, plane 1): the obelisk's orbs charging
// both Wardens and their discharges, the obelisk's break, then the surviving
// Warden (the one with more charge) with its shield, kneel, core and two
// styles, its specials and the obelisk's skulls; its end hands the raid to
// phase 3 (toa_wardens_core.c). From rsprox-analysis/toa/wardens_p1p2.md (18
// kills), the wiki and NR where nothing was recorded; values and gaps in
// rc-content/README.md 2.3. Tiles are square-local: the arena is x 21-43,
// z 22-46, the obelisk on (31, 33).

enum {
    NPC_ELIDINIS_P1_INACTIVE = 11746, NPC_TUMEKEN_P1_INACTIVE = 11747,
    NPC_ELIDINIS_P1 = 11748, NPC_TUMEKEN_P1 = 11749,
    NPC_OBELISK_INACTIVE = 11750, NPC_OBELISK = 11751, NPC_OBELISK_P2 = 11752,
    NPC_ELIDINIS_MAGE = 11753, NPC_ELIDINIS_RANGE = 11754, NPC_ELIDINIS_EXPOSED = 11755,
    NPC_TUMEKEN_MAGE = 11756, NPC_TUMEKEN_RANGE = 11757, NPC_TUMEKEN_EXPOSED = 11758,
    NPC_ELIDINIS_P3_INACTIVE = 11759, NPC_TUMEKEN_P3_INACTIVE = 11760,
    NPC_ENERGY = 11769,
    NPC_CORE_TUMEKEN = 11770, NPC_CORE_ELIDINIS = 11771,
    PLANE = 1,
    ELIDINIS_X = 16, TUMEKEN_X = 44, WARDEN_Y = 32,   // their 5x5s' south-west tiles
    OBELISK_X = 31, OBELISK_Y = 33,
    ARENA_X0 = 21, ARENA_X1 = 43, ARENA_Y0 = 22, ARENA_Y1 = 46,
    TROUGH_Y = 34,
    ORB_FIRST = 2, ORB_GAP = 2, ORB_STEPS = 8,
    BLOCK_HIT = 3,
    CHARGE_FIRST = 4, CHARGE_FULL = 125,
    CHARGE_TICK = 2, CHARGE_ORB = 4,            // 3 and 6 with Ancient Haste
    DISCHARGE_REST = 3,
    PYRAMID_FROM = 6, PYRAMID_UNTIL = 10, PYRAMID_BASE = 11,   // NR: 11 x factor + 0-2
    SHOT_DELAY = 17, SHOT_HIT = 30,             // estimate (recorded 30 in groups)
    WAKE = 2,                                   // O + 2
    WALK_FROM = 14, WALK_TILES = 5,
    FIRST_ATTACK = 23, ATTACK_GAP_ELIDINIS = 7, ATTACK_GAP_TUMEKEN = 8,
    BASIC_MAX = 20,                             // wiki: 20 x the factor, 50 at the cap
    BASIC_PROTECTED_PCT = 10,
    DIVINE_MAX = 22,                            // NR, scaled
    SHIELD_BASE = 140,
    HEALTH_BASE = 4500,                         // a quarter of the usual scaling
    EXPOSE = 5, CORE_LAND = 7, STAND_UP = 2, AFTER_STAND = 4,
    CORE_MULT = 5,
    ENTOMB_HOLD = 6,
    OBELISK_FIRST_OPEN = 36, OBELISK_REOPEN = 30, SKULL_COUNT = 10, SKULL_GAP = 2,
    SKULL_BLAST = 4, SKULL_BASE = 13,           // 13 scaled + 0-2
    SKULLS_CLOSE = 21, OBELISK_RESTART = 3,
    MAX_ORBS = 24, MAX_SKULLS = 12,
};

enum { PHASE_IDLE = 0, PHASE_ONE, PHASE_BREAK, PHASE_TWO, PHASE_DOWN, PHASE_END };
enum { ROLE_ELIDINIS = 1, ROLE_TUMEKEN, ROLE_OBELISK, ROLE_ORB, ROLE_CORE };
enum { W_ELIDINIS = 0, W_TUMEKEN = 1 };

typedef struct {
    RcNpcId uid;
    int8_t side;              // W_ELIDINIS west, W_TUMEKEN east
    int8_t step;
    int8_t dz;
} WOrb;

typedef struct {
    RcTick land;
    int8_t x, y;
} WSkull;

typedef struct {
    uint8_t phase;
    RcTick start;
    // Phase 1.
    RcTick next_orb;
    WOrb orbs[MAX_ORBS];
    int charge[2];
    int gained[2];             // all the charge it took this fight
    RcTick rest_until[2];
    bool shot_next[2];         // pyramids first
    RcTick pyramids_at[2], pyramids_end[2];
    RcTick shot_at[2];
    RcTick break_at;           // O
    // Phase 2.
    int8_t survivor;
    RcTick wake;               // P
    RcTick next_attack;
    uint8_t since_special;
    bool magic_form;
    int health;                // the Warden's own pool
    int health_max;
    int shield_max;
    RcTick kneel_at, core_at, back_at, stand_at;
    RcNpcId core;
    int8_t core_x, core_y;
    RcTick divine_at;
    uint8_t divine_type;       // 0 magic, 1 melee, 2 ranged
    RcTick entomb_at;
    int8_t entomb_x, entomb_y;
    RcTick obelisk_open;
    RcTick skulls_until;
    RcTick next_skull;
    uint8_t skulls_out;
    WSkull skulls[MAX_SKULLS];
    RcTick end_at;             // X
} WardensState;
TOA_STATE_FITS(WardensState);

static WardensState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(WardensState, room); }
static int wx(int lx) { return toa_room_x(TOA_WARDENS, lx); }
static int wy(int ly) { return toa_room_y(TOA_WARDENS, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_WARDENS, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_WARDENS, 0); }
static int sign(int v) { return v > 0 ? 1 : v < 0 ? -1 : 0; }

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_WARDENS) / 1000;
}

static void set_form(RcWorld *world, ToaRaid *raid, RcNpc *npc, int npc_id, bool rescale) {
    int idx = rc_npc_def_find(npc_id);
    if (!npc || idx < 0) return;
    rc_npc_set_form(npc, idx);
    if (rescale) toa_rescale_form(world, raid, TOA_WARDENS, npc);
}

static void act(RcWorld *world, RcNpc *npc, const char *key) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, npc->x, npc->y, COMBAT_NONE, 0, key);
}

static RcNpc *warden(RcWorld *world, ToaRoom *room, int which) {
    return toa_room_npc(world, room, which == W_ELIDINIS ? ROLE_ELIDINIS : ROLE_TUMEKEN);
}

static const char *warden_name(int which) {
    return which == W_ELIDINIS ? "Elidinis' Warden" : "Tumeken's Warden";
}

static const char *warden_colour(int which) {
    return which == W_ELIDINIS ? "3366ff" : "ff8e32";
}

static bool in_box(int x0, int y0, int w, int x, int y) {
    return x >= x0 && x < x0 + w && y >= y0 && y < y0 + w;
}

// ---------------------------------------------------------------------------
// Phase 1: orbs down the troughs, charge and discharges.

static void spawn_orb(RcWorld *world, ToaRaid *raid, WardensState *s, int side) {
    int x0 = side == W_ELIDINIS ? 29 : 35, gap = side == W_ELIDINIS ? 30 : 34;
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    // A raider on the gap or the orb's first tile takes 3 and the side sends
    // nothing.
    if (py == TROUGH_Y && (px == x0 || px == gap) && !world->player.is_dead) {
        toa_hit_player(world, raid, BLOCK_HIT);
        return;
    }
    for (int i = 0; i < MAX_ORBS; i++) {
        if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid)) continue;
        RcNpc *orb = toa_spawn(world, raid, TOA_WARDENS, NPC_ENERGY, wx(x0), wy(TROUGH_Y),
                               ROLE_ORB, true, false);
        if (!orb) return;
        orb->player_untargetable = true;
        static const int8_t dzs[3] = {1, 0, -1};
        s->orbs[i] = (WOrb){.uid = orb->uid, .side = (int8_t)side, .step = 0,
                            .dz = dzs[raid_rand(world, 3)]};
        return;
    }
}

static int charge_gain(const ToaRaid *raid, bool orb) {
    bool haste = toa_invocation(raid, TOA_INV_ANCIENT_HASTE);
    return orb ? (haste ? 6 : CHARGE_ORB) : (haste ? 3 : CHARGE_TICK);
}

static void add_charge(RcWorld *world, WardensState *s, int which, int units) {
    if (world->tick < s->rest_until[which]) return;
    s->charge[which] += units;
    s->gained[which] += units;
}

static void tick_orbs(RcWorld *world, ToaRaid *raid, WardensState *s) {
    for (int i = 0; i < MAX_ORBS; i++) {
        WOrb *o = &s->orbs[i];
        if (!o->uid) continue;
        RcNpc *orb = rc_npc_resolve(world, o->uid);
        if (!orb) {
            memset(o, 0, sizeof(*o));
            continue;
        }
        if (o->step >= ORB_STEPS) {
            // Into its Warden: charge on its delete tick.
            add_charge(world, s, o->side, charge_gain(raid, true));
            rc_npc_remove(world, o->uid);
            memset(o, 0, sizeof(*o));
            continue;
        }
        o->step++;
        int dx = o->side == W_ELIDINIS ? -1 : 1;
        int z = ly_of(orb->y);
        if (o->step <= 2 && o->dz) z += o->dz;
        orb->x += dx;
        orb->y = wy(z);
    }
}

static void discharge(RcWorld *world, ToaRaid *raid, WardensState *s, RcNpc *w, int which) {
    s->charge[which] -= CHARGE_FULL;
    if (s->charge[which] < 0) s->charge[which] = 0;
    s->rest_until[which] = world->tick + DISCHARGE_REST + 1;
    act(world, w, "Discharge");
    if (!s->shot_next[which]) {
        s->pyramids_at[which] = world->tick + PYRAMID_FROM;
        s->pyramids_end[which] = world->tick + PYRAMID_UNTIL;
    } else {
        raid_message(world, "<col=%s>A large ball of energy is shot your way...</col>",
                     warden_colour(which));
        s->shot_at[which] = world->tick + SHOT_DELAY;
    }
    s->shot_next[which] = !s->shot_next[which];
    (void)raid;
}

// A pyramid's 3x3 on the 3-tile lattice from (22, 21): Elidinis' where
// i + j is odd, Tumeken's where even, none on the obelisk.
static bool under_pyramid(int which, int x, int y) {
    int i = (x - 22) / 3, j = (y - 21) / 3;
    if (x < 22 || y < 21 || i > 6 || j > 8) return false;
    if (((i + j) & 1) != (which == W_ELIDINIS)) return false;
    int px = 22 + 3 * i, py = 21 + 3 * j;
    return !in_box(OBELISK_X, OBELISK_Y, 3, px + 1, py + 1);
}

static void tick_discharges(RcWorld *world, ToaRaid *raid, WardensState *s) {
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    for (int w = 0; w < 2; w++) {
        if (s->pyramids_at[w] && world->tick >= s->pyramids_at[w]) {
            if (under_pyramid(w, px, py) && !world->player.is_dead)
                toa_hit_player(world, raid, scaled(raid, PYRAMID_BASE) + raid_rand(world, 3));
            if (world->tick >= s->pyramids_end[w]) s->pyramids_at[w] = 0;
        }
        if (s->shot_at[w] && world->tick >= s->shot_at[w]) {
            s->shot_at[w] = 0;
            toa_hit_player(world, raid, SHOT_HIT);
        }
    }
}

static void tick_phase_one(RcWorld *world, ToaRaid *raid, ToaRoom *room, WardensState *s) {
    if (world->tick >= s->next_orb) {
        s->next_orb = world->tick + ORB_GAP;
        spawn_orb(world, raid, s, W_ELIDINIS);
        spawn_orb(world, raid, s, W_TUMEKEN);
    }
    tick_orbs(world, raid, s);
    tick_discharges(world, raid, s);
    if (world->tick < s->start + CHARGE_FIRST) return;
    for (int w = 0; w < 2; w++) {
        add_charge(world, s, w, charge_gain(raid, false));
        if (s->charge[w] >= CHARGE_FULL) discharge(world, raid, s, warden(world, room, w), w);
    }
}

// ---------------------------------------------------------------------------
// The break: the Warden with more charge survives.

static void obelisk_broken(RcWorld *world, ToaRaid *raid, ToaRoom *room, WardensState *s,
                           RcNpc *obelisk) {
    s->phase = PHASE_BREAK;
    s->break_at = world->tick + 1;
    set_form(world, raid, obelisk, NPC_OBELISK_P2, false);
    obelisk->player_untargetable = true;
    (void)room;
}

static void wake_survivor(RcWorld *world, ToaRaid *raid, ToaRoom *room, WardensState *s) {
    for (int i = 0; i < MAX_ORBS; i++) {
        if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid))
            rc_npc_remove(world, s->orbs[i].uid);
        memset(&s->orbs[i], 0, sizeof(s->orbs[i]));
    }
    // The Warden whose gain was disrupted the most falls (wiki); a tie goes
    // to Tumeken (NR).
    s->survivor = (int8_t)(s->gained[W_ELIDINIS] > s->gained[W_TUMEKEN] ? W_ELIDINIS : W_TUMEKEN);
    int fallen = 1 - s->survivor;
    raid_message(world, "<col=%s>As %s falls, %s powers up!</col>", warden_colour(s->survivor),
                 warden_name(fallen), warden_name(s->survivor));
    RcNpc *dead = warden(world, room, fallen);
    if (dead) {
        act(world, dead, "Explode");
        set_form(world, raid, dead, fallen == W_ELIDINIS ? NPC_ELIDINIS_P3_INACTIVE
                                                         : NPC_TUMEKEN_P3_INACTIVE, false);
    }
    RcNpc *w = warden(world, room, s->survivor);
    s->magic_form = s->survivor == W_ELIDINIS;   // Tumeken's wakes ranged (wiki)
    if (w) {
        act(world, w, "Wake");
        set_form(world, raid, w, s->survivor == W_ELIDINIS ? NPC_ELIDINIS_MAGE : NPC_TUMEKEN_RANGE,
                 true);
        s->shield_max = toa_hitpoints(raid, TOA_WARDENS, SHIELD_BASE);
        w->spawn_hp = w->current_hp = s->shield_max;
    }
    // A tenth of a percent a raid level, to the nearest 10 (5180 at 150).
    s->health_max = s->health = (HEALTH_BASE * (1000 + raid->raid_level) / 1000 + 5) / 10 * 10;
    s->phase = PHASE_TWO;
    s->wake = world->tick;
    s->next_attack = world->tick + FIRST_ATTACK;
    s->obelisk_open = world->tick + 1 + OBELISK_FIRST_OPEN;
    s->since_special = 0;
}

// ---------------------------------------------------------------------------
// Phase 2.

static int form_for(const WardensState *s) {
    if (s->survivor == W_ELIDINIS) return s->magic_form ? NPC_ELIDINIS_MAGE : NPC_ELIDINIS_RANGE;
    return s->magic_form ? NPC_TUMEKEN_MAGE : NPC_TUMEKEN_RANGE;
}

static void basic_attack(RcWorld *world, ToaRaid *raid, WardensState *s, RcNpc *w) {
    bool beside = raid_player_distance(world, w) == 1;
    if (beside) {
        RcNpcScriptedAttack a = {.style = COMBAT_MELEE_SLASH, .max_hit = scaled(raid, BASIC_MAX),
                                 .delay = 1, .protected_pct = 0, .key = "Melee"};
        rc_combat_npc_scripted_attack(world, w, &a);
        return;
    }
    bool magic = raid_rand(world, 2);
    RcNpcScriptedAttack a = {.style = magic ? COMBAT_MAGIC : COMBAT_RANGED,
                             .max_hit = scaled(raid, BASIC_MAX), .delay = 5,
                             .protected_pct = BASIC_PROTECTED_PCT,
                             .key = magic ? "Magic" : "Ranged"};
    rc_combat_npc_scripted_attack(world, w, &a);
    (void)s;
}

static void divine(RcWorld *world, WardensState *s, RcNpc *w) {
    static const char *lines[3] = {"<col=a53fff>%s launches an arcane spell!</col>",
                                   "<col=ff3045>%s throws an arcane scimitar!</col>",
                                   "<col=229628>%s fires an arcane arrow!</col>"};
    act(world, w, "Divine");
    s->divine_type = (uint8_t)raid_rand(world, 3);
    raid_message(world, lines[s->divine_type], warden_name(s->survivor));
    // Protection prayers off; the hit on A + 6, nothing under its own prayer.
    world->player.active_prayers &= ~(uint32_t)(PRAYER_PROTECT_MAGIC | PRAYER_PROTECT_RANGE
                                                | PRAYER_PROTECT_MELEE);
    raid_message(world, "Your protection prayers have been disabled!");
    s->divine_at = world->tick + 6;
}

static void entomb(RcWorld *world, WardensState *s, RcNpc *w) {
    act(world, w, "Entomb");
    s->entomb_x = (int8_t)lx_of(world->player.x);
    s->entomb_y = (int8_t)ly_of(world->player.y);
    s->entomb_at = world->tick + 6;   // 120 cycles solo
}

static void warden_attack(RcWorld *world, ToaRaid *raid, WardensState *s, RcNpc *w) {
    s->next_attack = world->tick + (s->survivor == W_ELIDINIS ? ATTACK_GAP_ELIDINIS
                                                              : ATTACK_GAP_TUMEKEN);
    if (s->since_special >= 4) {
        bool low = s->health * 100 <= s->health_max * 55;
        if (low || raid_rand(world, 10) < 3 || s->since_special >= 8) {
            s->since_special = 0;
            if (low) entomb(world, s, w);
            else divine(world, s, w);
            return;
        }
    }
    s->since_special++;
    basic_attack(world, raid, s, w);
}

static void tick_specials(RcWorld *world, ToaRaid *raid, WardensState *s) {
    if (s->divine_at && world->tick >= s->divine_at) {
        s->divine_at = 0;
        static const uint32_t prayers[3] = {PRAYER_PROTECT_MAGIC, PRAYER_PROTECT_MELEE,
                                            PRAYER_PROTECT_RANGE};
        if (!(world->player.active_prayers & prayers[s->divine_type]) && !world->player.is_dead)
            toa_hit_player(world, raid, 1 + raid_rand(world, scaled(raid, DIVINE_MAX)));
    }
    if (s->entomb_at && world->tick >= s->entomb_at) {
        s->entomb_at = 0;
        if (lx_of(world->player.x) == s->entomb_x && ly_of(world->player.y) == s->entomb_y) {
            raid_message(world, "You've been entombed in stone!");
            rc_world_delay_player(world, ENTOMB_HOLD);
        }
    }
}

// The obelisk's skulls: ten, one every 2, to random tiles; 4 after each
// lands its 7x7 bursts, the four tiles each way along the cardinals spared.
static void tick_obelisk(RcWorld *world, ToaRaid *raid, WardensState *s) {
    if (s->phase == PHASE_DOWN) {
        // It holds while the core is out.
        if (s->obelisk_open) s->obelisk_open++;
    } else if (s->obelisk_open && world->tick >= s->obelisk_open && !s->skulls_until) {
        s->obelisk_open = 0;
        s->skulls_until = world->tick + SKULLS_CLOSE;
        s->next_skull = world->tick + 1;
        s->skulls_out = 0;
    }
    if (s->skulls_until) {
        if (s->skulls_out < SKULL_COUNT && world->tick >= s->next_skull) {
            s->next_skull = world->tick + SKULL_GAP;
            s->skulls_out++;
            for (int i = 0; i < MAX_SKULLS; i++) {
                if (s->skulls[i].land) continue;
                s->skulls[i] = (WSkull){.land = world->tick + 1 + SKULL_BLAST,
                                        .x = (int8_t)(22 + raid_rand(world, 21)),
                                        .y = (int8_t)(24 + raid_rand(world, 21))};
                break;
            }
        }
        if (world->tick >= s->skulls_until) {
            s->skulls_until = 0;
            s->obelisk_open = world->tick + OBELISK_RESTART + OBELISK_REOPEN;
        }
    }
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    for (int i = 0; i < MAX_SKULLS; i++) {
        WSkull *k = &s->skulls[i];
        if (!k->land || world->tick < k->land) continue;
        int dx = abs(px - k->x), dy = abs(py - k->y);
        bool cardinal = (dx == 0 || dy == 0) && dx + dy > 0;
        if (dx <= 3 && dy <= 3 && !cardinal && !world->player.is_dead)
            toa_hit_player(world, raid, scaled(raid, SKULL_BASE) + raid_rand(world, 3));
        k->land = 0;
    }
}

// The kneel: K, exposed K + 5, the core K + 7 three out toward its target;
// back after 1 + 21 / 29 / 37 by health, the stand-up 2 later in the other
// style with the shield from empty.
static void kneel(RcWorld *world, WardensState *s, RcNpc *w) {
    s->phase = PHASE_DOWN;
    act(world, w, "Kneel");
    s->kneel_at = world->tick;
    s->core_at = 0;
    s->back_at = s->stand_at = 0;
    w->player_untargetable = true;
    s->skulls_until = 0;
    memset(s->skulls, 0, sizeof(s->skulls));
    int mx = lx_of(w->x) + 2, my = ly_of(w->y) + 2;
    int dx = sign(lx_of(world->player.x) - mx), dy = sign(ly_of(world->player.y) - my);
    if (!dx && !dy) dx = 1;
    s->core_x = (int8_t)(mx + 3 * dx);
    s->core_y = (int8_t)(my + 3 * dy);
}

static void tick_down(RcWorld *world, ToaRaid *raid, ToaRoom *room, WardensState *s, RcNpc *w) {
    RcTick k = s->kneel_at;
    if (world->tick == k + EXPOSE) {
        set_form(world, raid, w, s->survivor == W_ELIDINIS ? NPC_ELIDINIS_EXPOSED
                                                           : NPC_TUMEKEN_EXPOSED, false);
        w->spawn_hp = s->health_max;
        w->current_hp = s->health;
    }
    if (world->tick == k + CORE_LAND) {
        RcNpc *core = toa_spawn(world, raid, TOA_WARDENS,
                                s->survivor == W_ELIDINIS ? NPC_CORE_ELIDINIS : NPC_CORE_TUMEKEN,
                                wx(s->core_x), wy(s->core_y), ROLE_CORE, true, false);
        if (core) {
            RcNpcCombatOverride o;
            memset(&o, 0, sizeof(o));
            o.hitpoints = 1000;
            rc_npc_apply_combat_override(core, &o);
            s->core = core->uid;
        }
        int band = s->health * 3 > s->health_max * 2 ? 21 : s->health * 3 > s->health_max ? 29 : 37;
        s->back_at = world->tick + 1 + band;
    }
    if (s->back_at && world->tick >= s->back_at) {
        s->back_at = 0;
        if (s->core && rc_npc_resolve(world, s->core)) rc_npc_remove(world, s->core);
        s->core = 0;
        s->stand_at = world->tick + 1 + STAND_UP;
    }
    if (s->stand_at && world->tick >= s->stand_at) {
        s->stand_at = 0;
        s->magic_form = !s->magic_form;
        set_form(world, raid, w, form_for(s), true);
        act(world, w, "Stand");
        w->spawn_hp = w->current_hp = s->shield_max;
        w->player_untargetable = false;
        s->phase = PHASE_TWO;
        s->next_attack = world->tick + AFTER_STAND;
    }
    (void)room;
}

static void tick_phase_two(RcWorld *world, ToaRaid *raid, ToaRoom *room, WardensState *s) {
    RcNpc *w = warden(world, room, s->survivor);
    if (!w) return;
    tick_specials(world, raid, s);
    tick_obelisk(world, raid, s);
    if (s->phase == PHASE_DOWN) {
        tick_down(world, raid, room, s, w);
        return;
    }
    RcTick p = s->wake;
    if (world->tick >= p + WALK_FROM && world->tick < p + WALK_FROM + WALK_TILES) {
        // Out of its chamber, a step a tick.
        w->x += s->survivor == W_ELIDINIS ? 1 : -1;
        return;
    }
    if (world->tick < p + WALK_FROM + WALK_TILES) return;
    const RcPlayer *pl = &world->player;
    // Elidinis' steps only while her target is more than 4 from her 5x5;
    // Tumeken's chases to melee.
    int d = raid_player_distance(world, w);
    if (s->survivor == W_TUMEKEN || d > 4) {
        RcRouteTarget target = rc_route_target_rectangle(pl->x, pl->y, 1, 1, 1,
                                                         s->survivor == W_TUMEKEN ? 1 : 4,
                                                         false, false);
        rc_npc_route_request(world, w, &target, RC_NPC_ROUTE_CHASE, false);
    } else {
        rc_npc_route_clear(w, RC_MOVEMENT_ARRIVED);
    }
    if (world->tick >= s->next_attack && !pl->is_dead) warden_attack(world, raid, s, w);
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void wardens_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    WardensState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    toa_spawn(world, raid, TOA_WARDENS, NPC_ELIDINIS_P1_INACTIVE, wx(ELIDINIS_X), wy(WARDEN_Y),
              ROLE_ELIDINIS, true, false);
    toa_spawn(world, raid, TOA_WARDENS, NPC_TUMEKEN_P1_INACTIVE, wx(TUMEKEN_X), wy(WARDEN_Y),
              ROLE_TUMEKEN, true, false);
    RcNpc *ob = toa_spawn(world, raid, TOA_WARDENS, NPC_OBELISK_INACTIVE, wx(OBELISK_X),
                          wy(OBELISK_Y), ROLE_OBELISK, true, true);
    if (ob) ob->player_untargetable = true;
}

static void wardens_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    WardensState *s = state_of(room);
    s->phase = PHASE_ONE;
    s->start = world->tick;
    s->next_orb = world->tick + ORB_FIRST;
    RcNpc *e = warden(world, room, W_ELIDINIS), *t = warden(world, room, W_TUMEKEN);
    set_form(world, raid, e, NPC_ELIDINIS_P1, false);
    set_form(world, raid, t, NPC_TUMEKEN_P1, false);
    if (e) e->player_untargetable = true;
    if (t) t->player_untargetable = true;
    RcNpc *ob = toa_room_npc(world, room, ROLE_OBELISK);
    if (ob) {
        set_form(world, raid, ob, NPC_OBELISK, false);
        ob->player_untargetable = false;
    }
}

static void wardens_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    WardensState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    switch (s->phase) {
    case PHASE_ONE: tick_phase_one(world, raid, room, s); break;
    case PHASE_BREAK:
        tick_orbs(world, raid, s);
        tick_discharges(world, raid, s);
        if (world->tick >= s->break_at + WAKE) wake_survivor(world, raid, room, s);
        break;
    case PHASE_TWO:
    case PHASE_DOWN: tick_phase_two(world, raid, room, s); break;
    case PHASE_END:
        if (world->tick >= s->end_at + 15) {
            s->phase = PHASE_IDLE;
            toa_wardens_core_begin(world, raid, s->survivor == W_ELIDINIS);
        }
        break;
    }
}

static void wardens_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                            const RcPendingHit *hit, int damage) {
    WardensState *s = state_of(room);
    if (role == ROLE_OBELISK && s->phase == PHASE_ONE) {
        if (npc->current_hp <= 0) {
            npc->current_hp = 1;
            obelisk_broken(world, raid, room, s, npc);
        }
        return;
    }
    if (role == ROLE_CORE && s->phase == PHASE_DOWN) {
        // The core's hits land on the Warden five times over.
        npc->current_hp = npc->spawn_hp;
        s->health -= damage * CORE_MULT;
        RcNpc *w = warden(world, room, s->survivor);
        if (w) w->current_hp = s->health > 1 ? s->health : 1;
        if (s->health <= 0) {
            s->health = 0;
            if (w) act(world, w, "Death");
            rc_npc_remove(world, npc->uid);
            s->core = 0;
            raid_message(world, "<col=ff8e32>%s uses the last of its power to restore %s!</col>",
                         warden_name(s->survivor), warden_name(1 - s->survivor));
            s->phase = PHASE_END;
            s->end_at = world->tick;
            s->back_at = s->stand_at = 0;
            rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                                 RC_COMBAT_STATE_CANCELLED);
        }
        return;
    }
    if ((role == ROLE_ELIDINIS || role == ROLE_TUMEKEN) && s->phase == PHASE_TWO && hit) {
        // The shield: its own style through, between half the max and the
        // max; any other nothing.
        int style = hit->attack_style;
        bool through = s->magic_form ? style == COMBAT_MAGIC : style == COMBAT_RANGED;
        if (!through) {
            npc->current_hp += damage;
            return;
        }
        int least = hit->max_hit / 2;
        if (damage < least) npc->current_hp -= least - damage;
        if (npc->current_hp <= 0) {
            npc->current_hp = 1;
            kneel(world, s, npc);
            rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                                 RC_COMBAT_STATE_CANCELLED);
        }
        return;
    }
    if (role == ROLE_ELIDINIS || role == ROLE_TUMEKEN) {
        npc->current_hp += damage;
        if (npc->current_hp < 1) npc->current_hp = 1;
    }
}

const ToaRoomOps toa_wardens_ops = {
    .enter = wardens_enter,
    .start = wardens_start,
    .tick = wardens_tick,
    .npc_hit = wardens_npc_hit,
};
