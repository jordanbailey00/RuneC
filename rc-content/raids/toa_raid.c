#include "toa.h"
#include "raid_util.h"

#include "../content.h"
#include "../../rc-core/api.h"
#include "../../rc-core/combat.h"
#include "../../rc-core/combat_hit.h"
#include "../../rc-core/events.h"
#include "../../rc-core/dialogue.h"
#include "../../rc-core/interaction.h"
#include "../../rc-core/items.h"
#include "../../rc-core/objects.h"
#include "../../rc-core/skills.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Raid controller: the way in from the lobby, the Nexus and its doors, the
// rooms' starts and completions, the crystals and Osmumten between them,
// the raid level and its invocations, wipes and leaving. Room behaviour
// lives in the room modules (toa_crondis.c, ...).

static void toa_tick(RcWorld *world, void *ctx);

// Tiles and ids are the cache's (rev 241); room tiles are square-local.
enum {
    LOC_LOBBY_ENTRY = 46089,
    LOC_EXIT = 45128,              // the Nexus, Scabaras, Het, Apmeken
    LOC_EXIT_CRONDIS = 45453,
    LOC_EXIT_ZEBAK = 45543,
    LOC_EXIT_WARDENS = 45129,
    LOC_PATH_BARRIER = 45135,
    LOC_NONBLOCKING = 29733,       // invisible_type8_nonblocking
    LOC_DOOR_SCABARAS = 46155,     // open, then _unselected (+1), _closed (+2)
    LOC_DOOR_APMEKEN = 46158,
    LOC_DOOR_CRONDIS = 46161,
    LOC_DOOR_HET = 46164,
    LOC_DOOR_WARDENS = 46167,
    LOC_DOOR_WARDENS_OPEN = 46168,
    LOC_CONTINUE_CRONDIS = 45397,
    LOC_CONTINUE_SCABARAS = 45337,
    LOC_CONTINUE_HET = 45131,
    LOC_CONTINUE_APMEKEN = 45500,
    LOC_CRYSTAL_ZEBAK = 45506,
    LOC_CRYSTAL_KEPHRI = 45505,
    LOC_CRYSTAL_AKKHA = 45866,
    LOC_CRYSTAL_BABA = 45754,
    LOC_CRYSTAL_WARDENS = 45579,
    LOC_CRYSTAL_VAULT = 45138,     // toa_teleport_crystal_continue_wardens
    NPC_OSMUMTEN = 11689,          // the path bosses' form: Proceed (op 3)
    NPC_OSMUMTEN_VAULT = 11693,    // Leave (op 3)
    LOBBY_X = 3359,
    LOBBY_Y = 9113,
    NEXUS_ARRIVE_X = 30,
    NEXUS_ARRIVE_Y = 41,
    TRAVEL_DELAY = 3,              // Proceed and the crystals: the move at +3
    RESPAWN_DELAY = 5,
};

// The invocations at raid level 150 (struct params 1159 index, 1162 level).
// Chosen for the foundation: the raid-wide rules, path level 1 and one or
// two recorded variants per boss, keeping every boss at its base path tier
// (README section 2.3).
static const struct {
    uint8_t index;
    uint8_t level;
    const char *name;
} g_invocations[] = {
    {TOA_INV_PERSISTENCE, 10, "Persistence"},
    {TOA_INV_WALK_FOR_IT, 10, "Walk for It"},
    {TOA_INV_NEED_SOME_HELP, 15, "Need Some Help?"},
    {TOA_INV_PATHSEEKER, 15, "Pathseeker"},
    {TOA_INV_DEADLY_PRAYERS, 20, "Deadly Prayers"},
    {TOA_INV_OVERLY_DRAINING, 15, "Overly Draining"},
    {TOA_INV_LIVELY_LARVAE, 5, "Lively Larvae"},
    {TOA_INV_AERIAL_ASSAULT, 10, "Aerial Assault"},
    {TOA_INV_UPSET_STOMACH, 15, "Upset Stomach"},
    {TOA_INV_KEEP_BACK, 10, "Keep Back"},
    {TOA_INV_JUNGLE_JAPES, 5, "Jungle Japes"},
    {TOA_INV_BOULDERDASH, 10, "Boulderdash"},
    {TOA_INV_ANCIENT_HASTE, 10, "Ancient Haste"},
};
#define TOA_INVOCATION_COUNT ((int)(sizeof(g_invocations) / sizeof(g_invocations[0])))
#define TOA_ATTEMPTS 5             // Persistence
#define TOA_TIME_LIMIT_TICKS 4000  // Walk for It: 40:00

static const ToaRoomDef g_rooms[TOA_ROOM_COUNT] = {
    [TOA_NEXUS] = {"Nexus", 55, 80, 0, TOA_NO_PATH, false,
                   NEXUS_ARRIVE_X, NEXUS_ARRIVE_X, NEXUS_ARRIVE_Y, NEXUS_ARRIVE_Y},
    [TOA_CRONDIS] = {"Path of Crondis", 61, 82, 0, TOA_PATH_CRONDIS, false, 49, 50, 31, 33},
    [TOA_ZEBAK] = {"Zebak", 61, 84, 0, TOA_PATH_CRONDIS, true, 53, 55, 31, 33},
    [TOA_SCABARAS] = {"Path of Scabaras", 55, 82, 0, TOA_PATH_SCABARAS, false, 2, 3, 31, 33},
    [TOA_KEPHRI] = {"Kephri", 55, 84, 0, TOA_PATH_SCABARAS, true, 14, 15, 31, 33},
    [TOA_HET] = {"Path of Het", 57, 82, 0, TOA_PATH_HET, false, 49, 50, 31, 33},
    [TOA_AKKHA] = {"Akkha", 57, 84, 1, TOA_PATH_HET, true, 48, 50, 30, 32},
    [TOA_APMEKEN] = {"Path of Apmeken", 59, 82, 0, TOA_PATH_APMEKEN, false, 16, 17, 31, 33},
    [TOA_BABA] = {"Ba-Ba", 59, 84, 0, TOA_PATH_APMEKEN, true, 15, 17, 31, 33},
    [TOA_WARDENS] = {"The Wardens", 59, 80, 1, TOA_NO_PATH, true, 31, 33, 56, 57},
    [TOA_WARDENS_CORE] = {"The Wardens", 61, 80, 1, TOA_NO_PATH, true, 31, 33, 31, 33},
    [TOA_VAULT] = {"Tomb", 57, 80, 0, TOA_NO_PATH, false, 31, 33, 49, 50},
};

