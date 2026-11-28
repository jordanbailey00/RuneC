#include "toa.h"
#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/pathfinding.h"
#include "../../rc-core/prayer.h"

#include <stdlib.h>
#include <string.h>

// Akkha, the Path of Het's boss: three styles in a 7-swing rhythm, the solo
// specials (trailing orbs and Memory Blast by turns), his shadows at 80, 60,
// 40 and 20 % with their quadrant immunity and the hourglass slam, then the
// final stand: corner swaps and unstable orbs. From rsprox-analysis/toa/
// akkha.md (8 kills) and the wiki; values and gaps in rc-content/README.md
// 2.3. Tiles are square-local (57_84, plane 1): the arena is x 23-42, z
// 22-41, quartered between x 32 | 33 and z 31 | 32.

enum {
    NPC_AKKHA_WAITING = 11789,
    NPC_AKKHA_MELEE = 11790,
    NPC_AKKHA_RANGE = 11791,
    NPC_AKKHA_MAGE = 11792,
    NPC_ENRAGE_SPAWN = 11793,
    NPC_ENRAGE_INITIAL = 11794,
    NPC_ENRAGE = 11795,
    NPC_SHADOW = 11797,
    NPC_SHADOW_ENRAGE = 11798,
    NPC_ORB_LIGHTNING = 11800,
    NPC_ORB_DARKNESS = 11801,
    NPC_ORB_BURN = 11802,
    NPC_ORB_FREEZE = 11803,
    NPC_UNSTABLE_ORB = 11804,
    PLANE = 1,
    HOME_X = 25, HOME_Y = 31,     // his 3x3's south-west tile on arrival
    ARENA_X0 = 23, ARENA_X1 = 42, ARENA_Y0 = 22, ARENA_Y1 = 41,
    SPLIT_X = 32, SPLIT_Y = 31,   // west <= 32 < east, south <= 31 < north
    FIRST_SWING = 6,
    SWING_GAP = 6,
    STYLE_SWINGS = 7,             // the special in the eighth slot
    BASIC_MAX = 30,               // estimate (30 base), scaled
    MELEE_PROTECTED_PCT = 25,     // wiki: about 75 % off melee
    MISSILE_PROTECTED_PCT = 15,   // and 80-90 % off ranged and magic
    HEAVY_HIT = 30,               // a special's heavy hit, estimate, scaled
    GLOWS = 4,                    // 4 + min(2, path level / 2)
    TRAIL_TICKS = 20,             // C + 2 .. C + 22
    TRAIL_LIFE = 7,
    CHARGE_FULL = 50,
    CHARGE_HOLD = 4,
    FINAL_HEAL_PCT = 20,
    SWAP_HITS = 3,                // solo
    UNSTABLE_GAP = 3,
    UNSTABLE_CAP = 25,            // wiki
    UNSTABLE_BASE = 14,           // estimate, scaled, capped
    MAX_ORBS = 48,
};

enum { STYLE_MELEE = 0, STYLE_RANGE, STYLE_MAGE };
enum { Q_NW = 0, Q_NE, Q_SE, Q_SW };   // burn, darkness, lightning, freeze
enum { ROLE_AKKHA = 1, ROLE_SHADOW = 2, ROLE_ORB = 3 };
enum { PHASE_FIGHT = 0, PHASE_MEMORY, PHASE_FINAL_INTRO, PHASE_FINAL, PHASE_DEAD };

static const int g_style_form[3] = {NPC_AKKHA_MELEE, NPC_AKKHA_RANGE, NPC_AKKHA_MAGE};
static const int g_orb_form[4] = {NPC_ORB_BURN, NPC_ORB_DARKNESS, NPC_ORB_LIGHTNING,
                                  NPC_ORB_FREEZE};
// The shadows' south-west tiles by quadrant.
static const int8_t g_shadow_tiles[4][2] = {{26, 36}, {37, 36}, {37, 25}, {26, 25}};
static const int g_thresholds[4] = {80, 60, 40, 20};

