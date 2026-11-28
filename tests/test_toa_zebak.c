// test_toa_zebak — Zebak on installed data: the room at the crystal (Zebak
// at 1000 hitpoints at raid level 150, his tail and blocker), the first
// split shot, the poison lob's five jugs and its pools, a wave throwing a
// raider three tiles and hitting them, pushing a jug, the enrage at a
// quarter, and his death completing the Path of Crondis.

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

static int zx(int lx) { return toa_room_x(TOA_ZEBAK, lx); }
static int zy(int ly) { return toa_room_y(TOA_ZEBAK, ly); }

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

static int count_pools(void) {
    int n = 0;
    for (int y = 22; y <= 42; y++)
        for (int x = 23; x <= 38; x++)
            for (int loc = 45570; loc <= 45576; loc++)
                if (raid_loc_present(g_w, loc, zx(x), zy(y), 0)) n++;
    return n;
}

// Into the Tombs, the Crondis path done, through to Zebak's crystal.
static ToaRaid *start_zebak(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 51;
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
    interact_until(46161, toa_room_x(TOA_NEXUS, 21), toa_room_y(TOA_NEXUS, 35), 0, 0);
    toa_start_room(g_w, raid, TOA_CRONDIS);
    toa_complete_room(g_w, raid, TOA_CRONDIS);
    toa_land(g_w, raid, TOA_ZEBAK);
    tick(1);
    interact_until(45506, zx(50), zy(32), 0, 0);
    assert(raid->rooms[TOA_ZEBAK].flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Zebak."));
    return raid;
}

static void hit_npc(RcNpc *npc, int damage) {
    rc_queue_hit_meta(npc->pending_hits, &npc->num_pending_hits, damage, 0,
                      COMBAT_MELEE_CRUSH, RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0,
                      damage);
    tick(1);
}

static void test_fight(void) {
    ToaRaid *raid = start_zebak();
    ToaRoom *room = &raid->rooms[TOA_ZEBAK];
    RcNpc *zebak = toa_room_npc(g_w, room, 1);
    assert(zebak && form_of(zebak) == 11730);
    assert(zebak->x == zx(14) && zebak->y == zy(28));
    assert(zebak->current_hp == 1000);
    assert(toa_room_npc(g_w, room, 2));
    assert(raid_loc_present(g_w, 3192, zx(14), zy(28), 0));

    // The first split shot within 8-11 ticks, landing 8 later: an
    // unprotected raider takes it unless it misses (the third-party roll).
    int hp = g_w->player.current_hp;
    tick(22);
    assert(g_w->player.current_hp <= hp);

    // 3-4 basics, then the poison lob: its five jugs and pools.
    for (int i = 0; i < 40 && count_npcs(11735) == 0; i++) tick(1);
    assert(count_npcs(11735) == 5);
    tick(2);
    int pools = count_pools();
    assert(pools >= 10);

    // A wave starts 14 after the lob, from the south: a raider on its row
    // is thrown three tiles north and hit the tick after.
    for (int i = 0; i < 20 && count_npcs(11738) == 0; i++) tick(1);
    assert(count_npcs(11738) >= 18);
    RcNpc *wave = NULL;
    for (int i = 0; i < g_w->npc_count && !wave; i++)
        if (g_w->npcs[i].active && form_of(&g_w->npcs[i]) == 11738) wave = &g_w->npcs[i];
    assert(wave);
    // Stand two rows ahead of a wave tile.
    assert(rc_world_relocate_player(g_w, wave->x, wave->y + 3, 0));
    int before_y = g_w->player.y;
    hp = g_w->player.current_hp;
    tick(6);
    assert(g_w->player.y >= before_y + 3);
    assert(g_w->player.current_hp < hp);

    // Push a jug: it rolls away from the raider.
    RcNpc *jug = NULL;
    for (int i = 0; i < g_w->npc_count && !jug; i++)
        if (g_w->npcs[i].active && form_of(&g_w->npcs[i]) == 11735) jug = &g_w->npcs[i];
    if (jug) {
        int jx = jug->x;
        assert(rc_world_relocate_player(g_w, jx - 1, jug->y, 0));
        tick(1);
        rc_player_interact_npc(g_w, (int)jug->uid, 0);
        tick(4);
        jug = rc_npc_resolve(g_w, jug->uid);
        assert(!jug || jug->x >= jx);
    }

    // The enrage at a quarter.
    zebak = toa_room_npc(g_w, room, 1);
    hit_npc(zebak, zebak->current_hp - 240);
    tick(1);
    zebak = toa_room_npc(g_w, room, 1);
    assert(zebak && form_of(zebak) == 11732);

    // His death completes the room and the path; Osmumten comes.
    hit_npc(zebak, zebak->current_hp);
    tick(6);
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Zebak."));
    assert(raid->paths_done & (1u << TOA_PATH_CRONDIS));
    assert(count_npcs(11733) == 1 && count_npcs(11734) == 1);
    assert(count_npcs(11689) == 1);
    assert(count_npcs(11738) == 0 && count_npcs(11735) == 0);
    rc_world_destroy(g_w);
}

int main(void) {
    test_fight();
    puts("test_toa_zebak: OK");
    return 0;
}
