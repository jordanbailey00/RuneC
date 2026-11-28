#ifndef RC_CONTENT_RAID_UTIL_H
#define RC_CONTENT_RAID_UTIL_H

// Helpers every raid module shares: game messages, tiles, runtime locs and
// interaction registration. Raid-specific rules stay in the raid's own files
// (cox_*.c, toa_*.c).

#include "../../rc-core/interaction.h"
#include "../../rc-core/npc.h"
#include "../../rc-core/types.h"

#include <stdbool.h>
#include <stdint.h>

struct RcWorld;

// A game message to the player.
void raid_message(struct RcWorld *world, const char *fmt, ...);

// Whether a tile can be walked on now: the live map where it is loaded
// (runtime locs block there), else the cache's collision.
bool raid_tile_walkable(const struct RcWorld *world, int x, int y, int plane);

// Chebyshev distance between two square footprints (0 = touching/overlap).
int raid_chebyshev(int ax, int ay, int aw, int bx, int by, int bw);
// From an NPC's footprint to the player's tile.
int raid_player_distance(const struct RcWorld *world, const RcNpc *npc);
// Uniform in [0, bound) from the world's RNG; 0 for bound <= 1.
int raid_rand(struct RcWorld *world, int bound);

// Cache placements of `loc_id` in a rectangle; returns how many there are
// and fills up to `max` of their tiles and rotations.
int raid_find_loc(int loc_id, int x, int y, int width, int height, int plane,
                  int *out_x, int *out_y, int *out_rotation, int max);
// Runtime loc changes. add spawns a loc; remove deletes a cache loc or
// reverts a spawned one; replace swaps either for another id.
int raid_add_loc(struct RcWorld *world, int loc_id, int type, int rotation,
                 int x, int y, int plane, uint64_t *out_key);
int raid_remove_loc(struct RcWorld *world, int loc_id, int x, int y, int plane);
int raid_replace_loc(struct RcWorld *world, int loc_id, int x, int y,
                     int plane, int replacement_id);
// Whether `loc_id` stands on the tile now: a live map placement or a
// runtime spawn/replacement.
bool raid_loc_present(const struct RcWorld *world, int loc_id, int x, int y,
                      int plane);

// Interaction handlers for a definition and a 0-based option.
int raid_register_object(struct RcWorld *world, int obj_id, int option,
                         RcInteractionHandlerFn fn);
// An approach op: the handler runs from `range` tiles with line of sight.
int raid_register_object_approach(struct RcWorld *world, int obj_id, int option,
                                  int range, RcInteractionHandlerFn fn);
int raid_register_npc(struct RcWorld *world, int npc_id, int option,
                      RcInteractionHandlerFn fn);
int raid_register_item_on_object(struct RcWorld *world, int item_id,
                                 int obj_id, RcInteractionHandlerFn fn);
int raid_register_item_on_npc(struct RcWorld *world, int item_id, int npc_id,
                              RcInteractionHandlerFn fn);
int raid_register_item(struct RcWorld *world, int item_id, int option,
                       RcInteractionHandlerFn fn);
int raid_register_item_on_item(struct RcWorld *world, int item_id,
                               int target_id, RcInteractionHandlerFn fn);

int raid_inventory_count(const RcPlayer *p, int item_id);

#endif
