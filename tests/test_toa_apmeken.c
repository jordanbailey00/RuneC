// test_toa_apmeken — the Path of Apmeken on installed data: the start and
// Apmeken's Sight, wave 1 from the holes on S + 16, the supply crates,
// answering the first fault in time, the waves following as the room thins,
// and the last baboon of wave 8 completing the room and opening its barrier.

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../rc-content/content.h"
#include "../rc-content/raids/raid_util.h"
#include "../rc-content/raids/toa.h"
#include "../rc-core/api.h"
#include "../rc-core/combat_hit.h"
#include "../rc-core/dialogue.h"
#include "../rc-core/interaction.h"
#include "../rc-core/items.h"

static RcWorld *g_w;

static void tick(int n) {
    for (int i = 0; i < n; i++) rc_world_tick(g_w);
}

static bool has_message(const char *text) {
    const RcGameMessage *m;
    for (uint64_t seq = 0; (m = rc_player_next_game_message(&g_w->player, seq));
         seq = m->sequence)
        if (strstr(m->text, text)) return true;
    return false;
}

static void interact_until(int obj_id, int x, int y, int plane, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, plane, option));
    tick(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick(1);
    tick(2);
}

static int ax(int lx) { return toa_room_x(TOA_APMEKEN, lx); }
static int ay(int ly) { return toa_room_y(TOA_APMEKEN, ly); }

static int form_of(const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(g_w, npc);
    return def ? def->id : -1;
}

// Wave baboons alive (thralls are summoned, not spawned by a wave).
static int baboons_alive(void) {
    int n = 0;
    for (int i = 0; i < g_w->npc_count; i++) {
        const RcNpc *npc = &g_w->npcs[i];
        int id = form_of(npc);
        if (npc->active && !npc->is_dead && id >= 11709 && id <= 11717) n++;
    }
    return n;
}

static void kill_all_baboons(void) {
    for (int i = 0; i < g_w->npc_count; i++) {
        RcNpc *npc = &g_w->npcs[i];
        int id = form_of(npc);
        if (!npc->active || npc->is_dead || id < 11709 || id > 11718) continue;
        rc_queue_hit_meta(npc->pending_hits, &npc->num_pending_hits, npc->current_hp,
                          0, COMBAT_RANGED, RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0,
                          npc->current_hp);
    }
}

static ToaRaid *start_apmeken(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 61;
    g_w = rc_world_create_config(&cfg);
    assert(g_w && rc_world_install_content(g_w, rc_content_register_all));
    RcPlayer *p = &g_w->player;
    for (int s = 0; s < SKILL_COUNT; s++)
        p->skills.base_level[s] = p->skills.boosted_level[s] = 99;
    p->max_hp = p->current_hp = 990;
    p->current_prayer_points = 990;
    assert(rc_world_relocate_player(g_w, 3359, 9113, 0));
    interact_until(46089, 3357, 9112, 0, 0);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick(2);
    ToaRaid *raid = toa_raid(g_w);
    interact_until(46158, toa_room_x(TOA_NEXUS, 42), toa_room_y(TOA_NEXUS, 26), 0, 0);
    assert(toa_room_at(p->x, p->y, p->plane) == TOA_APMEKEN);
    int lx = p->x - ax(0);
    assert(lx >= 16 && lx <= 17);
    interact_until(45135, ax(20), ay(32), 0, 0);
    assert(raid->rooms[TOA_APMEKEN].flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Path of Apmeken."));
    assert(has_message("You have been granted Apmeken's Sight."));
    return raid;
}

static void test_room(void) {
    ToaRaid *raid = start_apmeken();
    ToaRoom *room = &raid->rooms[TOA_APMEKEN];
    RcTick s = room->started_tick;

    // The supplies.
    interact_until(45498, ax(22), ay(25), 0, 0);
    assert(has_message("You take some potions."));
    assert(raid_inventory_count(&g_w->player, 27297) == 1);
    interact_until(45497, ax(22), ay(39), 0, 0);
    assert(has_message("You take a hammer."));

    // Wave 1 on S + 16: two brawlers and a shaman from the holes (the
    // crates took longer, so it is out already).
    assert(g_w->tick >= s + 17);
    assert(baboons_alive() == 3);

    // The first fault on S + 30, answered in time: no ignition or debris.
    while (g_w->tick < s + 31) tick(1);
    bool fumes = has_message("strange fumes");
    assert(fumes || has_message("an issue with the roof supports"));
    if (fumes) {
        assert(rc_world_relocate_player(g_w, ax(24), ay(28), 0));
        tick(1);
        // The potion's Pour on the vent tile.
        int slot = -1;
        for (int i = 0; i < RC_INVENTORY_SIZE; i++)
            if (g_w->player.inventory[i].item_id == 27297) slot = i;
        assert(slot >= 0);
        assert(rc_player_interact_inventory_item(g_w, slot, 0));
        tick(2);
        assert(has_message("You neutralise the fumes coming from the hole."));
    } else {
        interact_until(45494, ax(27), ay(21), 0, 0);
        assert(has_message("You repair the damaged roof support."));
    }
    while (g_w->tick < s + 52) tick(1);
    assert(!has_message("suddenly ignite") && !has_message("debris to fall"));

    // Clear the waves as they come: each follows as the room thins, and the
    // last baboon of wave 8 completes the room.
    for (int i = 0; i < 400 && !(room->flags & TOA_ROOM_COMPLETE); i++) {
        if (i % 3 == 0) kill_all_baboons();
        g_w->player.current_hp = g_w->player.max_hp;
        tick(1);
    }
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Path of Apmeken."));
    for (int y = 31; y <= 33; y++) assert(raid_loc_present(g_w, 29733, ax(44), ay(y), 0));
    rc_world_destroy(g_w);
}

int main(void) {
    test_room();
    puts("test_toa_apmeken: OK");
    return 0;
}
