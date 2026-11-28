// test_toa_crondis — the Path of Crondis on installed data: the palm, the
// containers and column traps at entry; filling (the source empties and
// refills in 14 ticks); pouring and the palm's stages; a spear hit (damage,
// Defence and Agility drains, half the water spilled); a crocodile wave
// crawling to the palm and biting it; and the full palm completing the room
// and opening its far barrier.

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rc-content/content.h"
#include "../rc-content/raids/raid_util.h"
#include "../rc-content/raids/toa.h"
#include "../rc-core/api.h"
#include "../rc-core/dialogue.h"
#include "../rc-core/interaction.h"
#include "../rc-core/items.h"

static RcWorld *create_world(uint32_t seed) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = seed;
    RcWorld *w = rc_world_create_config(&cfg);
    assert(w);
    assert(rc_world_install_content(w, rc_content_register_all));
    RcPlayer *p = &w->player;
    for (int s = 0; s < SKILL_COUNT; s++)
        p->skills.base_level[s] = p->skills.boosted_level[s] = 99;
    p->max_hp = p->current_hp = 990;
    p->current_prayer_points = 990;
    return w;
}

static bool has_message(const RcWorld *w, const char *text) {
    const RcGameMessage *m;
    for (uint64_t seq = 0; (m = rc_player_next_game_message(&w->player, seq));
         seq = m->sequence)
        if (strstr(m->text, text)) return true;
    return false;
}

static void tick(RcWorld *w, int n) {
    for (int i = 0; i < n; i++) rc_world_tick(w);
}

static void interact_until(RcWorld *w, int obj_id, int x, int y, int plane,
                           int option, int ticks) {
    assert(rc_player_interact_object_at(w, obj_id, x, y, plane, option));
    tick(w, 1);
    for (int i = 0; i < ticks + 40 && rc_interaction_is_active(&w->player); i++)
        tick(w, 1);
    tick(w, ticks > 2 ? 2 : ticks);
}

static int cx(int lx) { return toa_room_x(TOA_CRONDIS, lx); }
static int cy(int ly) { return toa_room_y(TOA_CRONDIS, ly); }

// Into the Tombs, through the Crondis door and over its near barrier.
static ToaRaid *start_crondis(RcWorld *w) {
    assert(rc_world_relocate_player(w, 3359, 9113, 0));
    interact_until(w, 46089, 3357, 9112, 0, 0, 4);
    assert(w->choice.active);
    assert(rc_player_widget_action(w, RC_CHOICE_WIDGET, 0, 0));
    tick(w, 2);
    ToaRaid *raid = toa_raid(w);
    assert(raid->in_raid);
    interact_until(w, 46161, toa_room_x(TOA_NEXUS, 21), toa_room_y(TOA_NEXUS, 35),
                   0, 0, 20);
    assert(toa_room_at(w->player.x, w->player.y, w->player.plane) == TOA_CRONDIS);
    interact_until(w, 45135, cx(46), cy(32), 0, 0, 10);
    assert(raid->rooms[TOA_CRONDIS].flags & TOA_ROOM_STARTED);
    return raid;
}

static RcNpc *palm(RcWorld *w, ToaRaid *raid) {
    return toa_room_npc(w, &raid->rooms[TOA_CRONDIS], 1);
}

static bool container_on(const RcWorld *w, int lx, int ly) {
    for (int g = 0; g < RC_MAX_GROUND_ITEMS; g++) {
        const RcGroundItem *it = &w->ground_items[g];
        if (it->active && it->item_id == 27295 && it->x == cx(lx) && it->y == cy(ly))
            return true;
    }
    return false;
}

static void fill_at(RcWorld *w, int lx, int ly) {
    assert(rc_world_relocate_player(w, cx(lx), cy(ly + (ly < 32 ? 2 : -2)), 0));
    tick(w, 1);
    interact_until(w, 45398, cx(lx), cy(ly), 0, 0, 6);
}

static void pour(RcWorld *w, ToaRaid *raid) {
    RcNpc *p = palm(w, raid);
    assert(p);
    assert(rc_world_relocate_player(w, cx(32), cy(36), 0));
    tick(w, 1);
    rc_player_interact_npc(w, (int)p->uid, 0);
    for (int i = 0; i < 20 && rc_interaction_is_active(&w->player); i++) tick(w, 1);
    tick(w, 1);
}