typedef struct {
    RcNpcId uid;
    RcTick gone;
    bool unstable;
    int8_t dx, dy;            // an unstable orb's way
    bool strike;              // it reached the raider; strikes on its next step
} AOrb;

typedef struct {
    uint8_t phase;
    uint8_t style;
    uint8_t swings;            // in this style
    bool next_memory;          // solo: trailing orbs first, then Memory Blast
    RcTick next_swing;
    int max_hp;
    // Shadows.
    uint8_t thresholds;        // passed so far
    bool shadows_up;
    RcTick shadows_at;         // the tick after a threshold
    RcNpcId shadows[4];
    uint8_t spent;             // quadrants a shadow has died in
    int8_t killable;           // the quadrant whose shadow can die now
    int8_t open;               // the quadrant killed this time (-1 guarded)
    bool told_immune;
    int charge;
    RcTick charge_hold;
    RcTick slam_at;
    uint8_t slam_quadrants;
    // Memory Blast.
    RcTick memory_cast;
    int8_t glows[6];
    uint8_t glow_n;
    RcTick next_wave;
    uint8_t waves;
    RcTick back_at;
    uint8_t wave_quadrant_hits;  // the quadrants of the wave landing next tick
    RcTick wave_hit_at;
    // Trailing orbs.
    RcTick trail_from, trail_until;
    // The final stand.
    RcTick final_at;
    uint8_t final_hits;
    RcTick next_unstable;
    int8_t corner;
    RcTick dead_at;
    AOrb orbs[MAX_ORBS];
} AkkhaState;
TOA_STATE_FITS(AkkhaState);

static AkkhaState *state_of(ToaRoom *room) { return TOA_ROOM_STATE(AkkhaState, room); }
static int wx(int lx) { return toa_room_x(TOA_AKKHA, lx); }
static int wy(int ly) { return toa_room_y(TOA_AKKHA, ly); }
static int lx_of(int x) { return x - toa_room_x(TOA_AKKHA, 0); }
static int ly_of(int y) { return y - toa_room_y(TOA_AKKHA, 0); }

static int scaled(const ToaRaid *raid, int base) {
    return base * toa_damage_factor(raid, TOA_AKKHA) / 1000;
}

static int quadrant(int x, int y) {
    bool west = x <= SPLIT_X, north = y > SPLIT_Y;
    return north ? (west ? Q_NW : Q_NE) : (west ? Q_SW : Q_SE);
}

static bool in_arena(int x, int y) {
    return x >= ARENA_X0 && x <= ARENA_X1 && y >= ARENA_Y0 && y <= ARENA_Y1;
}

static void set_form(RcWorld *world, ToaRaid *raid, RcNpc *npc, int npc_id) {
    int idx = rc_npc_def_find(npc_id);
    if (!npc || idx < 0) return;
    rc_npc_set_form(npc, idx);
    toa_rescale_form(world, raid, TOA_AKKHA, npc);
}

static void act(RcWorld *world, RcNpc *npc, const char *key) {
    if (npc)
        rc_combat_record_encounter_action(world, npc, false, npc->x, npc->y, COMBAT_NONE, 0, key);
}

static RcNpc *akkha(RcWorld *world, ToaRoom *room) { return toa_room_npc(world, room, ROLE_AKKHA); }

static int player_quadrant(const RcWorld *world) {
    return quadrant(lx_of(world->player.x), ly_of(world->player.y));
}

static void heavy_hit(RcWorld *world, ToaRaid *raid) {
    toa_hit_player(world, raid, 1 + raid_rand(world, scaled(raid, HEAVY_HIT)));
}

// ---------------------------------------------------------------------------
// His swings: every 6, seven in a style, then the special as he takes the
// next (melee, ranged, magic). He walks to the raider's side in every style.

