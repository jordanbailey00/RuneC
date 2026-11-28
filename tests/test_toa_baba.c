// test_toa_baba — Ba-Ba on installed data: her room at the crystal (660
// hitpoints at raid level 150), her run after the raider, the rocks and
// their rubble, the throw, both digs (the leap, the scream, the boulder
// lanes with their weak boulder, a knockback, a melee hit bringing her up,
// her coffin form after the second), her baboons opening a sarcophagus,
// Jungle Japes' peels and the slip, and her death completing the path.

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

static const int8_t g_coffins[8][2] = {{27, 24}, {32, 24}, {37, 24}, {42, 24},
                                       {27, 40}, {32, 40}, {37, 40}, {42, 40}};

static void tick(int n) {
    for (int i = 0; i < n; i++) rc_world_tick(g_w);
}

static void keep_alive(void) {
    g_w->player.current_hp = g_w->player.max_hp;
}

static void tick_alive(int n) {
    for (int i = 0; i < n; i++) {
        keep_alive();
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

static void interact_until(int obj_id, int x, int y, int plane, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, plane, option));
    tick(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick(1);
    tick(2);
}

static int bx(int lx) { return toa_room_x(TOA_BABA, lx); }
static int by(int ly) { return toa_room_y(TOA_BABA, ly); }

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

static RcNpc *find_npc(int npc_id) {
    for (int i = 0; i < g_w->npc_count; i++) {
        RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && form_of(npc) == npc_id) return npc;
    }
    return NULL;
}

static void hit_npc(RcNpc *npc, int damage, RcCombatStyle style) {
    rc_queue_hit_meta(npc->pending_hits, &npc->num_pending_hits, damage, 0, style,
                      RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0, damage);
    keep_alive();
    tick(1);
}

// Into the Tombs, the Apmeken path done, through Ba-Ba's crystal.
static ToaRaid *start_baba(uint64_t seed) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = seed;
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
    toa_start_room(g_w, raid, TOA_APMEKEN);
    toa_complete_room(g_w, raid, TOA_APMEKEN);
    toa_land(g_w, raid, TOA_BABA);
    tick(1);
    interact_until(45754, bx(18), by(32), 0, 0);
    assert(raid->rooms[TOA_BABA].flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Ba-Ba."));
    return raid;
}

static bool beside_5x5(const RcNpc *npc) {
    int px = g_w->player.x, py = g_w->player.y;
    bool col = px >= npc->x && px < npc->x + 5;
    bool row = py >= npc->y && py < npc->y + 5;
    return (col && (py == npc->y - 1 || py == npc->y + 5))
        || (row && (px == npc->x - 1 || px == npc->x + 5));
}