// Each path's Nexus door, its challenge room and that room's way on.
static const struct {
    int door;           // open; +1 unselected, +2 closed (Crondis has no
                        // unselected form)
    int challenge;      // ToaRoomId
    int boss;           // ToaRoomId
    int continue_loc;   // the challenge room's door to its boss
    int crystal;        // the boss room's way in
    int8_t crystal_x, crystal_y;  // where the crystal puts the raider
    int8_t osmumten_x, osmumten_y;
} g_paths[TOA_PATH_COUNT] = {
    [TOA_PATH_SCABARAS] = {LOC_DOOR_SCABARAS, TOA_SCABARAS, TOA_KEPHRI,
                           LOC_CONTINUE_SCABARAS, LOC_CRYSTAL_KEPHRI, 25, 32, 38, 32},
    [TOA_PATH_HET] = {LOC_DOOR_HET, TOA_HET, TOA_AKKHA, LOC_CONTINUE_HET,
                      LOC_CRYSTAL_AKKHA, 41, 32, 25, 31},
    [TOA_PATH_CRONDIS] = {LOC_DOOR_CRONDIS, TOA_CRONDIS, TOA_ZEBAK,
                          LOC_CONTINUE_CRONDIS, LOC_CRYSTAL_ZEBAK, 37, 32, 24, 32},
    [TOA_PATH_APMEKEN] = {LOC_DOOR_APMEKEN, TOA_APMEKEN, TOA_BABA,
                          LOC_CONTINUE_APMEKEN, LOC_CRYSTAL_BABA, 24, 32, 41, 32},
};

static const char *g_path_gods[TOA_PATH_COUNT] = {"Scabaras", "Het", "Crondis", "Apmeken"};

// ---------------------------------------------------------------------------
// Lookups and scaling.

ToaRaid *toa_raid(const RcWorld *world) {
    return rc_world_content_ctx(world, toa_tick);
}

const ToaRoomDef *toa_room_def(int room) {
    return room >= 0 && room < TOA_ROOM_COUNT ? &g_rooms[room] : NULL;
}

// The vault: Osmumten waits on (32, 23) to take the raider out.
static void vault_enter(RcWorld *world, ToaRaid *raid, ToaRoom *room) {
    (void)room;
    toa_spawn(world, raid, TOA_VAULT, NPC_OSMUMTEN_VAULT, toa_room_x(TOA_VAULT, 32),
              toa_room_y(TOA_VAULT, 23), 0, true, false);
}

static const ToaRoomOps g_vault_ops = {.enter = vault_enter};

const ToaRoomOps *toa_room_ops(int room) {
    switch (room) {
    case TOA_CRONDIS: return &toa_crondis_ops;
    case TOA_SCABARAS: return &toa_scabaras_ops;
    case TOA_KEPHRI: return &toa_kephri_ops;
    case TOA_HET: return &toa_het_ops;
    case TOA_AKKHA: return &toa_akkha_ops;
    case TOA_WARDENS: return &toa_wardens_ops;
    case TOA_WARDENS_CORE: return &toa_wardens_core_ops;
    case TOA_VAULT: return &g_vault_ops;
    case TOA_ZEBAK: return &toa_zebak_ops;
    case TOA_APMEKEN: return &toa_apmeken_ops;
    case TOA_BABA: return &toa_baba_ops;
    default: return NULL;
    }
}

int toa_room_index(const ToaRaid *raid, const ToaRoom *room) {
    return (int)(room - raid->rooms);
}

int toa_room_x(int room, int lx) { return g_rooms[room].mx * TOA_SQUARE + lx; }
int toa_room_y(int room, int ly) { return g_rooms[room].my * TOA_SQUARE + ly; }

int toa_room_at(int x, int y, int plane) {
    for (int i = 0; i < TOA_ROOM_COUNT; i++) {
        const ToaRoomDef *d = &g_rooms[i];
        if (x / TOA_SQUARE == d->mx && y / TOA_SQUARE == d->my && plane == d->plane)
            return i;
    }
    return -1;
}

bool toa_invocation(const ToaRaid *raid, int index) {
    return raid && index >= 1 && index <= 64
        && (raid->invocations >> (index - 1)) & 1u;
}

int toa_path_level(const ToaRaid *raid, int room) {
    const ToaRoomDef *d = toa_room_def(room);
    return raid && d && d->path != TOA_NO_PATH ? raid->path_level[d->path] : 0;
}

// Thousandths: every 5 raid levels add 2%.
int toa_raid_factor(const ToaRaid *raid) {
    return 1000 + (raid ? raid->raid_level : 0) / 5 * 20;
}

// Path level 1 adds 8%, each further level 5%.
static int path_factor(const ToaRaid *raid, int room) {
    int level = toa_path_level(raid, room);
    return level > 0 ? 1080 + (level - 1) * 50 : 1000;
}

// The raid factor (capped at +150%) times the path factor, as recorded
// (rsprox-analysis/toa/raid_4323.md).
int toa_damage_factor(const ToaRaid *raid, int room) {
    int raid_f = toa_raid_factor(raid);
    if (raid_f > 2500) raid_f = 2500;
    return raid_f * path_factor(raid, room) / 1000;
}

// Base x raid x path, rounded as the boss bar shows it: above 300 to the
// nearest 10, from 100 to 300 to the nearest 5.
int toa_hitpoints(const ToaRaid *raid, int room, int base) {
    long hp = (long)base * toa_raid_factor(raid) / 1000 * path_factor(raid, room) / 1000;
    if (hp > 300) hp = (hp + 5) / 10 * 10;
    else if (hp >= 100) hp = (hp + 2) / 5 * 5;
    return hp > 0 ? (int)hp : 1;
}

// A roll (level + 9) x (bonus + 64) scaled by `factor` thousandths, as a
// level: every Tombs NPC defends and attacks with its rolls times the raid
// factor.
static int scaled_level(int level, int factor) {
    int v = (level + 9) * factor / 1000 - 9;
    return v > 1 ? v : 1;
}