static void swing(RcWorld *world, ToaRaid *raid, AkkhaState *s, RcNpc *a) {
    static const char *keys[3] = {"Melee", "Ranged", "Magic"};
    static const RcCombatStyle styles[3] = {COMBAT_MELEE_STAB, COMBAT_RANGED, COMBAT_MAGIC};
    if (s->style == STYLE_MELEE && raid_player_distance(world, a) > 1) return;
    RcNpcScriptedAttack atk = {.style = styles[s->style], .max_hit = scaled(raid, BASIC_MAX),
                               .delay = s->style == STYLE_MELEE ? 1 : 3,
                               .protected_pct = s->style == STYLE_MELEE ? MELEE_PROTECTED_PCT
                                                                        : MISSILE_PROTECTED_PCT,
                               .key = keys[s->style]};
    rc_combat_npc_scripted_attack(world, a, &atk);
    s->next_swing = world->tick + SWING_GAP;
    s->swings++;
}

static void start_memory(RcWorld *world, AkkhaState *s, RcNpc *a) {
    act(world, a, "Memory");
    s->phase = PHASE_MEMORY;
    s->memory_cast = world->tick;
    s->glow_n = 0;
    s->waves = 0;
    s->next_wave = 0;
    s->back_at = 0;
}

static void start_trail(RcWorld *world, AkkhaState *s, RcNpc *a) {
    act(world, a, "Trail");
    s->trail_from = world->tick + 2;
    s->trail_until = world->tick + 2 + TRAIL_TICKS;
}

// The special in the eighth slot, cast as he takes the next style.
static void special(RcWorld *world, ToaRaid *raid, AkkhaState *s, RcNpc *a) {
    s->style = (uint8_t)((s->style + 1) % 3);
    s->swings = 0;
    set_form(world, raid, a, g_style_form[s->style]);
    if (s->next_memory) start_memory(world, s, a);
    else start_trail(world, s, a);
    s->next_memory = !s->next_memory;
    s->next_swing = world->tick + SWING_GAP;
}

// ---------------------------------------------------------------------------
// Memory Blast: he goes; four quadrants glow in turn, each beside the last;
// then every quadrant but the glowed one bursts, 2 after the last glow and
// every 4; 2 after the last burst he is back on the middle.

static void tick_memory(RcWorld *world, ToaRaid *raid, AkkhaState *s, RcNpc *a) {
    RcTick c = s->memory_cast;
    if (s->wave_hit_at && world->tick >= s->wave_hit_at) {
        s->wave_hit_at = 0;
        if (!world->player.is_dead && (s->wave_quadrant_hits & (1u << player_quadrant(world))))
            heavy_hit(world, raid);
    }
    if (world->tick == c + 2)
        raid_message(world, "<col=a53fff>Sections of the room start to glow...</col>");
    if (world->tick == c + 3) act(world, a, "Disappear");
    if (world->tick == c + 4) {
        // Out of view and out of reach.
        a->player_untargetable = true;
        a->x = wx(ARENA_X0 - 8);
        a->y = wy(ARENA_Y0 - 8);
        rc_npc_route_clear(a, RC_MOVEMENT_ARRIVED);
    }
    if (world->tick >= c + 4 && s->glow_n < GLOWS && (world->tick - (c + 4)) % 2 == 0) {
        int q = s->glow_n == 0 ? raid_rand(world, 4)
              : (s->glows[s->glow_n - 1] + (raid_rand(world, 2) ? 1 : 3)) % 4;
        s->glows[s->glow_n++] = (int8_t)q;
        if (s->glow_n == GLOWS) s->next_wave = world->tick + 2;
    }
    if (s->next_wave && world->tick >= s->next_wave && s->waves < GLOWS) {
        int safe = s->glows[s->waves++];
        s->wave_quadrant_hits = (uint8_t)(0xF & ~(1u << safe));
        s->wave_hit_at = world->tick + 1;
        s->next_wave = world->tick + 4;
        if (s->waves == GLOWS) s->back_at = world->tick + 2;
    }
    if (s->back_at && world->tick >= s->back_at) {
        s->back_at = 0;
        s->next_wave = 0;
        a->x = wx(31 + raid_rand(world, 2));
        a->y = wy(30 + raid_rand(world, 2));
        a->player_untargetable = false;
        act(world, a, "Appear");
        s->phase = PHASE_FIGHT;
        s->next_swing = world->tick + SWING_GAP;
    }
}