static void test_room(void) {
    RcWorld *w = create_world(41);
    ToaRaid *raid = start_crondis(w);
    ToaRoom *room = &raid->rooms[TOA_CRONDIS];

    // At entry: the palm on (30,30), both containers, the column traps.
    RcNpc *p = palm(w, raid);
    assert(p && p->x == cx(30) && p->y == cy(30));
    assert(container_on(w, 30, 25) && container_on(w, 34, 39));
    assert(raid_loc_present(w, 45414, cx(25), cy(7), 0));
    assert(raid_loc_present(w, 45414, cx(39), cy(56), 0));

    // A container, filled: the source empties for 14 ticks.
    assert(rc_player_inventory_add(w, 27295, 1, 0).code == RC_ITEM_RESULT_OK);
    fill_at(w, 22, 2);
    assert(has_message(w, "You fill your container."));
    assert(raid_loc_present(w, 45399, cx(22), cy(2), 0));
    tick(w, 15);
    assert(raid_loc_present(w, 45398, cx(22), cy(2), 0));

    // A full container pours 100: stage 1 + 4 x 100 / 175 = 3.
    pour(w, raid);
    assert(has_message(w, "You empty a lot of water onto the palm!"));
    p = palm(w, raid);
    assert(p && rc_npc_def_for_npc(w, p)->id == 11702);

    // A spear: trap (21,16) fires first on S+3, its spear over (23..25,16)
    // on c 4-6. Standing there on S+7: damage 4-7 x 1.728, Defence -6,
    // Agility -3, half the water spilled.
    fill_at(w, 22, 2);
    RcTick s = room->started_tick;
    RcTick hot = s + 7;  // c = 4 of the trap's first firing, then every 10
    while (hot <= w->tick + 1) hot += 10;
    while (w->tick + 1 < hot) tick(w, 1);
    assert(rc_world_relocate_player(w, cx(24), cy(16), 0));
    int hp = w->player.current_hp;
    tick(w, 1);
    // A beam may land on the lane tile the same tick: one or two hits.
    assert(rc_world_relocate_player(w, cx(48), cy(32), 0));
    tick(w, 2);
    int taken = hp - w->player.current_hp;
    int def = w->player.skills.boosted_level[SKILL_DEFENCE];
    int agi = w->player.skills.boosted_level[SKILL_AGILITY];
    assert(taken >= 60 && taken <= 240);  // hitpoints are in tenths
    assert(def == 93 || def == 87);
    assert(agi == 96 || agi == 93);
    assert(has_message(w, "Water spills out of your container."));
    pour(w, raid);
    assert(has_message(w, "You empty a reasonable amount of water onto the palm."));

    // The first crocodile wave on S+46: it crawls from its wall to the palm
    // and bites it.
    assert(rc_world_relocate_player(w, cx(48), cy(32), 0));
    while (w->tick < s + 47) tick(w, 1);
    RcNpc *croc = toa_room_npc(w, room, 2);
    assert(croc && rc_npc_def_for_npc(w, croc)->id == 11705);
    assert(croc->current_hp == 30);
    tick(w, 30);
    croc = toa_room_npc(w, room, 2);
    assert(croc);
    const RcNpc *pa = palm(w, raid);
    int gap_x = croc->x < pa->x ? pa->x - (croc->x + 2) : croc->x - (pa->x + 5);
    int gap_y = croc->y < pa->y ? pa->y - (croc->y + 2) : croc->y - (pa->y + 5);
    assert(gap_x <= 0 && gap_y <= 0);

    // Fill and pour until the palm is full: complete, the far barrier opens
    // and the crocodile dies.
    for (int i = 0; i < 6 && !(room->flags & TOA_ROOM_COMPLETE); i++) {
        fill_at(w, 36, 58);
        tick(w, 15);
        pour(w, raid);
    }
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message(w, "Challenge complete: Path of Crondis."));
    p = palm(w, raid);
    assert(p && rc_npc_def_for_npc(w, p)->id == 11704);
    for (int y = 31; y <= 33; y++)
        assert(raid_loc_present(w, 29733, cx(18), cy(y), 0));
    tick(w, 6);
    assert(!toa_room_npc(w, room, 2));
    rc_world_destroy(w);
}

int main(void) {
    test_room();
    puts("test_toa_crondis: OK");
    return 0;
}
