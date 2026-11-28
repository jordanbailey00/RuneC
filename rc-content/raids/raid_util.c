#include "raid_util.h"

#include "../../rc-core/api.h"
#include "../../rc-core/collision.h"
#include "../../rc-core/coordinates.h"
#include "../../rc-core/objects.h"
#include "../../rc-core/object_runtime.h"
#include "../../rc-core/pathfinding.h"
#include "../../rc-core/rng.h"

#include <stdarg.h>
#include <stdio.h>

void raid_message(RcWorld *world, const char *fmt, ...) {
    char text[RC_INTERACTION_RESULT_MESSAGE_LEN];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    rc_interaction_publish_message(&world->player, text);
}

// The cache's collision, loaded or not; runtime locs (gates, crystals,
// spawned rocks) are not in it.
static bool static_walkable(int x, int y, int plane) {
    int found = 0;
    uint32_t flags = rc_collision_flags_at(x, y, plane, &found);
    return found && !(flags & (COL_BLOCK_WALK | COL_LOC));
}

bool raid_tile_walkable(const RcWorld *world, int x, int y, int plane) {
    if (world && rc_map_tile_loaded(&world->map, x, y, plane))
        return !(rc_get_flags(&world->map, x, y, plane) & (COL_BLOCK_WALK | COL_LOC));
    return static_walkable(x, y, plane);
}

int raid_chebyshev(int ax, int ay, int aw, int bx, int by, int bw) {
    int dx = bx > ax + aw - 1 ? bx - (ax + aw - 1)
           : ax > bx + bw - 1 ? ax - (bx + bw - 1) : 0;
    int dy = by > ay + aw - 1 ? by - (ay + aw - 1)
           : ay > by + bw - 1 ? ay - (by + bw - 1) : 0;
    return dx > dy ? dx : dy;
}

int raid_player_distance(const RcWorld *world, const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(world, npc);
    int size = def && def->size > 0 ? def->size : 1;
    return raid_chebyshev(npc->x, npc->y, size, world->player.x,
                          world->player.y, 1);
}

int raid_rand(RcWorld *world, int bound) {
    return bound > 1 ? (int)rc_rng_bounded(&world->rng_state, (uint32_t)bound) : 0;
}

int raid_find_loc(int loc_id, int x, int y, int width, int height, int plane,
                  int *out_x, int *out_y, int *out_rotation, int max) {
    int found = 0;
    for (int my = y / 64; my <= (y + height - 1) / 64; my++) {
        for (int mx = x / 64; mx <= (x + width - 1) / 64; mx++) {
            uint16_t ms;
            if (!rc_world_to_mapsquare(mx * 64, my * 64, &ms, NULL, NULL))
                continue;
            int count = 0;
            const RcObjectPlacement *rows = rc_object_region_placements(ms, &count);
            for (int i = 0; rows && i < count; i++) {
                const RcObjectPlacement *p = &rows[i];
                if ((int)p->obj_id != loc_id || p->plane != plane
                        || p->x < x || p->x >= x + width
                        || p->y < y || p->y >= y + height)
                    continue;
                if (found < max) {
                    if (out_x) out_x[found] = p->x;
                    if (out_y) out_y[found] = p->y;
                    if (out_rotation) out_rotation[found] = p->rotation;
                }
                found++;
            }
        }
    }
    return found;
}

int raid_add_loc(RcWorld *world, int loc_id, int type, int rotation,
                 int x, int y, int plane, uint64_t *out_key) {
    uint16_t ms;
    if (!rc_world_to_mapsquare(x, y, &ms, NULL, NULL)) return 0;
    RcObjectPlacement p = {.obj_id = (uint32_t)loc_id, .x = (uint16_t)x,
                           .y = (uint16_t)y, .mapsquare = ms,
                           .plane = (uint8_t)plane, .type = (uint8_t)type,
                           .rotation = (uint8_t)rotation};
    return rc_world_object_add(world, &p, 0, out_key) == RC_OBJECT_MUTATION_OK;
}

// A loc on a tile: 1 for a cache placement, 2 for a runtime spawn or
// replacement (its live state), 0 for none.
static int find_placement(const RcWorld *world, int loc_id, int x, int y,
                          int plane, RcObjectPlacement *out) {
    RcObjectPlacement rows[8];
    int n = rc_object_placements_at(x, y, plane, rows, 8);
    for (int i = 0; i < n; i++) {
        if ((int)rows[i].obj_id == loc_id) {
            *out = rows[i];
            return 1;
        }
    }
    for (int i = 0; i < world->object_state_count; i++) {
        const RcObjectState *s = &world->object_states[i];
        if (s->active_obj_id == loc_id && s->active_x == x && s->active_y == y
                && s->active_plane == plane) {
            uint16_t ms;
            if (!rc_world_to_mapsquare(x, y, &ms, NULL, NULL)) return 0;
            *out = (RcObjectPlacement){.obj_id = (uint32_t)loc_id,
                .key = s->placement_key, .x = (uint16_t)x, .y = (uint16_t)y,
                .mapsquare = ms, .plane = (uint8_t)plane,
                .type = s->active_type, .rotation = s->active_rotation};
            return 2;
        }
    }
    return 0;
}