// ---------------------------------------------------------------------------
// Orbs: the trail's behind the raider, of the quadrant they were in, for 7
// ticks; walked onto, one bursts. Unstable orbs in the final stand.

static void add_orb(RcWorld *world, ToaRaid *raid, AkkhaState *s, int npc_id, int x, int y,
                    RcTick gone, int dx, int dy) {
    for (int i = 0; i < MAX_ORBS; i++) {
        if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid)) continue;
        RcNpc *orb = toa_spawn(world, raid, TOA_AKKHA, npc_id, wx(x), wy(y), ROLE_ORB, true,
                               false);
        if (!orb) return;
        orb->player_untargetable = true;
        s->orbs[i] = (AOrb){.uid = orb->uid, .gone = gone, .unstable = npc_id == NPC_UNSTABLE_ORB,
                            .dx = (int8_t)dx, .dy = (int8_t)dy};
        return;
    }
}

static void tick_trail(RcWorld *world, ToaRaid *raid, AkkhaState *s) {
    if (!s->trail_until) return;
    if (world->tick == s->trail_from)
        raid_message(world, "<col=a53fff>Magical orbs begin to materialise behind you!</col>");
    if (world->tick >= s->trail_until) {
        s->trail_until = 0;
        raid_message(world, "<col=229628>The magical orbs stop materialising.</col>");
        return;
    }
    const RcPlayer *p = &world->player;
    if (world->tick < s->trail_from || p->movement_step_count == 0 || p->is_dead) return;
    int x = lx_of(p->prev_x), y = ly_of(p->prev_y);
    add_orb(world, raid, s, g_orb_form[quadrant(x, y)], x, y, world->tick + TRAIL_LIFE, 0, 0);
}

static int unstable_damage(const RcWorld *world, const ToaRaid *raid) {
    int damage = 1 + rand() % (scaled(raid, UNSTABLE_BASE) > 1 ? scaled(raid, UNSTABLE_BASE) : 1);
    if (world->player.active_prayers & PRAYER_PROTECT_MAGIC) damage = damage * 3 / 4;
    return damage > UNSTABLE_CAP ? UNSTABLE_CAP : damage;
}

static void tick_orbs(RcWorld *world, ToaRaid *raid, AkkhaState *s) {
    int px = lx_of(world->player.x), py = ly_of(world->player.y);
    for (int i = 0; i < MAX_ORBS; i++) {
        AOrb *o = &s->orbs[i];
        if (!o->uid) continue;
        RcNpc *orb = rc_npc_resolve(world, o->uid);
        if (!orb) {
            memset(o, 0, sizeof(*o));
            continue;
        }
        int x = lx_of(orb->x), y = ly_of(orb->y);
        if (!o->unstable) {
            // A trail orb bursts on a raider who steps back onto it.
            if (x == px && y == py && world->tick > o->gone - TRAIL_LIFE && !world->player.is_dead)
                heavy_hit(world, raid);
            if ((x == px && y == py) || world->tick >= o->gone) {
                rc_npc_remove(world, o->uid);
                memset(o, 0, sizeof(*o));
            }
            continue;
        }
        if (o->strike) {
            toa_hit_player(world, raid, unstable_damage(world, raid));
            rc_npc_remove(world, o->uid);
            memset(o, 0, sizeof(*o));
            continue;
        }
        int nx = x + o->dx, ny = y + o->dy;
        if (!in_arena(nx, ny) && !in_arena(x, y) && world->tick > o->gone - 30) {
            // Out through the far ring.
            rc_npc_remove(world, o->uid);
            memset(o, 0, sizeof(*o));
            continue;
        }
        orb->x = wx(nx);
        orb->y = wy(ny);
        if (nx == px && ny == py && !world->player.is_dead) o->strike = true;
        if (world->tick >= o->gone) {
            rc_npc_remove(world, o->uid);
            memset(o, 0, sizeof(*o));
        }
    }
}