// The raid's levels and damage on the NPC's current form; `hitpoints` also
// sets its scaled pool.
static void scale_npc(RcWorld *world, ToaRaid *raid, int room, RcNpc *npc,
                      bool hitpoints) {
    const RcNpcDef *def = rc_npc_def_for_npc(world, npc);
    if (!def) return;
    RcNpcCombatOverride o;
    memset(&o, 0, sizeof(o));
    int raid_f = toa_raid_factor(raid);
    for (int i = 0; i < 6; i++) {
        if (i == 3) continue;
        o.stats[i] = def->stats[i] > 1 ? scaled_level(def->stats[i], raid_f)
                                       : def->stats[i];
    }
    if (hitpoints) {
        o.hitpoints = toa_hitpoints(raid, room, def->hitpoints);
        o.stats[3] = o.hitpoints;
    }
    o.max_hit = def->max_hit * toa_damage_factor(raid, room) / 1000;
    rc_npc_apply_combat_override(npc, &o);
}

void toa_rescale_form(RcWorld *world, ToaRaid *raid, int room, RcNpc *npc) {
    if (world && raid && npc) scale_npc(world, raid, room, npc, false);
}

RcNpc *toa_spawn(RcWorld *world, ToaRaid *raid, int room, int npc_id, int x,
                 int y, int role, bool scripted, bool scaled) {
    int def_idx = rc_npc_def_find(npc_id);
    if (def_idx < 0) return NULL;
    RcNpcSpawnConfig config = {.wander_range = 0};
    RcNpcSpawnResult r = rc_npc_spawn_ex(world, def_idx, x, y, g_rooms[room].plane,
                                         &config);
    if (r.status != RC_NPC_SPAWN_CREATED) return NULL;
    RcNpc *npc = &world->npcs[r.slot];
    npc->disable_wander = true;
    npc->owner_controlled = scripted;
    if (scaled) scale_npc(world, raid, room, npc, true);
    // A slot whose NPC is gone is reused: waves and jugs come and go.
    ToaRoom *rm = &raid->rooms[room];
    ToaRoomNpc *slot = NULL;
    for (int i = 0; i < rm->npc_count && !slot; i++)
        if (!rc_npc_resolve(world, rm->npcs[i].uid)) slot = &rm->npcs[i];
    if (!slot && rm->npc_count < TOA_ROOM_NPCS) slot = &rm->npcs[rm->npc_count++];
    if (slot) {
        slot->uid = npc->uid;
        slot->npc_id = (int16_t)npc_id;
        slot->role = (uint8_t)role;
    }
    return npc;
}

RcNpc *toa_room_npc(RcWorld *world, ToaRoom *room, int role) {
    for (int i = 0; i < room->npc_count; i++) {
        if (room->npcs[i].role != role) continue;
        RcNpc *npc = rc_npc_resolve(world, room->npcs[i].uid);
        if (npc && npc->active && !npc->is_dead) return npc;
    }
    return NULL;
}

int toa_room_npc_role(const ToaRoom *room, RcNpcId uid) {
    for (int i = 0; i < room->npc_count; i++)
        if (room->npcs[i].uid == uid) return room->npcs[i].role;
    return 0;
}

void toa_remove_room_npcs(RcWorld *world, ToaRoom *room) {
    for (int i = 0; i < room->npc_count; i++)
        if (rc_npc_resolve(world, room->npcs[i].uid))
            rc_npc_remove(world, room->npcs[i].uid);
    room->npc_count = 0;
}

