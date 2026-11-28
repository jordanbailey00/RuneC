// test_toa_raid — Tombs of Amascut controller on installed data: the lobby
// entry and its warning, the raid level 150 invocations, the Nexus doors
// and the time limit, crossing a path barrier, a boss crystal, completing a
// path (Osmumten, Proceed, the closed door), scaling, Deadly Prayers,
// Overly Draining, a wipe and abandoning the raid.

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rc-content/content.h"
#include "../rc-content/raids/raid_util.h"
#include "../rc-content/raids/toa.h"
#include "../rc-core/api.h"
#include "../rc-core/combat.h"
#include "../rc-core/dialogue.h"
#include "../rc-core/interaction.h"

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

static void choose(RcWorld *w, int option) {
    assert(w->choice.active);
    assert(rc_player_widget_action(w, RC_CHOICE_WIDGET, option, 0));
    tick(w, 2);
}

static void interact_until(RcWorld *w, int obj_id, int x, int y, int plane,
                           int option, int ticks) {
    assert(rc_player_interact_object_at(w, obj_id, x, y, plane, option));
    tick(w, 1);
    for (int i = 0; i < ticks + 40 && rc_interaction_is_active(&w->player); i++)
        tick(w, 1);
    tick(w, ticks > 2 ? 2 : ticks);
}

static int room_x(int room, int lx) { return toa_room_x(room, lx); }
static int room_y(int room, int ly) { return toa_room_y(room, ly); }

static bool player_in(const RcWorld *w, int room) {
    return toa_room_at(w->player.x, w->player.y, w->player.plane) == room;
}

static void enter_tombs(RcWorld *w) {
    assert(rc_world_relocate_player(w, 3359, 9113, 0));
    interact_until(w, 46089, 3357, 9112, 0, 0, 4);
    assert(w->choice.active);
    assert(strstr(w->choice.title, "Are you sure you wish to enter?"));
    choose(w, 0);
    ToaRaid *raid = toa_raid(w);
    assert(raid->in_raid && player_in(w, TOA_NEXUS));
}

static void test_entry_and_invocations(void) {
    RcWorld *w = create_world(11);
    ToaRaid *raid = toa_raid(w);
    assert(raid && !raid->in_raid);
    enter_tombs(w);
    assert(has_message(w, "not a safe area"));
    assert(has_message(w, "You enter the Tombs of Amascut..."));
    assert(has_message(w, "rumbling coming from the Path of Scabaras"));
    assert(has_message(w, "rumbling coming from the Path of Apmeken"));
    assert(has_message(w, "Overall time to beat: <col=ef1020>40:00</col>. "
                          "The timer starts upon choosing your first path."));
    assert(raid->raid_level == 150);
    assert(raid->attempts_left == 5);
    for (int p = 0; p < TOA_PATH_COUNT; p++) assert(raid->path_level[p] == 1);
    assert(toa_invocation(raid, TOA_INV_PATHSEEKER));
    assert(toa_invocation(raid, TOA_INV_DEADLY_PRAYERS));
    assert(!toa_invocation(raid, TOA_INV_WALK_THE_PATH));

    // Scaling at 150 and path level 1: x1.6 raid, x1.08 path; Zebak's 580
    // hitpoints show as 1000 (1002 to the nearest 10).
    assert(toa_raid_factor(raid) == 1600);
    assert(toa_damage_factor(raid, TOA_ZEBAK) == 1728);
    assert(toa_damage_factor(raid, TOA_NEXUS) == 1600);
    assert(toa_hitpoints(raid, TOA_ZEBAK, 580) == 1000);
    assert(toa_hitpoints(raid, TOA_AKKHA, 70) == 120);
    assert(toa_hitpoints(raid, TOA_ZEBAK, 30) == 51);

    // "Yes, and don't ask again." skips the warning next time.
    rc_world_destroy(w);
    w = create_world(12);
    assert(rc_world_relocate_player(w, 3359, 9113, 0));
    interact_until(w, 46089, 3357, 9112, 0, 0, 4);
    choose(w, 2);  // No.
    assert(!toa_raid(w)->in_raid);
    interact_until(w, 46089, 3357, 9112, 0, 0, 4);
    choose(w, 1);
    assert(toa_raid(w)->in_raid && toa_raid(w)->warned);
    rc_world_destroy(w);
}