// Unstable orbs: 5-8 a wave from the ring outside the floor, at least one a
// quadrant, each crossing straight in (the recorded 56 tiles are not here:
// the ring's tiles and ways are estimates).
static void unstable_wave(RcWorld *world, ToaRaid *raid, AkkhaState *s) {
    int n = 5 + raid_rand(world, 4);
    for (int k = 0; k < n; k++) {
        int q = k < 4 ? k : raid_rand(world, 4);
        int side = raid_rand(world, 2);
        int x, y, dx = 0, dy = 0;
        bool west = q == Q_NW || q == Q_SW, north = q == Q_NW || q == Q_NE;
        if (side) {
            x = west ? ARENA_X0 - 1 : ARENA_X1 + 1;
            y = north ? SPLIT_Y + 1 + raid_rand(world, ARENA_Y1 - SPLIT_Y)
                      : ARENA_Y0 + raid_rand(world, SPLIT_Y - ARENA_Y0 + 1);
            dx = west ? 1 : -1;
        } else {
            y = north ? ARENA_Y1 + 1 : ARENA_Y0 - 1;
            x = west ? ARENA_X0 + raid_rand(world, SPLIT_X - ARENA_X0 + 1)
                     : SPLIT_X + 1 + raid_rand(world, ARENA_X1 - SPLIT_X);
            dy = north ? -1 : 1;
        }
        add_orb(world, raid, s, NPC_UNSTABLE_ORB, x, y, world->tick + 24, dx, dy);
    }
}

// ---------------------------------------------------------------------------
// Shadows.

static void raise_shadows(RcWorld *world, ToaRaid *raid, AkkhaState *s) {
    s->shadows_at = 0;
    raid_message(world, s->thresholds == 1
                 ? "<col=ff289d>Shadows appear throughout the room!</col>"
                 : "<col=ff289d>The shadows in the room are restored!</col>");
    for (int q = 0; q < 4; q++) {
        RcNpc *sh = s->shadows[q] ? rc_npc_resolve(world, s->shadows[q]) : NULL;
        if (sh && !sh->is_dead) {
            sh->current_hp = sh->spawn_hp;
            continue;
        }
        sh = toa_spawn(world, raid, TOA_AKKHA, NPC_SHADOW, wx(g_shadow_tiles[q][0]),
                       wy(g_shadow_tiles[q][1]), ROLE_SHADOW + 0, true, true);
        if (sh) {
            s->shadows[q] = sh->uid;
            act(world, sh, "Spawn");
        }
    }
    // One can die this time, in a quadrant no shadow has died in.
    int choices[4], n = 0;
    for (int q = 0; q < 4; q++) if (!(s->spent & (1u << q))) choices[n++] = q;
    s->killable = (int8_t)(n ? choices[raid_rand(world, n)] : -1);
    s->open = -1;
    s->told_immune = false;
    s->shadows_up = true;
    s->charge = 0;
    s->charge_hold = 0;
}

static int shadow_quadrant(const AkkhaState *s, RcNpcId uid) {
    for (int q = 0; q < 4; q++) if (s->shadows[q] == uid) return q;
    return -1;
}