int toa_add_hazard(ToaRaid *raid, const ToaHazard *hazard) {
    for (int i = 0; i < TOA_MAX_HAZARDS; i++) {
        if (raid->hazards[i].kind) continue;
        raid->hazards[i] = *hazard;
        return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Messages, times and travel.

void toa_format_duration(char *dst, int cap, RcTick ticks) {
    long seconds = (long)(ticks * 6 + 5) / 10;  // a tick is 0.6 s, rounded
    snprintf(dst, (size_t)cap, "%ld:%02ld", seconds / 60, seconds % 60);
}

static ToaRoom *room_of(ToaRaid *raid, int room) {
    return room >= 0 && room < TOA_ROOM_COUNT ? &raid->rooms[room] : NULL;
}

static void enter_room(RcWorld *world, ToaRaid *raid, int room) {
    raid->current_room = (uint8_t)room;
    ToaRoom *rm = room_of(raid, room);
    if (!rm || (rm->flags & TOA_ROOM_ENTERED)) return;
    rm->flags |= TOA_ROOM_ENTERED;
    const ToaRoomOps *ops = toa_room_ops(room);
    if (ops && ops->enter) ops->enter(world, raid, rm);
}

void toa_relocate(RcWorld *world, ToaRaid *raid, int x, int y, int plane) {
    if (!rc_world_relocate_player(world, x, y, plane)) return;
    int room = toa_room_at(x, y, plane);
    if (room >= 0) enter_room(world, raid, room);
}

void toa_land(RcWorld *world, ToaRaid *raid, int room) {
    const ToaRoomDef *d = &g_rooms[room];
    int lx = d->land_x0 + raid_rand(world, d->land_x1 - d->land_x0 + 1);
    int ly = d->land_y0 + raid_rand(world, d->land_y1 - d->land_y0 + 1);
    toa_relocate(world, raid, toa_room_x(room, lx), toa_room_y(room, ly), d->plane);
}

// The move a fade covers: TRAVEL_DELAY ticks after the click.
static void travel_later(ToaRaid *raid, RcWorld *world, int room, int x, int y,
                         int plane) {
    raid->travel_tick = world->tick + TRAVEL_DELAY;
    raid->travel_room = (uint8_t)room;
    raid->travel_x = (int16_t)x;
    raid->travel_y = (int16_t)y;
    raid->travel_plane = (int16_t)plane;
}

static void time_limit_line(RcWorld *world, bool started) {
    char limit[32];
    toa_format_duration(limit, sizeof(limit), TOA_TIME_LIMIT_TICKS);
    if (started)
        raid_message(world, "Overall time to beat: <col=ef1020>%s</col>. "
                     "The timer has started!", limit);
    else
        raid_message(world, "Overall time to beat: <col=ef1020>%s</col>. "
                     "The timer starts upon choosing your first path.", limit);
}

void toa_start_room(RcWorld *world, ToaRaid *raid, int room) {
    ToaRoom *rm = room_of(raid, room);
    if (!rm || (rm->flags & (TOA_ROOM_STARTED | TOA_ROOM_COMPLETE))) return;
    rm->flags |= TOA_ROOM_STARTED;
    rm->started_tick = world->tick;
    raid_message(world, "Challenge started: %s.", g_rooms[room].name);
    const ToaRoomOps *ops = toa_room_ops(room);
    if (ops && ops->start) ops->start(world, raid, rm);
}

void toa_complete_room(RcWorld *world, ToaRaid *raid, int room) {
    ToaRoom *rm = room_of(raid, room);
    if (!rm || !(rm->flags & TOA_ROOM_STARTED) || (rm->flags & TOA_ROOM_COMPLETE))
        return;
    rm->flags |= TOA_ROOM_COMPLETE;
    rm->completed_tick = world->tick;
    RcTick duration = world->tick - rm->started_tick;
    raid->room_ticks_total += duration;
    char d[32], t[32];
    toa_format_duration(d, sizeof(d), duration);
    toa_format_duration(t, sizeof(t), raid->room_ticks_total);
    raid_message(world, "Challenge complete: %s. Duration: <col=ef1020>%s</col>. "
                 "Total: <col=ef1020>%s</col>", g_rooms[room].name, d, t);
    const ToaRoomDef *def = &g_rooms[room];
    if (def->boss && def->path != TOA_NO_PATH) {
        raid->paths_done |= (uint8_t)(1u << def->path);
        // Osmumten comes to take the raider back to the Nexus.
        int ox = toa_room_x(room, g_paths[def->path].osmumten_x);
        int oy = toa_room_y(room, g_paths[def->path].osmumten_y);
        toa_spawn(world, raid, room, NPC_OSMUMTEN, ox, oy, 0, true, false);
        // Health, prayer, run and special refill after a boss.
        RcPlayer *p = &world->player;
        p->current_hp = p->max_hp;
        p->current_prayer_points = p->skills.base_level[SKILL_PRAYER] * 10;
        p->run_energy = 10000;
        p->special_energy = 10000;
    }
}

void toa_hand_over_room(RcWorld *world, ToaRaid *raid, int from, int to) {
    ToaRoom *a = room_of(raid, from), *b = room_of(raid, to);
    if (!a || !b) return;
    // One challenge across two squares: no line between them, the clock
    // from the first.
    a->flags |= TOA_ROOM_COMPLETE;
    a->completed_tick = world->tick;
    b->flags |= TOA_ROOM_STARTED;
    b->started_tick = a->started_tick;
    const ToaRoomOps *ops = toa_room_ops(to);
    if (ops && ops->start) ops->start(world, raid, b);
}

// ---------------------------------------------------------------------------
// The raid: entering, the Nexus, wipes and leaving.

static void reset_room(RcWorld *world, ToaRaid *raid, int room) {
    ToaRoom *rm = &raid->rooms[room];
    const ToaRoomOps *ops = toa_room_ops(room);
    if (ops && ops->reset) ops->reset(world, raid, rm);
    toa_remove_room_npcs(world, rm);
    // Revert every loc the room changed.
    for (int i = world->object_state_count - 1; i >= 0; i--) {
        const RcObjectState *s = &world->object_states[i];
        if (toa_room_at(s->x, s->y, s->plane) == room)
            rc_world_object_revert(world, s->placement_key);
    }
    for (int i = 0; i < TOA_MAX_HAZARDS; i++)
        if (raid->hazards[i].room == room) raid->hazards[i].kind = 0;
    memset(rm, 0, sizeof(*rm));
}

static void reset_raid(RcWorld *world, ToaRaid *raid) {
    for (int i = 0; i < TOA_ROOM_COUNT; i++)
        reset_room(world, raid, i);
    bool warned = raid->warned;
    void (*prev_hit)(RcWorld *, RcNpc *, const RcPendingHit *, int) =
        raid->prev_on_player_hit_npc;
    void (*prev_hit_player)(RcWorld *, const RcPendingHit *, int) =
        raid->prev_on_npc_hit_player;
    int (*prev_cost)(const RcWorld *, const RcPlayer *, const RcNpc *, int,
                     const char **) = raid->prev_special_energy_cost;
    memset(raid, 0, sizeof(*raid));
    raid->warned = warned;
    raid->prev_on_player_hit_npc = prev_hit;
    raid->prev_on_npc_hit_player = prev_hit_player;
    raid->prev_special_energy_cost = prev_cost;
}

// The Nexus doors as they stand: finished paths closed, the Wardens' open
// once all four are done.
static void update_nexus_doors(RcWorld *world, ToaRaid *raid) {
    for (int p = 0; p < TOA_PATH_COUNT; p++) {
        if (!(raid->paths_done & (1u << p))) continue;
        int door = g_paths[p].door;
        int x[1], y[1];
        if (raid_find_loc(door, toa_room_x(TOA_NEXUS, 0), toa_room_y(TOA_NEXUS, 0),
                          TOA_SQUARE, TOA_SQUARE, 0, x, y, NULL, 1) > 0
                && raid_loc_present(world, door, x[0], y[0], 0))
            raid_replace_loc(world, door, x[0], y[0], 0, door + 2);
    }
    if (raid->paths_done == (1u << TOA_PATH_COUNT) - 1) {
        int x[1], y[1];
        if (raid_find_loc(LOC_DOOR_WARDENS, toa_room_x(TOA_NEXUS, 0),
                          toa_room_y(TOA_NEXUS, 0), TOA_SQUARE, TOA_SQUARE, 0,
                          x, y, NULL, 1) > 0
                && raid_loc_present(world, LOC_DOOR_WARDENS, x[0], y[0], 0))
            raid_replace_loc(world, LOC_DOOR_WARDENS, x[0], y[0], 0,
                             LOC_DOOR_WARDENS_OPEN);
    }
}

// ---------------------------------------------------------------------------
// The Helpful Spirit: after the second and the fourth path, one claim of a
// bundle. The recorded sizes (rsprox-analysis/toa/nexus.md, 99 rolls): with
// Need Some Help? the restore bundle is 4 nectar, 4 tears, 1 ambrosia, 1 silk
// dressing and 1 blessed crystal scarab, the balance bundle 7 and the boost
// bundle 1-2 smelling salts and 1 liquid adrenaline. The balance bundle's mix
// and the plain tier's split are estimates. The Supplies bag is not built:
// the items go to the inventory.

enum {
    NPC_HELPFUL_SPIRIT = 11694,
    SPIRIT_X = 32, SPIRIT_Y = 41,
    ITEM_NECTAR = 27315, ITEM_SILK = 27323, ITEM_TEARS = 27327, ITEM_SCARAB = 27335,
    ITEM_ADRENALINE = 27339, ITEM_SALTS = 27343, ITEM_AMBROSIA = 27347,
};

static int paths_done_count(const ToaRaid *raid) {
    return __builtin_popcount(raid->paths_done);
}

static int spirit_stage(const ToaRaid *raid) {
    int n = paths_done_count(raid);
    return n >= 4 ? 2 : n >= 2 ? 1 : 0;
}

static void update_spirit(RcWorld *world, ToaRaid *raid) {
    int stage = spirit_stage(raid);
    ToaRoom *nexus = &raid->rooms[TOA_NEXUS];
    RcNpc *spirit = toa_room_npc(world, nexus, 1);
    bool wanted = stage && !(raid->spirit_claims & (1u << (stage - 1)));
    if (wanted && !spirit)
        toa_spawn(world, raid, TOA_NEXUS, NPC_HELPFUL_SPIRIT, toa_room_x(TOA_NEXUS, SPIRIT_X),
                  toa_room_y(TOA_NEXUS, SPIRIT_Y), 1, true, false);
    else if (!wanted && spirit)
        rc_npc_remove(world, spirit->uid);
}

static void give(RcWorld *world, int item, int n) {
    for (int i = 0; i < n; i++)
        if (rc_player_inventory_add(world, item, 1, 0).code != RC_ITEM_RESULT_OK) {
            raid_message(world, "You don't have enough inventory space for all of the supplies.");
            return;
        }
}

static void spirit_choice(RcWorld *world, int option, void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    int stage = raid ? spirit_stage(raid) : 0;
    if (!raid || !stage || option < 0 || option > 2) return;
    bool help = toa_invocation(raid, TOA_INV_NEED_SOME_HELP);
    switch (option) {
    case 0:   // restore
        give(world, ITEM_NECTAR, help ? 4 : 6);
        give(world, ITEM_TEARS, help ? 4 : 5);
        give(world, ITEM_AMBROSIA, help ? 1 : 2);
        give(world, ITEM_SILK, 1);
        give(world, ITEM_SCARAB, 1);
        break;
    case 1:   // balance
        give(world, ITEM_NECTAR, help ? 3 : 4);
        give(world, ITEM_TEARS, help ? 2 : 3);
        give(world, ITEM_SALTS, 1);
        give(world, ITEM_ADRENALINE, 1);
        break;
    case 2:   // boost
        give(world, ITEM_SALTS, help ? 1 + raid_rand(world, 2) : 2);
        give(world, ITEM_ADRENALINE, 1);
        break;
    }
    raid->spirit_claims |= (uint8_t)(1u << (stage - 1));
    update_spirit(world, raid);
}

static RcInteractionHandlerResult spirit_claim(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending, void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    static const char *const options[] = {"Restore (nectar, tears, ambrosia, silk, scarab)",
                                          "Balance (nectar, tears, salts, adrenaline)",
                                          "Boost (smelling salts, liquid adrenaline)"};
    rc_world_open_choice(world, "Which supplies will you take?", options, 3, spirit_choice, NULL);
    return rc_interaction_result_complete();
}

static void enter_nexus(RcWorld *world, ToaRaid *raid) {
    toa_land(world, raid, TOA_NEXUS);
    update_nexus_doors(world, raid);
    update_spirit(world, raid);
}

static void enter_raid(RcWorld *world, ToaRaid *raid) {
    reset_raid(world, raid);
    raid->in_raid = true;
    for (int i = 0; i < TOA_INVOCATION_COUNT; i++) {
        raid->invocations |= 1ull << (g_invocations[i].index - 1);
        raid->raid_level += g_invocations[i].level;
    }
    raid->attempts_left = toa_invocation(raid, TOA_INV_PERSISTENCE) ? TOA_ATTEMPTS : -1;
    int start_level = toa_invocation(raid, TOA_INV_PATHSEEKER) ? 1 : 0;
    for (int p = 0; p < TOA_PATH_COUNT; p++) raid->path_level[p] = (uint8_t)start_level;
    raid_message(world, "You enter the Tombs of Amascut...");
    enter_nexus(world, raid);
    // On the way in, Pathseeker's rumbling per path, then the time limit.
    if (start_level > 0)
        for (int p = 0; p < TOA_PATH_COUNT; p++)
            raid_message(world, "You hear a mysterious rumbling coming from the "
                         "Path of %s.", g_path_gods[p]);
    time_limit_line(world, false);
    world->player.run_energy = 10000;
}

// Ends the raid: its rooms and state reset.
static void end_raid(RcWorld *world, ToaRaid *raid) {
    reset_raid(world, raid);
    rc_world_close_choice(world);
}

static void leave_tombs(RcWorld *world, ToaRaid *raid) {
    end_raid(world, raid);
    rc_world_relocate_player(world, LOBBY_X, LOBBY_Y, 0);
}

// A wipe: with attempts left the room starts over from its way in; without,
// the raid is over.
static void wipe(RcWorld *world, ToaRaid *raid) {
    int room = raid->current_room;
    if (raid->attempts_left == 0) {
        raid_message(world, "Your party has run out of attempts.");
        leave_tombs(world, raid);
        return;
    }
    if (raid->attempts_left > 0) raid->attempts_left--;
    if (room != TOA_NEXUS && room != TOA_VAULT) reset_room(world, raid, room);
    raid->respawn_tick = world->tick + RESPAWN_DELAY;
}

static void respawn(RcWorld *world, ToaRaid *raid) {
    raid->respawn_tick = 0;
    int room = raid->current_room;
    const ToaRoomDef *d = &g_rooms[room];
    int lx = d->land_x0 + raid_rand(world, d->land_x1 - d->land_x0 + 1);
    int ly = d->land_y0 + raid_rand(world, d->land_y1 - d->land_y0 + 1);
    if (!rc_world_respawn_player(world, toa_room_x(room, lx), toa_room_y(room, ly),
                                 d->plane))
        return;
    raid->rooms[room].flags = 0;
    enter_room(world, raid, room);
    // Health, prayer, run and special refill after a wipe too.
    RcPlayer *p = &world->player;
    p->current_hp = p->max_hp;
    p->current_prayer_points = p->skills.base_level[SKILL_PRAYER] * 10;
    p->run_energy = 10000;
    p->special_energy = 10000;
}

// ---------------------------------------------------------------------------
// Interaction handlers.

static void enter_choice(RcWorld *world, int option, void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || option == 2) return;
    if (option == 1) raid->warned = true;
    enter_raid(world, raid);
}

static RcInteractionHandlerResult lobby_entry(RcWorld *world, RcPlayer *player,
                                              const RcPendingInteraction *pending,
                                              void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid) return rc_interaction_result_complete();
    if (raid->warned) {
        enter_raid(world, raid);
        return rc_interaction_result_complete();
    }
    raid_message(world, "You are about to enter the Tombs of Amascut which is "
                 "not a safe area.");
    static const char *const options[] = {
        "Yes.", "Yes, and don't ask again.", "No.",
    };
    rc_world_open_choice(world, "Are you sure you wish to enter?", options, 3,
                         enter_choice, NULL);
    return rc_interaction_result_complete();
}