static void test_path_through_to_the_nexus(void) {
    RcWorld *w = create_world(21);
    ToaRaid *raid = toa_raid(w);
    enter_tombs(w);

    // The Crondis door: the timer starts and the raider lands at the path's
    // near end.
    interact_until(w, 46161, room_x(TOA_NEXUS, 21), room_y(TOA_NEXUS, 35), 0, 0, 20);
    assert(has_message(w, "The timer has started!"));
    assert(raid->timer_start > 0);
    assert(player_in(w, TOA_CRONDIS));
    int lx = w->player.x - room_x(TOA_CRONDIS, 0);
    int ly = w->player.y - room_y(TOA_CRONDIS, 0);
    assert(lx >= 49 && lx <= 50 && ly >= 31 && ly <= 33);

    // Passing the near barrier moves two tiles through and starts it.
    interact_until(w, 45135, room_x(TOA_CRONDIS, 46), room_y(TOA_CRONDIS, 32), 0, 0, 10);
    assert(w->player.x - room_x(TOA_CRONDIS, 0) == 45);
    assert(has_message(w, "Challenge started: Path of Crondis."));
    assert(raid->rooms[TOA_CRONDIS].flags & TOA_ROOM_STARTED);

    // Complete it and take the way on to Zebak.
    tick(w, 5);
    toa_complete_room(w, raid, TOA_CRONDIS);
    assert(has_message(w, "Challenge complete: Path of Crondis. Duration: "
                          "<col=ef1020>"));
    assert(rc_world_relocate_player(w, room_x(TOA_CRONDIS, 14),
                                    room_y(TOA_CRONDIS, 31), 0));
    tick(w, 1);
    interact_until(w, 45397, room_x(TOA_CRONDIS, 12), room_y(TOA_CRONDIS, 31), 0, 0, 10);
    assert(player_in(w, TOA_ZEBAK));

    // The crystal teleports into the arena and starts Zebak.
    interact_until(w, 45506, room_x(TOA_ZEBAK, 50), room_y(TOA_ZEBAK, 32), 0, 0, 10);
    assert(w->player.x == room_x(TOA_ZEBAK, 37) && w->player.y == room_y(TOA_ZEBAK, 32));
    assert(has_message(w, "Challenge started: Zebak."));

    // The boss done: Osmumten comes; Proceed returns to the Nexus at +3 and
    // the Crondis door stands closed.
    w->player.current_hp = 100;
    tick(w, 3);
    toa_complete_room(w, raid, TOA_ZEBAK);
    assert(raid->paths_done == (1u << TOA_PATH_CRONDIS));
    assert(w->player.current_hp == w->player.max_hp);
    RcNpc *osmumten = toa_room_npc(w, &raid->rooms[TOA_ZEBAK], 0);
    assert(osmumten && osmumten->x == room_x(TOA_ZEBAK, 24));
    rc_player_interact_npc(w, (int)osmumten->uid, 2);
    for (int i = 0; i < 30 && !player_in(w, TOA_NEXUS); i++) tick(w, 1);
    assert(player_in(w, TOA_NEXUS));
    assert(raid_loc_present(w, 46163, room_x(TOA_NEXUS, 21), room_y(TOA_NEXUS, 35), 0));
    rc_world_destroy(w);
}

static void test_rules_wipe_and_abandon(void) {
    RcWorld *w = create_world(31);
    ToaRaid *raid = toa_raid(w);
    enter_tombs(w);

    // Deadly Prayers: a fifth of the hit off Prayer.
    int pray = w->player.current_prayer_points;
    toa_hit_player(w, raid, 23);
    assert(w->player.current_prayer_points == pray - 40);

    // Overly Draining: any special takes the whole bar inside the Tombs.
    const char *why = NULL;
    if (w->combat_hooks.player_special_energy_cost) {
        int cost = w->combat_hooks.player_special_energy_cost(w, &w->player, NULL,
                                                              11802, &why);
        assert(cost == 10000 || cost < 0);
    }

    // A wipe in a path costs an attempt and starts the room over.
    interact_until(w, 46161, room_x(TOA_NEXUS, 21), room_y(TOA_NEXUS, 35), 0, 0, 20);
    interact_until(w, 45135, room_x(TOA_CRONDIS, 46), room_y(TOA_CRONDIS, 32), 0, 0, 10);
    assert(raid->rooms[TOA_CRONDIS].flags & TOA_ROOM_STARTED);
    rc_combat_damage_player(w, 5000, 0, COMBAT_NONE, -2);
    for (int i = 0; i < 20 && !raid->respawn_tick; i++) tick(w, 1);
    assert(raid->attempts_left == 4);
    for (int i = 0; i < 20 && w->player.is_dead; i++) tick(w, 1);
    assert(!w->player.is_dead && player_in(w, TOA_CRONDIS));
    assert(!(raid->rooms[TOA_CRONDIS].flags & TOA_ROOM_STARTED));
    assert(w->player.current_hp == w->player.max_hp);
    int lx = w->player.x - room_x(TOA_CRONDIS, 0);
    assert(lx >= 49 && lx <= 50);

    // Abandoning from a path exit ends the raid in the lobby.
    interact_until(w, 45453, room_x(TOA_CRONDIS, 51), room_y(TOA_CRONDIS, 30), 0, 0, 10);
    assert(w->choice.active && strstr(w->choice.title, "Abandon the raid?"));
    choose(w, 0);
    assert(!raid->in_raid);
    assert(w->player.x == 3359 && w->player.y == 9113 && w->player.plane == 0);
    assert(has_message(w, "You abandon the raid and leave the Tombs of Amascut."));
    rc_world_destroy(w);
}

int main(void) {
    test_entry_and_invocations();
    test_path_through_to_the_nexus();
    test_rules_wipe_and_abandon();
    puts("test_toa_raid: OK");
    return 0;
}