static void tick_charge(RcWorld *world, ToaRaid *raid, AkkhaState *s) {
    if (s->slam_at && world->tick >= s->slam_at) {
        s->slam_at = 0;
        if (!world->player.is_dead && (s->slam_quadrants & (1u << player_quadrant(world))))
            heavy_hit(world, raid);
    }
    if (!s->shadows_up || s->phase != PHASE_FIGHT) return;
    if (s->charge_hold) {
        if (world->tick < s->charge_hold) return;
        s->charge_hold = 0;
        s->charge = 1;
        return;
    }
    if (++s->charge < CHARGE_FULL) return;
    // The slam: every living shadow's quadrant floods the tick after.
    s->slam_quadrants = 0;
    for (int q = 0; q < 4; q++) {
        RcNpc *sh = s->shadows[q] ? rc_npc_resolve(world, s->shadows[q]) : NULL;
        if (!sh || sh->is_dead) continue;
        act(world, sh, "Slam");
        s->slam_quadrants |= (uint8_t)(1u << q);
    }
    s->slam_at = world->tick + 1;
    s->charge_hold = world->tick + CHARGE_HOLD;
}

// ---------------------------------------------------------------------------
// The final stand.

static void begin_final(RcWorld *world, ToaRaid *raid, AkkhaState *s, RcNpc *a) {
    s->phase = PHASE_FINAL_INTRO;
    s->final_at = world->tick;
    raid_message(world, "<col=ff289d>Akkha makes his final stand!</col>");
    for (int q = 0; q < 4; q++) {
        RcNpc *sh = s->shadows[q] ? rc_npc_resolve(world, s->shadows[q]) : NULL;
        if (sh && !sh->is_dead) {
            act(world, sh, "Death");
            sh->current_hp = 0;
            sh->is_dead = true;
            sh->death_timer = 2;
        }
        s->shadows[q] = 0;
    }
    s->shadows_up = false;
    s->slam_at = 0;
    set_form(world, raid, a, NPC_ENRAGE_SPAWN);
    act(world, a, "Final");
    a->current_hp = 1;
    a->player_untargetable = true;
}

static void tick_final(RcWorld *world, ToaRaid *raid, AkkhaState *s, RcNpc *a) {
    RcTick e = s->final_at;
    if (world->tick == e + 2) {
        a->current_hp = s->max_hp * FINAL_HEAL_PCT / 100;
        set_form(world, raid, a, NPC_ENRAGE_INITIAL);
    }
    if (world->tick == e + 4) act(world, a, "Disappear");
    if (world->tick == e + 5) {
        // He on a random corner's shadow tile, shadows on the other three.
        s->corner = (int8_t)raid_rand(world, 4);
        for (int q = 0; q < 4; q++) {
            int x = g_shadow_tiles[q][0], y = g_shadow_tiles[q][1];
            if (q == s->corner) {
                a->x = wx(x);
                a->y = wy(y);
                set_form(world, raid, a, NPC_ENRAGE);
                a->player_untargetable = false;
                act(world, a, "Appear");
                continue;
            }
            RcNpc *sh = toa_spawn(world, raid, TOA_AKKHA, NPC_SHADOW_ENRAGE, wx(x), wy(y),
                                  ROLE_SHADOW, true, false);
            if (sh) {
                sh->player_untargetable = true;
                s->shadows[q] = sh->uid;
            }
        }
        s->phase = PHASE_FINAL;
        s->final_hits = 0;
        s->next_unstable = world->tick + 2;
    }
}

// He and a shadow trade corners after three hits.
static void swap_corner(RcWorld *world, AkkhaState *s, RcNpc *a) {
    int choices[4], n = 0;
    for (int q = 0; q < 4; q++) if (q != s->corner && s->shadows[q]) choices[n++] = q;
    if (!n) return;
    int q = choices[raid_rand(world, n)];
    RcNpc *sh = rc_npc_resolve(world, s->shadows[q]);
    act(world, a, "Disappear");
    a->x = wx(g_shadow_tiles[q][0]);
    a->y = wy(g_shadow_tiles[q][1]);
    if (sh) {
        sh->x = wx(g_shadow_tiles[s->corner][0]);
        sh->y = wy(g_shadow_tiles[s->corner][1]);
    }
    s->shadows[s->corner] = s->shadows[q];
    s->shadows[q] = 0;
    s->corner = (int8_t)q;
    s->final_hits = 0;
}