static void test_fight_and_digs(void) {
    ToaRaid *raid = start_baba(71);
    ToaRoom *room = &raid->rooms[TOA_BABA];
    RcTick s = room->started_tick;
    RcNpc *baba = toa_room_npc(g_w, room, 1);
    assert(baba && form_of(baba) == 11778);
    assert(baba->current_hp == 660);
    assert(g_w->player.x == bx(24) && g_w->player.y == by(32));

    // Home until S + 6, then she runs at the raider: two tiles a tick.
    while (g_w->tick < s + 6) {
        tick_alive(1);
        assert(baba->x == bx(39) && baba->y == by(30));
    }
    bool ran = false;
    for (int i = 0; i < 20 && !beside_5x5(baba); i++) {
        int x0 = baba->x;
        tick_alive(1);
        if (x0 - baba->x >= 2) ran = true;
    }
    assert(ran && beside_5x5(baba));

    // Her first swing, then the rocks: two rubble on their blockers.
    for (int i = 0; i < 30 && count_npcs(11784) < 2; i++) tick_alive(1);
    assert(count_npcs(11784) == 2);
    RcNpc *rubble = find_npc(11784);
    assert(raid_loc_present(g_w, 42838, rubble->x, rubble->y, 0));

    // The throw, three turns on.
    for (int i = 0; i < 40 && !has_message("Ba-Ba throws a large boulder at you."); i++)
        tick_alive(1);
    assert(has_message("Ba-Ba throws a large boulder at you."));

    // The first dig at 66 %: the leap home 2 after the crossing, the scream
    // 2 after that throwing the raider west to x 22, the rubble broken.
    hit_npc(baba, baba->current_hp - 430, COMBAT_RANGED);
    for (int i = 0; i < 6 && !has_message("Ba-Ba screams and knocks you back!"); i++)
        tick_alive(1);
    assert(has_message("Ba-Ba screams and knocks you back!"));
    baba = toa_room_npc(g_w, room, 1);
    assert(baba && baba->x == bx(39) && baba->y == by(30));
    assert(form_of(baba) == 11780);
    assert(g_w->player.x == bx(22));
    assert(count_npcs(11784) == 0);

    // The volley's five boulders at x 37, one weak, in the middle three
    // lanes.
    for (int i = 0; i < 8 && count_npcs(11782) < 4; i++) tick_alive(1);
    assert(count_npcs(11782) == 4 && count_npcs(11783) == 1);
    RcNpc *weak = find_npc(11783);
    int weak_lane = (weak->y - by(25)) / 3;
    assert(weak->x == bx(37) && weak_lane >= 1 && weak_lane <= 3);
    int weak_x = weak->x;
    tick_alive(1);
    assert(weak->x == weak_x - 1);

    // A boulder reaching the raider knocks them six tiles west and hits them
    // the tick after (lane 0 is never the first weak lane).
    assert(rc_world_relocate_player(g_w, bx(30), by(26), 0));
    bool knocked = false;
    for (int i = 0; i < 12 && !knocked; i++) {
        tick_alive(1);
        knocked = g_w->player.x == bx(24);
    }
    assert(knocked);
    int hp = g_w->player.current_hp;
    tick(1);
    assert(g_w->player.current_hp < hp);

    // The weak boulder breaks.
    RcNpcId weak_uid = weak->uid;
    hit_npc(weak, weak->current_hp, COMBAT_RANGED);
    tick_alive(1);
    weak = rc_npc_resolve(g_w, weak_uid);
    assert(!weak || weak->is_dead);

    // She comes up 46 after the leap (Boulderdash), in her first form.
    for (int i = 0; i < 50 && form_of(toa_room_npc(g_w, room, 1)) == 11780; i++)
        tick_alive(1);
    baba = toa_room_npc(g_w, room, 1);
    assert(form_of(baba) == 11778);

    // The second dig at 33 %; a melee hit after the scream brings her up in
    // her coffin form.
    hit_npc(baba, baba->current_hp - 210, COMBAT_RANGED);
    for (int i = 0; i < 8 && count_messages("Ba-Ba screams and knocks you back!") < 2; i++)
        tick_alive(1);
    assert(count_messages("Ba-Ba screams and knocks you back!") == 2);
    baba = toa_room_npc(g_w, room, 1);
    assert(form_of(baba) == 11780);
    tick_alive(2);
    hit_npc(baba, 1, COMBAT_MELEE_CRUSH);
    tick_alive(1);
    baba = toa_room_npc(g_w, room, 1);
    assert(form_of(baba) == 11779);

    // Her death: removed 4 later, the room complete, the boulders and
    // baboons gone, Osmumten there.
    hit_npc(baba, baba->current_hp, COMBAT_RANGED);
    tick_alive(6);
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Ba-Ba."));
    assert(raid->paths_done & (1u << TOA_PATH_APMEKEN));
    assert(count_npcs(11782) == 0 && count_npcs(11783) == 0 && count_npcs(11781) == 0);
    assert(count_npcs(11689) == 1);
    rc_world_destroy(g_w);
}

static void test_baboons_and_sarcophagi(void) {
    ToaRaid *raid = start_baba(72);
    ToaRoom *room = &raid->rooms[TOA_BABA];
    RcNpc *baba = toa_room_npc(g_w, room, 1);

    // From 75 %: two baboons.
    hit_npc(baba, baba->current_hp - 470, COMBAT_RANGED);
    tick_alive(1);
    assert(count_npcs(11781) == 2);

    // After three throws one goes for the nearest sarcophagus and opens it
    // with three whacks.
    int opened = -1;
    for (int i = 0; i < 150 && opened < 0; i++) {
        tick_alive(1);
        for (int c = 0; c < 8; c++)
            if (raid_loc_present(g_w, 45753, bx(g_coffins[c][0]), by(g_coffins[c][1]), 0))
                opened = c;
    }
    assert(opened >= 0);

    // Jungle Japes: a dying baboon leaves two peels, on its tile and the one
    // north; stepping on one, the raider slips 2 later.
    RcNpc *ba = find_npc(11781);
    assert(ba);
    RcNpcId ba_uid = ba->uid;
    hit_npc(ba, ba->current_hp, COMBAT_RANGED);
    // Where it died (a goer may have stepped on the way).
    ba = rc_npc_resolve(g_w, ba_uid);
    assert(ba && ba->is_dead);
    int px = ba->x, py = ba->y;
    tick_alive(1);
    assert(raid_loc_present(g_w, 45755, px, py, 0));
    assert(raid_loc_present(g_w, 45755, px, py + 1, 0));
    assert(rc_world_relocate_player(g_w, px, py + 1, 0));
    tick_alive(3);
    assert(has_message("You slip and fall on a banana skin!"));
    assert(!raid_loc_present(g_w, 45755, px, py + 1, 0));

    // Her death closes the sarcophagi and clears the peels.
    baba = toa_room_npc(g_w, room, 1);
    hit_npc(baba, baba->current_hp, COMBAT_RANGED);
    tick_alive(6);
    assert(room->flags & TOA_ROOM_COMPLETE);
    int cx = bx(g_coffins[opened][0]), cy = by(g_coffins[opened][1]);
    assert(raid_loc_present(g_w, 45752, cx, cy, 0) && !raid_loc_present(g_w, 45753, cx, cy, 0));
    assert(!raid_loc_present(g_w, 45755, px, py, 0));
    rc_world_destroy(g_w);
}

int main(void) {
    test_fight_and_digs();
    test_baboons_and_sarcophagi();
    puts("test_toa_baba: OK");
    return 0;
}
