// test_toa_het — the Path of Het on installed data: the room built on
// arrival (the caster and shielded statues, Het's Seal at 130, three
// portable mirrors), a bronze pickaxe from a statue, the start on the
// crossing, the protected seal refusing the pick, the mirrors picked up,
// placed and turned into a route round the seal, the beam striking the
// statue, the seal mined through its weakened windows, orbs, and the broken
// seal completing the room and opening its west barrier.

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../rc-content/content.h"
#include "../rc-content/raids/raid_util.h"
#include "../rc-content/raids/toa.h"
#include "../rc-core/api.h"
#include "../rc-core/dialogue.h"
#include "../rc-core/interaction.h"

static RcWorld *g_w;

static int hx(int lx) { return toa_room_x(TOA_HET, lx); }
static int hy(int ly) { return toa_room_y(TOA_HET, ly); }

static void tick_alive(int n) {
    for (int i = 0; i < n; i++) {
        g_w->player.current_hp = g_w->player.max_hp;
        rc_world_tick(g_w);
    }
}

static bool has_message(const char *text) {
    const RcGameMessage *m;
    for (uint64_t seq = 0; (m = rc_player_next_game_message(&g_w->player, seq));
         seq = m->sequence)
        if (strstr(m->text, text)) return true;
    return false;
}

static int count_messages(const char *text) {
    int n = 0;
    const RcGameMessage *m;
    for (uint64_t seq = 0; (m = rc_player_next_game_message(&g_w->player, seq));
         seq = m->sequence)
        if (strstr(m->text, text)) n++;
    return n;
}

static void finish_interaction(void) {
    tick_alive(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick_alive(1);
    tick_alive(1);
}

static void interact_until(int obj_id, int x, int y, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, 0, option));
    finish_interaction();
}

static int form_of(const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(g_w, npc);
    return def ? def->id : -1;
}

static int count_npcs(int npc_id) {
    int n = 0;
    for (int i = 0; i < g_w->npc_count; i++) {
        const RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && form_of(npc) == npc_id) n++;
    }
    return n;
}

static bool mirror_at(int x, int y, int rotation) {
    for (int i = 0; i < g_w->object_state_count; i++) {
        const RcObjectState *s = &g_w->object_states[i];
        if (s->active_obj_id == 45455 && s->active_x == hx(x) && s->active_y == hy(y))
            return rotation < 0 || s->active_rotation == rotation;
    }
    return false;
}

static int mirror_slot(void) {
    for (int i = 0; i < RC_INVENTORY_SIZE; i++)
        if (g_w->player.inventory[i].item_id == 27296) return i;
    return -1;
}

// Place a held mirror on (x, y), stepping onto the tile before it from two
// back, then turn it to `rotation`.
static void place_mirror(int x, int y, int dx, int dy, int rotation) {
    assert(rc_world_relocate_player(g_w, hx(x - 2 * dx), hy(y - 2 * dy), 0));
    tick_alive(1);
    assert(rc_player_walk_to(g_w, hx(x - dx), hy(y - dy)));
    tick_alive(2);
    int slot = mirror_slot();
    assert(slot >= 0);
    assert(rc_player_interact_inventory_item(g_w, slot, 0));
    tick_alive(2);
    assert(mirror_at(x, y, 0));
    for (int r = 0; r < rotation; r++) interact_until(45455, hx(x), hy(y), 1);
    assert(mirror_at(x, y, rotation));
}