static void abandon_choice(RcWorld *world, int option, void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || option != 0) return;
    raid_message(world, "You abandon the raid and leave the Tombs of Amascut.");
    leave_tombs(world, raid);
}

static RcInteractionHandlerResult exit_door(RcWorld *world, RcPlayer *player,
                                            const RcPendingInteraction *pending,
                                            void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) {
        if (raid) leave_tombs(world, raid);
        return rc_interaction_result_complete();
    }
    raid_message(world, "You are about to <col=ad2800>abandon the raid</col>. If "
                 "you do this, you <col=ad2800>will not</col> be able to return "
                 "to your current run.");
    static const char *const options[] = {
        "Yes, abandon the raid.", "No, I want to stay.",
    };
    rc_world_open_choice(world, "Abandon the raid?", options, 2, abandon_choice,
                         NULL);
    return rc_interaction_result_complete();
}

static int path_for_door(int loc_id) {
    for (int p = 0; p < TOA_PATH_COUNT; p++) {
        int door = g_paths[p].door;
        if (loc_id == door || loc_id == door + 1) return p;
    }
    return -1;
}

static RcInteractionHandlerResult nexus_door(RcWorld *world, RcPlayer *player,
                                             const RcPendingInteraction *pending,
                                             void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    int path = path_for_door((int)pending->target.definition_id);
    if (!raid || !raid->in_raid || path < 0 || (raid->paths_done & (1u << path)))
        return rc_interaction_result_complete();
    if (!raid->timer_start) {
        raid->timer_start = world->tick;
        time_limit_line(world, true);
    }
    toa_land(world, raid, g_paths[path].challenge);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult wardens_door(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending,
                                               void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (raid && raid->in_raid && raid->paths_done == (1u << TOA_PATH_COUNT) - 1)
        toa_land(world, raid, TOA_WARDENS);
    return rc_interaction_result_complete();
}

// A path barrier: the raider is moved two tiles through it, the way they
// face. The near barrier starts the challenge; the far one opens (becomes
// non-blocking) when it is complete.
static RcInteractionHandlerResult path_barrier(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending,
                                               void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    int bx = pending->target.tile_x, by = pending->target.tile_y;
    int room = toa_room_at(bx, by, player->plane);
    if (room < 0) return rc_interaction_result_complete();
    ToaRoom *rm = &raid->rooms[room];
    int dx = bx > player->x ? 2 : bx < player->x ? -2 : 0;
    int dy = dx == 0 ? (by > player->y ? 2 : -2) : 0;
    // The way in is the barrier on the side the raider came from: they
    // stand outside the started challenge.
    if (rm->flags & TOA_ROOM_COMPLETE) {
        rc_world_force_move_player(world, player->x + dx, player->y + dy);
        return rc_interaction_result_complete();
    }
    if (rm->flags & TOA_ROOM_STARTED) {
        raid_message(world, "The barrier is sealed until the challenge is complete.");
        return rc_interaction_result_complete();
    }
    if (!rc_world_force_move_player(world, player->x + dx, player->y + dy))
        return rc_interaction_result_complete();
    toa_start_room(world, raid, room);
    return rc_interaction_result_complete();
}

static int path_for_continue(int loc_id) {
    for (int p = 0; p < TOA_PATH_COUNT; p++)
        if (g_paths[p].continue_loc == loc_id) return p;
    return -1;
}

static RcInteractionHandlerResult continue_door(RcWorld *world, RcPlayer *player,
                                                const RcPendingInteraction *pending,
                                                void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    int path = path_for_continue((int)pending->target.definition_id);
    if (!raid || !raid->in_raid || path < 0) return rc_interaction_result_complete();
    if (!(raid->rooms[g_paths[path].challenge].flags & TOA_ROOM_COMPLETE))
        return rc_interaction_result_complete();
    toa_land(world, raid, g_paths[path].boss);
    return rc_interaction_result_complete();
}

static int path_for_crystal(int loc_id) {
    for (int p = 0; p < TOA_PATH_COUNT; p++)
        if (g_paths[p].crystal == loc_id) return p;
    return -1;
}

// A boss room's crystal: the raider is teleported into the arena and the
// room starts.
static RcInteractionHandlerResult boss_crystal(RcWorld *world, RcPlayer *player,
                                               const RcPendingInteraction *pending,
                                               void *ctx) {
    (void)player; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    int loc = (int)pending->target.definition_id;
    int room, x, y;
    if (loc == LOC_CRYSTAL_WARDENS) {
        room = TOA_WARDENS;
        x = 32;
        y = 46;
    } else {
        int path = path_for_crystal(loc);
        if (path < 0) return rc_interaction_result_complete();
        room = g_paths[path].boss;
        x = g_paths[path].crystal_x;
        y = g_paths[path].crystal_y;
    }
    if (raid->rooms[room].flags & TOA_ROOM_COMPLETE)
        return rc_interaction_result_complete();
    toa_relocate(world, raid, toa_room_x(room, x), toa_room_y(room, y),
                 g_rooms[room].plane);
    toa_start_room(world, raid, room);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult osmumten_proceed(RcWorld *world, RcPlayer *player,
                                                   const RcPendingInteraction *pending,
                                                   void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    const ToaRoomDef *n = &g_rooms[TOA_NEXUS];
    travel_later(raid, world, TOA_NEXUS, toa_room_x(TOA_NEXUS, n->land_x0),
                 toa_room_y(TOA_NEXUS, n->land_y0), n->plane);
    return rc_interaction_result_complete();
}

static RcInteractionHandlerResult vault_crystal(RcWorld *world, RcPlayer *player,
                                                const RcPendingInteraction *pending,
                                                void *ctx) {
    (void)player; (void)pending; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (!raid || !raid->in_raid) return rc_interaction_result_complete();
    const ToaRoomDef *v = &g_rooms[TOA_VAULT];
    int lx = v->land_x0 + raid_rand(world, v->land_x1 - v->land_x0 + 1);
    int ly = v->land_y0 + raid_rand(world, v->land_y1 - v->land_y0 + 1);
    travel_later(raid, world, TOA_VAULT, toa_room_x(TOA_VAULT, lx),
                 toa_room_y(TOA_VAULT, ly), v->plane);
    return rc_interaction_result_complete();
}

static void vault_leave_choice(RcWorld *world, int option, void *ctx) {
    (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (raid && option == 0) leave_tombs(world, raid);
}

static RcInteractionHandlerResult osmumten_leave(RcWorld *world, RcPlayer *player,
                                                 const RcPendingInteraction *pending,
                                                 void *ctx) {
    (void)player; (void)pending; (void)ctx;
    static const char *const options[] = {"Yes.", "No."};
    rc_world_open_choice(world, "Are you ready to leave the Tombs of Amascut?",
                         options, 2, vault_leave_choice, NULL);
    return rc_interaction_result_complete();
}

// ---------------------------------------------------------------------------
// Combat and events.

// Deadly Prayers: a fifth of each hit off Prayer, on the hit's tick.
static void deadly_prayers(RcWorld *world, const ToaRaid *raid, int damage) {
    if (damage < 5 || !toa_invocation(raid, TOA_INV_DEADLY_PRAYERS)) return;
    RcPlayer *p = &world->player;
    int pray = p->current_prayer_points - damage / 5 * 10;
    p->current_prayer_points = pray > 0 ? pray : 0;
}

void toa_hit_player(RcWorld *world, ToaRaid *raid, int damage) {
    RcPlayer *p = &world->player;
    if (damage <= 0 || p->is_dead) return;
    rc_combat_damage_player(world, damage, 0, COMBAT_NONE, RC_HIT_SOURCE_STATUS);
    deadly_prayers(world, raid, damage);
}

static void tick_hazards(RcWorld *world, ToaRaid *raid) {
    RcPlayer *p = &world->player;
    for (int i = 0; i < TOA_MAX_HAZARDS; i++) {
        ToaHazard *h = &raid->hazards[i];
        if (!h->kind) continue;
        bool live = world->tick >= h->land_tick
            && (h->kind == TOA_HAZARD_STRIKE ? world->tick == h->land_tick
                                             : world->tick <= h->expire_tick);
        if (live && !p->is_dead && p->plane == h->plane
                && raid_chebyshev(h->x - h->radius, h->y - h->radius,
                                  2 * h->radius + 1, p->x, p->y, 1) == 0) {
            int damage = h->min + raid_rand(world, h->max - h->min + 1);
            toa_hit_player(world, raid, damage);
            const ToaRoomOps *ops = toa_room_ops(h->room);
            if (ops && ops->hazard_hit)
                ops->hazard_hit(world, raid, &raid->rooms[h->room], h, damage);
        }
        if ((h->kind == TOA_HAZARD_STRIKE && world->tick >= h->land_tick)
                || (h->kind == TOA_HAZARD_POOL && world->tick >= h->expire_tick))
            h->kind = 0;
    }
}

static ToaRoom *room_for_npc(ToaRaid *raid, RcNpcId uid, int *room_out, int *role) {
    for (int r = 0; r < TOA_ROOM_COUNT; r++) {
        ToaRoom *rm = &raid->rooms[r];
        for (int i = 0; i < rm->npc_count; i++) {
            if (rm->npcs[i].uid != uid) continue;
            if (room_out) *room_out = r;
            if (role) *role = rm->npcs[i].role;
            return rm;
        }
    }
    return NULL;
}

static void on_player_died(RcWorld *world, int evt, const void *payload,
                           void *ctx) {
    (void)evt; (void)payload; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    if (raid && raid->in_raid) wipe(world, raid);
}

static void on_npc_died(RcWorld *world, int evt, const void *payload, void *ctx) {
    (void)evt; (void)ctx;
    ToaRaid *raid = toa_raid(world);
    const RcPayloadNpcEvent *e = payload;
    if (!raid || !raid->in_raid || !e) return;
    int room = -1, role = 0;
    ToaRoom *rm = room_for_npc(raid, e->npc_id, &room, &role);
    const ToaRoomOps *ops = rm ? toa_room_ops(room) : NULL;
    RcNpc *npc = rc_npc_resolve(world, e->npc_id);
    if (npc && ops && ops->npc_died) ops->npc_died(world, raid, rm, npc, role);
}

static void on_player_hit_npc(RcWorld *world, RcNpc *npc, const RcPendingHit *hit,
                              int damage) {
    ToaRaid *raid = toa_raid(world);
    int room = -1, role = 0;
    ToaRoom *rm = raid && raid->in_raid && npc
        ? room_for_npc(raid, npc->uid, &room, &role) : NULL;
    if (!rm) {
        if (raid && raid->prev_on_player_hit_npc)
            raid->prev_on_player_hit_npc(world, npc, hit, damage);
        return;
    }
    const ToaRoomOps *ops = toa_room_ops(room);
    if (ops && ops->npc_hit) ops->npc_hit(world, raid, rm, npc, role, hit, damage);
}

static void on_npc_hit_player(RcWorld *world, const RcPendingHit *hit, int damage) {
    ToaRaid *raid = toa_raid(world);
    int room = -1, role = 0;
    ToaRoom *rm = raid && raid->in_raid && hit && hit->source_idx >= 0
        ? room_for_npc(raid, (RcNpcId)hit->source_idx, &room, &role) : NULL;
    if (!rm) {
        if (raid && raid->prev_on_npc_hit_player)
            raid->prev_on_npc_hit_player(world, hit, damage);
        return;
    }
    deadly_prayers(world, raid, damage);
    RcNpc *npc = rc_npc_resolve(world, hit->source_idx);
    const ToaRoomOps *ops = toa_room_ops(room);
    if (npc && ops && ops->hit_player)
        ops->hit_player(world, raid, rm, npc, role, hit, damage);
}

// Overly Draining: every special attack takes the whole bar.
static int special_energy_cost(const RcWorld *world, const RcPlayer *player,
                               const RcNpc *target, int weapon_id,
                               const char **failure_reason) {
    const ToaRaid *raid = toa_raid(world);
    int cost = raid && raid->prev_special_energy_cost
        ? raid->prev_special_energy_cost(world, player, target, weapon_id,
                                         failure_reason)
        : -1;
    if (cost < 0 || !raid || !raid->in_raid
            || !toa_invocation(raid, TOA_INV_OVERLY_DRAINING)
            || toa_room_at(player->x, player->y, player->plane) < 0)
        return cost;
    return 10000;
}

// ---------------------------------------------------------------------------
// The tick and registration.

static void toa_tick(RcWorld *world, void *ctx) {
    ToaRaid *raid = ctx;
    if (!raid->in_raid) return;
    RcPlayer *p = &world->player;
    if (raid->respawn_tick && world->tick >= raid->respawn_tick && p->is_dead)
        respawn(world, raid);
    if (raid->travel_tick && world->tick >= raid->travel_tick) {
        raid->travel_tick = 0;
        toa_relocate(world, raid, raid->travel_x, raid->travel_y, raid->travel_plane);
        if (raid->travel_room == TOA_NEXUS) {
            update_nexus_doors(world, raid);
            update_spirit(world, raid);
        }
    }
    // Leaving the Tombs' squares by any other means ends the raid.
    int here = toa_room_at(p->x, p->y, p->plane);
    if (!p->is_dead && here < 0) {
        end_raid(world, raid);
        return;
    }
    if (here >= 0 && here != raid->current_room) enter_room(world, raid, here);
    ToaRoom *rm = &raid->rooms[raid->current_room];
    const ToaRoomOps *ops = toa_room_ops(raid->current_room);
    if (ops && ops->tick && (rm->flags & TOA_ROOM_ENTERED)) ops->tick(world, raid, rm);
    tick_hazards(world, raid);
}

static void release_raid(void *ctx) {
    free(ctx);
}

int rc_content_tombs_of_amascut_register(RcWorld *world) {
    if (!world) return 0;
    ToaRaid *raid = calloc(1, sizeof(*raid));
    if (!raid) return 0;
    if (!rc_world_add_content_tick(world, toa_tick, raid, release_raid)) {
        free(raid);
        return 0;
    }
    RcCombatContentHooks hooks = world->combat_hooks;
    raid->prev_on_player_hit_npc = hooks.on_player_hit_npc;
    raid->prev_on_npc_hit_player = hooks.on_npc_hit_player;
    raid->prev_special_energy_cost = hooks.player_special_energy_cost;
    hooks.on_player_hit_npc = on_player_hit_npc;
    hooks.on_npc_hit_player = on_npc_hit_player;
    hooks.player_special_energy_cost = special_energy_cost;
    rc_combat_register_content_hooks(world, &hooks);
    int ok = rc_event_subscribe(world, RC_EVT_PLAYER_DIED, on_player_died, NULL) >= 0
        && rc_event_subscribe(world, RC_EVT_NPC_DIED, on_npc_died, NULL) >= 0;
    ok &= raid_register_object(world, LOC_LOBBY_ENTRY, 0, lobby_entry);
    static const int exits[] = {LOC_EXIT, LOC_EXIT_CRONDIS, LOC_EXIT_ZEBAK,
                                LOC_EXIT_WARDENS};
    for (int i = 0; i < 4; i++) ok &= raid_register_object(world, exits[i], 0, exit_door);
    for (int p = 0; p < TOA_PATH_COUNT; p++) {
        int door = g_paths[p].door;
        for (int op = 0; op < 2; op++) {
            ok &= raid_register_object(world, door, op, nexus_door);
            if (door != LOC_DOOR_CRONDIS)
                ok &= raid_register_object(world, door + 1, op, nexus_door);
            ok &= raid_register_object(world, g_paths[p].continue_loc, op, continue_door);
            ok &= raid_register_object(world, g_paths[p].crystal, op, boss_crystal);
        }
    }
    for (int op = 0; op < 2; op++) {
        ok &= raid_register_object(world, LOC_DOOR_WARDENS_OPEN, op, wardens_door);
        ok &= raid_register_object(world, LOC_PATH_BARRIER, op, path_barrier);
    }
    ok &= raid_register_object(world, LOC_CRYSTAL_WARDENS, 0, boss_crystal);
    // Inside the fallen Warden's 5x5: used from 3 tiles.
    ok &= raid_register_object_approach(world, LOC_CRYSTAL_VAULT, 0, 3, vault_crystal);
    ok &= raid_register_npc(world, NPC_OSMUMTEN, 2, osmumten_proceed);
    ok &= raid_register_npc(world, NPC_OSMUMTEN_VAULT, 2, osmumten_leave);
    ok &= raid_register_npc(world, NPC_HELPFUL_SPIRIT, 0, spirit_claim);
    ok &= toa_crondis_register(world);
    ok &= toa_zebak_register(world);
    ok &= toa_apmeken_register(world);
    ok &= toa_scabaras_register(world);
    ok &= toa_het_register(world);
    return ok;
}
