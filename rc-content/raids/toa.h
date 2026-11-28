#ifndef RC_CONTENT_TOA_H
#define RC_CONTENT_TOA_H

// Tombs of Amascut. RuneC raids are solo and RuneC has no dynamic
// instances, so every room is its cache map square, played in place: the
// Nexus, four paths of a challenge room and a boss, the Wardens' two rooms
// and the vault. The raid runs at one raid level, 150, from a fixed set of
// invocations (toa_raid.c). Mechanics, sources and the values chosen where
// sources conflict: rc-content/README.md section 2.3.

#include "../../rc-core/npc.h"
#include "../../rc-core/types.h"

#include <stdbool.h>
#include <stdint.h>

struct RcWorld;

#define TOA_ROOM_NPCS 96
#define TOA_MAX_HAZARDS 64
#define TOA_SQUARE 64

typedef enum {
    TOA_NEXUS = 0,
    TOA_CRONDIS,
    TOA_ZEBAK,
    TOA_SCABARAS,
    TOA_KEPHRI,
    TOA_HET,
    TOA_AKKHA,
    TOA_APMEKEN,
    TOA_BABA,
    TOA_WARDENS,       // the obelisk (phase 1), m59_80 plane 1
    TOA_WARDENS_CORE,  // phases 2 and 3, m61_80 plane 1
    TOA_VAULT,
    TOA_ROOM_COUNT,
} ToaRoomId;

// In the order Pathseeker announces them on the way in.
typedef enum {
    TOA_PATH_SCABARAS = 0,
    TOA_PATH_HET,
    TOA_PATH_CRONDIS,
    TOA_PATH_APMEKEN,
    TOA_PATH_COUNT,
    TOA_NO_PATH = 0xFF,
} ToaPath;

// Invocation indices (the cache's struct param 1159), for toa_invocation().
enum {
    TOA_INV_TRY_AGAIN = 1,
    TOA_INV_PERSISTENCE = 2,
    TOA_INV_SOFTCORE_RUN = 3,
    TOA_INV_HARDCORE_RUN = 4,
    TOA_INV_WALK_FOR_IT = 5,
    TOA_INV_NEED_SOME_HELP = 9,
    TOA_INV_WALK_THE_PATH = 12,
    TOA_INV_PATHSEEKER = 13,
    TOA_INV_QUIET_PRAYERS = 16,
    TOA_INV_DEADLY_PRAYERS = 17,
    TOA_INV_ON_A_DIET = 18,
    TOA_INV_DEHYDRATION = 19,
    TOA_INV_OVERLY_DRAINING = 20,
    TOA_INV_LIVELY_LARVAE = 21,
    TOA_INV_AERIAL_ASSAULT = 25,
    TOA_INV_UPSET_STOMACH = 29,
    TOA_INV_KEEP_BACK = 31,
    TOA_INV_JUNGLE_JAPES = 36,
    TOA_INV_BOULDERDASH = 38,
    TOA_INV_ANCIENT_HASTE = 39,
};

typedef struct {
    const char *name;     // as the "Challenge started: <name>." line says it
    uint8_t mx, my;       // map square
    uint8_t plane;        // gameplay plane of the room's floor
    uint8_t path;         // ToaPath, or TOA_NO_PATH
    bool boss;
    // Where the way in lands: a random tile of this square-local patch.
    int8_t land_x0, land_x1, land_y0, land_y1;
} ToaRoomDef;

enum {
    TOA_ROOM_ENTERED = 1u << 0,
    TOA_ROOM_STARTED = 1u << 1,   // "Challenge started"
    TOA_ROOM_COMPLETE = 1u << 2,  // "Challenge complete"
    TOA_ROOM_SPAWNED = 1u << 3,   // its NPCs and locs placed this attempt
};

typedef struct {
    RcNpcId uid;
    int16_t npc_id;
    uint8_t role;
} ToaRoomNpc;

typedef struct {
    uint8_t flags;              // TOA_ROOM_*
    RcTick started_tick;
    RcTick completed_tick;
    ToaRoomNpc npcs[TOA_ROOM_NPCS];
    uint8_t npc_count;
    // Room-specific state: each room module casts this to its own struct
    // (TOA_STATE_FITS checks the size).
    _Alignas(8) uint8_t state[4096];
} ToaRoom;

#define TOA_ROOM_STATE(type, room) ((type *)(room)->state)
#define TOA_STATE_FITS(type) \
    _Static_assert(sizeof(type) <= sizeof(((ToaRoom *)0)->state), \
                   #type " exceeds the room state")

// A timed strike or pool on the floor (spears, beams, acid, rubble).
enum {
    TOA_HAZARD_STRIKE = 1,   // lands once at land_tick
    TOA_HAZARD_POOL = 2,     // damages each tick from land_tick to expire_tick
};

typedef struct {
    uint8_t kind;            // TOA_HAZARD_*, 0 = free slot
    uint8_t radius;          // Chebyshev: 0 = the tile, 1 = 3x3, 2 = 5x5
    uint8_t room;            // ToaRoomId whose module the hit reports to
    uint8_t tag;             // the room's own label for it
    int16_t x, y, plane;
    RcTick land_tick, expire_tick;
    uint16_t min, max;       // damage, already scaled
    RcNpcId source;
} ToaHazard;

typedef struct ToaRaid ToaRaid;

typedef struct {
    // The room is entered (first arrival this attempt).
    void (*enter)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room);
    // "Challenge started": the crossing or the crystal.
    void (*start)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room);
    void (*tick)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room);
    // The room is reset for another attempt (after a wipe) or the raid ends:
    // remove what the room spawned.
    void (*reset)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room);
    void (*npc_died)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room,
                     RcNpc *npc, int role);
    void (*npc_hit)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room,
                    RcNpc *npc, int role, const RcPendingHit *hit,
                    int damage);
    void (*hit_player)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room,
                       RcNpc *npc, int role, const RcPendingHit *hit,
                       int damage);
    // A hazard of this room hit the player.
    void (*hazard_hit)(struct RcWorld *world, ToaRaid *raid, ToaRoom *room,
                       const ToaHazard *hazard, int damage);
} ToaRoomOps;