bool raid_loc_present(const RcWorld *world, int loc_id, int x, int y, int plane) {
    for (int i = 0; i < world->object_state_count; i++) {
        const RcObjectState *s = &world->object_states[i];
        if (s->active_obj_id == loc_id && s->active_x == x && s->active_y == y
                && s->active_plane == plane)
            return true;
    }
    RcObjectPlacement rows[8];
    int n = rc_object_placements_at(x, y, plane, rows, 8);
    for (int i = 0; i < n; i++)
        if ((int)rows[i].obj_id == loc_id
                && !rc_world_object_state_find_key_const(world, rows[i].key))
            return true;
    return false;
}

int raid_remove_loc(RcWorld *world, int loc_id, int x, int y, int plane) {
    RcObjectPlacement p;
    int found = find_placement(world, loc_id, x, y, plane, &p);
    if (found == 2) {
        const RcObjectState *s = rc_world_object_state_find_key(world, p.key);
        if (s && s->base_obj_id < 0)
            return rc_world_object_revert(world, p.key) == RC_OBJECT_MUTATION_OK;
        if (!s) return 0;
        RcObjectPlacement base = p;
        base.obj_id = (uint32_t)s->base_obj_id;
        base.x = (uint16_t)s->x;
        base.y = (uint16_t)s->y;
        base.type = s->base_type;
        base.rotation = s->base_rotation;
        return rc_world_object_delete(world, &base, 0, 0) == RC_OBJECT_MUTATION_OK;
    }
    return found && rc_world_object_delete(world, &p, 0, 0) == RC_OBJECT_MUTATION_OK;
}

int raid_replace_loc(RcWorld *world, int loc_id, int x, int y, int plane,
                     int replacement_id) {
    RcObjectPlacement p;
    int found = find_placement(world, loc_id, x, y, plane, &p);
    if (!found) return 0;
    RcObjectPlacement base = p;
    if (found == 2) {
        const RcObjectState *s = rc_world_object_state_find_key(world, p.key);
        if (!s) return 0;
        if (s->base_obj_id < 0) {
            // Spawned loc: swap the spawn.
            int type = s->active_type, rotation = s->active_rotation;
            rc_world_object_revert(world, p.key);
            return raid_add_loc(world, replacement_id, type, rotation, x, y,
                                plane, NULL);
        }
        base.obj_id = (uint32_t)s->base_obj_id;
        base.x = (uint16_t)s->x;
        base.y = (uint16_t)s->y;
        base.type = s->base_type;
        base.rotation = s->base_rotation;
    }
    RcObjectPlacement replacement = p;
    replacement.obj_id = (uint32_t)replacement_id;
    return rc_world_object_replace(world, &base, &replacement, 0, 0)
        == RC_OBJECT_MUTATION_OK;
}

static int register_key(RcWorld *world, RcInteractionKind kind,
                        RcInteractionOp op, int definition_id, int item_id,
                        RcInteractionHandlerFn fn) {
    RcInteractionDispatchKey key = rc_interaction_dispatch_key_any();
    key.kind = kind;
    key.op = op;
    key.definition_id = definition_id;
    if (item_id >= 0) key.source_item_id = item_id;
    return rc_interaction_register_world_handler(world, &key, fn, NULL) != 0;
}

int raid_register_object(RcWorld *world, int obj_id, int option,
                         RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_OBJECT,
                        rc_interaction_op_from_option(option), obj_id, -1, fn);
}

int raid_register_object_approach(RcWorld *world, int obj_id, int option,
                                  int range, RcInteractionHandlerFn fn) {
    if (!raid_register_object(world, obj_id, option, fn)) return 0;
    RcInteractionDispatchKey key = rc_interaction_dispatch_key_any();
    key.kind = RC_INTERACTION_OBJECT;
    key.op = rc_interaction_op_from_option(option);
    key.definition_id = obj_id;
    return rc_interaction_set_world_handler_approach(world, &key, range);
}

int raid_register_npc(RcWorld *world, int npc_id, int option,
                      RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_NPC,
                        rc_interaction_op_from_option(option), npc_id, -1, fn);
}

int raid_register_item_on_object(RcWorld *world, int item_id, int obj_id,
                                 RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_OBJECT, RC_INTERACTION_USE_ON,
                        obj_id, item_id, fn);
}

int raid_register_item_on_npc(RcWorld *world, int item_id, int npc_id,
                              RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_NPC, RC_INTERACTION_USE_ON,
                        npc_id, item_id, fn);
}

int raid_register_item(RcWorld *world, int item_id, int option,
                       RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_INVENTORY_ITEM,
                        rc_interaction_op_from_option(option), item_id, -1, fn);
}

int raid_register_item_on_item(RcWorld *world, int item_id, int target_id,
                               RcInteractionHandlerFn fn) {
    return register_key(world, RC_INTERACTION_INVENTORY_ITEM,
                        RC_INTERACTION_USE_ON, target_id, item_id, fn);
}

int raid_inventory_count(const RcPlayer *p, int item_id) {
    int n = 0;
    for (int i = 0; i < RC_INVENTORY_SIZE; i++)
        if (p->inventory[i].item_id == item_id) n += p->inventory[i].quantity;
    return n;
}
