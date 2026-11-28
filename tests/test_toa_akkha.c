// test_toa_akkha — Akkha on installed data: his room at the crystal (690 at
// raid level 150, waiting, then melee on the start), the 7-swing rhythm and
// the first special (trailing orbs) as he takes ranged, Memory Blast next
// (gone, four glows, the bursts, back on the middle), the 80 % threshold
// (his hits stop, the shadows, his immunity until the killable one dies and
// his middle stands in its quadrant), the hourglass slam, the final stand
// (the 20 % heal, the corner, melee only, a swap), and his death.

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

static int ax(int lx) { return toa_room_x(TOA_AKKHA, lx); }
static int ay(int ly) { return toa_room_y(TOA_AKKHA, ly); }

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

static void interact_until(int obj_id, int x, int y, int plane, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, plane, option));
    tick_alive(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick_alive(1);
    tick_alive(2);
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

static void hit_npc(RcNpc *npc, int damage, RcCombatStyle style) {
    rc_queue_hit_meta(npc->pending_hits, &npc->num_pending_hits, damage, 0, style,
                      RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0, damage);
    tick_alive(1);
}

static int quadrant_of(int x, int y) {
    bool west = x <= 32, north = y > 31;
    return north ? (west ? 0 : 1) : (west ? 3 : 2);
}

// Kills this time's killable shadow (hits on the others do nothing), then
// puts Akkha in its quadrant with the raider beside him; returns it.
static int open_way(ToaRoom *room, RcNpc *a) {
    RcNpc *dead = NULL;
    for (int i = 0; i < g_w->npc_count && !dead; i++) {
        RcNpc *sh = &g_w->npcs[i];
        if (!sh->active || sh->is_dead || form_of(sh) != 11797) continue;
        int hp = sh->current_hp;
        hit_npc(sh, hp, COMBAT_MELEE_STAB);
        if (sh->is_dead || sh->current_hp <= 0) dead = sh;
        else assert(sh->current_hp == hp);
    }
    assert(dead);
    int q = quadrant_of(dead->x - ax(0) + 1, dead->y - ay(0) + 1);
    tick_alive(3);
    (void)room;
    a->x = ax(q == 0 || q == 3 ? 27 : 36);
    a->y = ay(q == 0 || q == 1 ? 35 : 26);
    rc_npc_route_clear(a, RC_MOVEMENT_ARRIVED);
    assert(rc_world_relocate_player(g_w, a->x - 1, a->y + 1, 1));
    return q;
}

static void test_fight(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 97;
    g_w = rc_world_create_config(&cfg);
    assert(g_w && rc_world_install_content(g_w, rc_content_register_all));
    RcPlayer *p = &g_w->player;
    for (int s = 0; s < SKILL_COUNT; s++)
        p->skills.base_level[s] = p->skills.boosted_level[s] = 99;
    p->max_hp = p->current_hp = 990;
    assert(rc_world_relocate_player(g_w, 3359, 9113, 0));
    interact_until(46089, 3357, 9112, 0, 0);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick_alive(2);
    ToaRaid *raid = toa_raid(g_w);
    interact_until(46164, toa_room_x(TOA_NEXUS, 19), toa_room_y(TOA_NEXUS, 26), 0, 0);
    toa_start_room(g_w, raid, TOA_HET);
    toa_complete_room(g_w, raid, TOA_HET);
    toa_land(g_w, raid, TOA_AKKHA);
    tick_alive(1);
    ToaRoom *room = &raid->rooms[TOA_AKKHA];
    RcNpc *a = toa_room_npc(g_w, room, 1);
    assert(a && form_of(a) == 11789 && a->x == ax(25) && a->y == ay(31));
    assert(a->current_hp == 690);
    interact_until(45866, ax(46), ay(31), 1, 0);
    assert(room->flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Akkha."));
    assert(form_of(a) == 11790);

    // Seven swings in melee, then the special as he takes ranged: trailing
    // orbs first, solo. The raider walks a little to leave a trail.
    for (int i = 0; i < 70 && form_of(a) == 11790; i++) tick_alive(1);
    assert(form_of(a) == 11791);
    for (int i = 0; i < 4 && !has_message("Magical orbs begin to materialise behind you!"); i++)
        tick_alive(1);
    assert(has_message("Magical orbs begin to materialise behind you!"));
    assert(rc_player_walk_to(g_w, p->x, p->y + 3));
    tick_alive(3);
    int orbs = count_npcs(11800) + count_npcs(11801) + count_npcs(11802) + count_npcs(11803);
    assert(orbs >= 1);
    for (int i = 0; i < 30 && !has_message("The magical orbs stop materialising."); i++)
        tick_alive(1);
    assert(has_message("The magical orbs stop materialising."));

    // The next special, as he takes magic: Memory Blast. He goes, four
    // quadrants glow, the bursts, and he is back on the middle.
    for (int i = 0; i < 60 && form_of(a) != 11792; i++) tick_alive(1);
    assert(form_of(a) == 11792);
    for (int i = 0; i < 4 && !has_message("Sections of the room start to glow"); i++)
        tick_alive(1);
    assert(has_message("Sections of the room start to glow"));
    tick_alive(3);
    assert(a->player_untargetable);
    for (int i = 0; i < 40 && a->player_untargetable; i++) tick_alive(1);
    assert(!a->player_untargetable);
    assert((a->x == ax(31) || a->x == ax(32)) && (a->y == ay(30) || a->y == ay(31)));

    // The 80 % threshold: his hits stop there, the shadows come, and he is
    // immune until the killable shadow dies.
    hit_npc(a, a->current_hp - 500, COMBAT_MELEE_STAB);
    assert(a->current_hp == 552);
    tick_alive(1);
    assert(has_message("Shadows appear throughout the room!"));
    assert(count_npcs(11797) == 4);
    hit_npc(a, 50, COMBAT_MELEE_STAB);
    assert(a->current_hp == 552);
    assert(has_message("Akkha is currently immune to your attacks"));
    int open_q = open_way(room, a);
    hit_npc(a, 20, COMBAT_MELEE_STAB);
    assert(a->current_hp == 532);

    // The hourglass fills in 50 and the living shadows' quadrants flood: a
    // raider standing in one is hit.
    bool slammed = false;
    for (int i = 0; i < 70 && !slammed; i++) {
        int q = (open_q + 2) % 4;
        p->current_hp = p->max_hp;
        assert(rc_world_relocate_player(g_w, ax(q == 0 || q == 3 ? 27 : 37),
                                        ay(q == 0 || q == 1 ? 36 : 26), 1));
        rc_world_tick(g_w);
        slammed = p->current_hp < p->max_hp && i > 2;
    }
    assert(slammed);

    // The other three thresholds, each with its own shadow.
    for (int t = 1; t < 4; t++) {
        a = toa_room_npc(g_w, room, 1);
        int line = 690 * (80 - 20 * t) / 100;
        assert(rc_world_relocate_player(g_w, a->x - 1, a->y + 1, 1));
        hit_npc(a, a->current_hp - line + 5, COMBAT_MELEE_STAB);
        assert(a->current_hp == line);
        tick_alive(1);
        assert(has_message("The shadows in the room are restored!"));
        open_way(room, a);
    }

    // To 0: his final stand. 20 % back, then on a corner, melee only.
    a = toa_room_npc(g_w, room, 1);
    assert(rc_world_relocate_player(g_w, a->x - 1, a->y + 1, 1));
    hit_npc(a, a->current_hp, COMBAT_MELEE_STAB);
    assert(has_message("Akkha makes his final stand!"));
    tick_alive(6);
    a = toa_room_npc(g_w, room, 1);
    assert(form_of(a) == 11795 && a->current_hp == 138);
    assert(count_npcs(11798) == 3);
    hit_npc(a, 10, COMBAT_RANGED);
    assert(a->current_hp == 138);
    // Three hits and he swaps corners with a shadow.
    int corner_x = a->x, corner_y = a->y;
    for (int i = 0; i < 3; i++) hit_npc(a, 5, COMBAT_MELEE_STAB);
    assert(a->current_hp == 123);
    assert(a->x != corner_x || a->y != corner_y);
    // Unstable orbs cross the arena meanwhile.
    tick_alive(4);
    assert(count_npcs(11804) >= 1);

    // His death: 2 later the room completes.
    hit_npc(a, a->current_hp, COMBAT_MELEE_STAB);
    tick_alive(3);
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Akkha."));
    assert(raid->paths_done & (1u << TOA_PATH_HET));
    assert(count_npcs(11804) == 0 && count_npcs(11798) == 0);
    assert(count_npcs(11689) == 1);
    rc_world_destroy(g_w);
}

int main(void) {
    test_fight();
    puts("test_toa_akkha: OK");
    return 0;
}