// ---------------------------------------------------------------------------
// The room's hooks.

static void akkha_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    AkkhaState *s = state_of(room);
    memset(s, 0, sizeof(*s));
    RcNpc *a = toa_spawn(world, raid, TOA_AKKHA, NPC_AKKHA_WAITING, wx(HOME_X), wy(HOME_Y),
                         ROLE_AKKHA, true, true);
    if (a) {
        a->player_untargetable = true;
        s->max_hp = a->spawn_hp;
    }
}

static void akkha_start(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    AkkhaState *s = state_of(room);
    RcNpc *a = akkha(world, room);
    if (!a) return;
    s->max_hp = a->spawn_hp;
    s->style = STYLE_MELEE;
    s->swings = 0;
    s->next_memory = false;
    s->killable = s->open = -1;
    set_form(world, raid, a, NPC_AKKHA_MELEE);
    a->player_untargetable = false;
    s->next_swing = world->tick + FIRST_SWING;
}

static void clear_room(RcWorld *world, ToaRoom *room, AkkhaState *s) {
    for (int i = 0; i < room->npc_count; i++) {
        if (room->npcs[i].role == ROLE_AKKHA) continue;
        if (rc_npc_resolve(world, room->npcs[i].uid)) rc_npc_remove(world, room->npcs[i].uid);
    }
    memset(s->orbs, 0, sizeof(s->orbs));
    memset(s->shadows, 0, sizeof(s->shadows));
}

static void akkha_tick(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    AkkhaState *s = state_of(room);
    if (!(room->flags & TOA_ROOM_STARTED) || (room->flags & TOA_ROOM_COMPLETE)) return;
    RcNpc *a = akkha(world, room);
    if (!a) return;
    if (s->phase == PHASE_DEAD) {
        if (world->tick < s->dead_at) return;
        clear_room(world, room, s);
        rc_npc_remove(world, a->uid);
        toa_complete_room(world, raid, TOA_AKKHA);
        return;
    }
    tick_orbs(world, raid, s);
    if (s->phase == PHASE_FINAL_INTRO) {
        tick_final(world, raid, s, a);
        return;
    }
    if (s->phase == PHASE_FINAL) {
        if (world->tick >= s->next_unstable) {
            unstable_wave(world, raid, s);
            s->next_unstable = world->tick + UNSTABLE_GAP;
        }
        return;
    }
    if (s->shadows_at && world->tick >= s->shadows_at) raise_shadows(world, raid, s);
    tick_charge(world, raid, s);
    tick_trail(world, raid, s);
    if (s->phase == PHASE_MEMORY) {
        tick_memory(world, raid, s, a);
        return;
    }
    // He walks to the raider's side in every style.
    const RcPlayer *p = &world->player;
    RcRouteTarget target = rc_route_target_rectangle(p->x, p->y, 1, 1, 1, 1, false, false);
    rc_npc_route_request(world, a, &target, RC_NPC_ROUTE_CHASE, false);
    if (world->tick < s->next_swing || p->is_dead) return;
    if (s->swings >= STYLE_SWINGS) special(world, raid, s, a);
    else swing(world, raid, s, a);
}