static void test_room(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 95;
    g_w = rc_world_create_config(&cfg);
    assert(g_w && rc_world_install_content(g_w, rc_content_register_all));
    RcPlayer *p = &g_w->player;
    for (int s = 0; s < SKILL_COUNT; s++)
        p->skills.base_level[s] = p->skills.boosted_level[s] = 99;
    p->max_hp = p->current_hp = 990;
    assert(rc_world_relocate_player(g_w, 3359, 9113, 0));
    interact_until(46089, 3357, 9112, 0);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick_alive(2);
    ToaRaid *raid = toa_raid(g_w);
    interact_until(46164, toa_room_x(TOA_NEXUS, 19), toa_room_y(TOA_NEXUS, 26), 0);
    assert(toa_room_at(p->x, p->y, p->plane) == TOA_HET);
    ToaRoom *room = &raid->rooms[TOA_HET];

    // Built on arrival.
    assert(raid_loc_present(g_w, 45486, hx(28), hy(31), 0));
    assert(raid_loc_present(g_w, 45485, hx(34), hy(31), 0));
    RcNpc *seal = toa_room_npc(g_w, room, 1);
    assert(seal && form_of(seal) == 11706 && seal->current_hp == 130);
    assert(mirror_at(39, 27, -1) && mirror_at(39, 37, -1) && mirror_at(37, 32, -1));

    // A bronze pickaxe from the statue by the way in.
    // The statue is a multiloc on the stored pickaxe; nothing stored is its
    // first form.
    interact_until(45470, hx(47), hy(36), 0);
    assert(has_message("You take the Bronze pickaxe."));
    assert(raid_inventory_count(p, 1265) == 1);

    // The crossing starts it.
    interact_until(45135, hx(43), hy(32), 0);
    assert(room->flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Path of Het."));

    // The protected seal turns the pick.
    rc_player_interact_npc(g_w, (int)seal->uid, 0);
    finish_interaction();
    assert(has_message("A strange force is protecting the seal from damage."));

    // The three mirrors picked up.
    interact_until(45455, hx(39), hy(27), 0);
    interact_until(45455, hx(39), hy(37), 0);
    interact_until(45455, hx(37), hy(32), 0);
    assert(raid_inventory_count(p, 27296) == 3);
    assert(!mirror_at(39, 27, -1) && !mirror_at(37, 32, -1));

    // The route round the seal: west from the caster, north up x 24, east
    // along z 38, south down x 35 onto the shielded statue.
    place_mirror(24, 32, -1, 0, 1);
    place_mirror(24, 38, 0, 1, 2);
    place_mirror(35, 38, 1, 0, 3);
    assert(raid_inventory_count(p, 27296) == 0);
    assert(rc_world_relocate_player(g_w, hx(31), hy(29), 0));

    // Orbs cross the room meanwhile.
    bool orbs = false;
    for (int i = 0; i < 30 && !has_message("The statue has been struck!"); i++) {
        tick_alive(1);
        orbs |= count_npcs(11708) > 0;
    }
    assert(has_message("The statue has been struck! The seal weakens!"));
    assert(orbs);
    seal = toa_room_npc(g_w, room, 1);
    assert(form_of(seal) == 11707);

    // Mined through its windows: a bronze pick at 99 takes 12-14 a swing.
    for (int window = 0; window < 4 && !(room->flags & TOA_ROOM_COMPLETE); window++) {
        while (!has_message("The statue has been struck!") || form_of(seal) != 11707) {
            tick_alive(1);
            seal = toa_room_npc(g_w, room, 1);
            if (!seal) break;
        }
        if (!seal) break;
        int hp = seal->current_hp;
        assert(rc_world_relocate_player(g_w, hx(32), hy(30), 0));
        tick_alive(1);
        rc_player_interact_npc(g_w, (int)seal->uid, 0);
        for (int t = 0; t < 30 && !(room->flags & TOA_ROOM_COMPLETE); t++) {
            tick_alive(1);
            seal = toa_room_npc(g_w, room, 1);
            if (!seal || form_of(seal) == 11706) break;
        }
        if (seal) assert(seal->current_hp < hp);
    }
    tick_alive(2);
    assert(count_messages("You swing your pick at the seal.") >= 1);
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Path of Het."));
    assert(raid_loc_present(g_w, 45489, hx(31), hy(31), 0));
    for (int y = 31; y <= 33; y++) assert(raid_loc_present(g_w, 29733, hx(21), hy(y), 0));
    assert(count_npcs(11708) == 0);
    rc_world_destroy(g_w);
}

int main(void) {
    test_room();
    puts("test_toa_het: OK");
    return 0;
}