struct ToaRaid {
    bool in_raid;
    bool warned;               // "Yes, and don't ask again." at the entry
    int raid_level;            // the invocations' sum
    uint64_t invocations;      // bit (index - 1) per active invocation
    uint8_t path_level[TOA_PATH_COUNT];
    uint8_t paths_done;        // bit per ToaPath
    uint8_t current_room;      // ToaRoomId the player is in
    int8_t attempts_left;      // -1 unlimited
    RcTick timer_start;        // the first path chosen (0 = not yet)
    RcTick room_ticks_total;   // the challenges' durations so far
    RcTick respawn_tick;
    uint8_t spirit_claims;     // the Helpful Spirit: bit 0 after two paths, 1 after four
    ToaRoom rooms[TOA_ROOM_COUNT];
    ToaHazard hazards[TOA_MAX_HAZARDS];
    // Delayed travel (fades): where and when.
    RcTick travel_tick;
    int16_t travel_x, travel_y, travel_plane;
    uint8_t travel_room;
    // Combat hooks this module wraps (called through for other NPCs).
    void (*prev_on_player_hit_npc)(struct RcWorld *, RcNpc *,
                                   const RcPendingHit *, int);
    void (*prev_on_npc_hit_player)(struct RcWorld *, const RcPendingHit *, int);
    int (*prev_special_energy_cost)(const struct RcWorld *, const RcPlayer *,
                                    const RcNpc *, int, const char **);
};

// toa_raid.c
ToaRaid *toa_raid(const struct RcWorld *world);
const ToaRoomDef *toa_room_def(int room);
const ToaRoomOps *toa_room_ops(int room);
int toa_room_index(const ToaRaid *raid, const ToaRoom *room);
// The room a tile is in (plane included), or -1.
int toa_room_at(int x, int y, int plane);
int toa_room_x(int room, int lx);   // square-local to world
int toa_room_y(int room, int ly);
bool toa_invocation(const ToaRaid *raid, int index);
// Path level of the path a room belongs to (0 outside a path).
int toa_path_level(const ToaRaid *raid, int room);
// The raid's scaling: hitpoints, damage and defence/accuracy, in thousandths.
int toa_raid_factor(const ToaRaid *raid);                 // 1 + RL/5 * 2%
int toa_damage_factor(const ToaRaid *raid, int room);     // min(raid, 2.5) x path
int toa_hitpoints(const ToaRaid *raid, int room, int base);
// Spawns a room NPC; `scaled` applies the raid's hitpoints, defence,
// accuracy and damage to its cache stats.
RcNpc *toa_spawn(struct RcWorld *world, ToaRaid *raid, int room, int npc_id,
                 int x, int y, int role, bool scripted, bool scaled);
// After a form change: the raid's levels and damage on the new form, its
// hitpoints kept.
void toa_rescale_form(struct RcWorld *world, ToaRaid *raid, int room, RcNpc *npc);
RcNpc *toa_room_npc(struct RcWorld *world, ToaRoom *room, int role);
int toa_room_npc_role(const ToaRoom *room, RcNpcId uid);
void toa_remove_room_npcs(struct RcWorld *world, ToaRoom *room);
int toa_add_hazard(ToaRaid *raid, const ToaHazard *hazard);
// "Challenge started: <room>." (paths on their crossing, bosses on their
// crystal).
void toa_start_room(struct RcWorld *world, ToaRaid *raid, int room);
// "Challenge complete: <room>. Duration: D. Total: T"; a boss's Osmumten
// comes and a path's exit opens in the room module.
void toa_complete_room(struct RcWorld *world, ToaRaid *raid, int room);
// One challenge carried into another square (the Wardens): `from` completes
// silently and `to` starts on its clock.
void toa_hand_over_room(struct RcWorld *world, ToaRaid *raid, int from, int to);
// Moves the player to a random tile of a room's landing patch.
void toa_land(struct RcWorld *world, ToaRaid *raid, int room);
// Moves the player now, entering whatever room the tile is in.
void toa_relocate(struct RcWorld *world, ToaRaid *raid, int x, int y, int plane);
// A typeless hit on the player from the room (no accuracy roll).
void toa_hit_player(struct RcWorld *world, ToaRaid *raid, int damage);
// Duration text: m:ss, as the raid's messages print it without precise
// timing.
void toa_format_duration(char *dst, int cap, RcTick ticks);

// Room modules.
extern const ToaRoomOps toa_crondis_ops, toa_zebak_ops, toa_apmeken_ops,
    toa_baba_ops, toa_scabaras_ops, toa_kephri_ops, toa_het_ops, toa_akkha_ops,
    toa_wardens_ops, toa_wardens_core_ops;
int toa_crondis_register(struct RcWorld *world);
int toa_zebak_register(struct RcWorld *world);
int toa_apmeken_register(struct RcWorld *world);
int toa_scabaras_register(struct RcWorld *world);
int toa_het_register(struct RcWorld *world);
// Phase 2's end: the raider to the Wardens' core room and phase 3 there.
void toa_wardens_core_begin(struct RcWorld *world, ToaRaid *raid, bool elidinis_survived);

#endif