static void akkha_npc_hit(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role,
                          const RcPendingHit *hit, int damage) {
    AkkhaState *s = state_of(room);
    if (role == ROLE_SHADOW) {
        int q = shadow_quadrant(s, npc->uid);
        // Only this time's shadow can die; the rest take nothing.
        if (q != s->killable) npc->current_hp += damage;
        if (npc->current_hp > npc->spawn_hp) npc->current_hp = npc->spawn_hp;
        return;
    }
    if (role != ROLE_AKKHA || !hit) return;
    if (s->phase == PHASE_FINAL_INTRO || s->phase == PHASE_DEAD) {
        npc->current_hp += damage;
        if (npc->current_hp < 1) npc->current_hp = 1;
        return;
    }
    if (s->phase == PHASE_FINAL) {
        // Melee only: he prays magic and missiles.
        int style = hit->attack_style;
        bool melee = style == COMBAT_MELEE_STAB || style == COMBAT_MELEE_SLASH
            || style == COMBAT_MELEE_CRUSH;
        if (!melee) {
            npc->current_hp += damage;
            return;
        }
        if (npc->current_hp <= 0) {
            npc->current_hp = 1;
            act(world, npc, "Death");
            npc->player_untargetable = true;
            rc_combat_stop_actor(world, (RcCombatActorRef){RC_COMBAT_ACTOR_PLAYER, 0},
                                 RC_COMBAT_STATE_CANCELLED);
            for (int q = 0; q < 4; q++) {
                RcNpc *sh = s->shadows[q] ? rc_npc_resolve(world, s->shadows[q]) : NULL;
                if (sh) act(world, sh, "Death");
            }
            for (int i = 0; i < MAX_ORBS; i++) {
                if (s->orbs[i].uid && rc_npc_resolve(world, s->orbs[i].uid))
                    rc_npc_remove(world, s->orbs[i].uid);
                memset(&s->orbs[i], 0, sizeof(s->orbs[i]));
            }
            s->phase = PHASE_DEAD;
            s->dead_at = world->tick + 2;
            return;
        }
        if (damage > 0 && ++s->final_hits >= SWAP_HITS) swap_corner(world, s, npc);
        return;
    }
    // Every attack on him takes the hourglass a step back.
    if (s->shadows_up && s->charge > 0) s->charge--;
    // Guarded unless his middle stands in the quadrant of this time's dead
    // shadow; nothing while the next threshold's shadows come.
    bool guarded = s->shadows_at
        || (s->shadows_up && (s->open < 0
                              || quadrant(lx_of(npc->x) + 1, ly_of(npc->y) + 1) != s->open));
    if (guarded) {
        npc->current_hp += damage;
        if (!s->told_immune && s->shadows_up) {
            s->told_immune = true;
            raid_message(world, "<col=ff289d>Akkha is currently immune to your attacks, but his "
                                "shadows are still disrupted.</col>");
        }
        return;
    }
    // His hits stop on each threshold; the shadows come the tick after.
    if (s->thresholds < 4) {
        int line = s->max_hp * g_thresholds[s->thresholds] / 100;
        if (npc->current_hp <= line) {
            npc->current_hp = line;
            s->thresholds++;
            s->shadows_at = world->tick + 1;
            s->shadows_up = false;
            return;
        }
    }
    if (npc->current_hp <= 0) {
        npc->current_hp = 1;
        begin_final(world, raid, s, npc);
    }
}

static void akkha_npc_died(RcWorld *world, ToaRaid *raid, ToaRoom *room, RcNpc *npc, int role) {
    (void)raid;
    AkkhaState *s = state_of(room);
    if (role != ROLE_SHADOW) return;
    int q = shadow_quadrant(s, npc->uid);
    if (q < 0) return;
    act(world, npc, "Death");
    npc->death_timer = 2;
    // His quadrant is open while his middle stands in it.
    s->spent |= (uint8_t)(1u << q);
    s->open = (int8_t)q;
    s->shadows[q] = 0;
}

const ToaRoomOps toa_akkha_ops = {
    .enter = akkha_enter,
    .start = akkha_start,
    .tick = akkha_tick,
    .npc_hit = akkha_npc_hit,
    .npc_died = akkha_npc_died,
};
