// test_toa_kephri — Kephri on installed data: her room at the crystal (a
// 260 shield at raid level 150), the first radial's fireball landing on the
// raider, the first dung strike on S + 29 (the throw west to the wall and
// the dung line behind), the first eggs on S + 67 (Lively Larvae) and their
// agile scarabs,
// both stuns (guardians, swarms healing the shield, the wake), the third
// break into her body with its strike, and her death completing the path.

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

static int kx(int lx) { return toa_room_x(TOA_KEPHRI, lx); }
static int ky(int ly) { return toa_room_y(TOA_KEPHRI, ly); }

static void tick(int n) {
    for (int i = 0; i < n; i++) rc_world_tick(g_w);
}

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

static void interact_until(int obj_id, int x, int y, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, 0, option));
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

static RcNpc *find_npc(int npc_id) {
    for (int i = 0; i < g_w->npc_count; i++) {
        RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && form_of(npc) == npc_id) return npc;
    }
    return NULL;
}

static void hit_npc(RcNpc *npc, int damage) {
    rc_queue_hit_meta(npc->pending_hits, &npc->num_pending_hits, damage, 0, COMBAT_MELEE_STAB,
                      RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0, damage);
    tick_alive(1);
}

static void test_fight(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 91;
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
    interact_until(46155, toa_room_x(TOA_NEXUS, 39), toa_room_y(TOA_NEXUS, 35), 0);
    toa_start_room(g_w, raid, TOA_SCABARAS);
    toa_complete_room(g_w, raid, TOA_SCABARAS);
    toa_land(g_w, raid, TOA_KEPHRI);
    tick_alive(1);
    interact_until(45505, kx(18), ky(32), 0);
    ToaRoom *room = &raid->rooms[TOA_KEPHRI];
    assert(room->flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Kephri."));
    RcTick s = room->started_tick;
    RcNpc *k = toa_room_npc(g_w, room, 1);
    assert(k && form_of(k) == 11719 && k->x == kx(29) && k->y == ky(30));
    assert(k->current_hp == 260);
    assert(raid_loc_present(g_w, 32740, kx(29), ky(30), 0));
    assert(p->x == kx(25) && p->y == ky(32));

    // The first radial on S + 6; its fireball leaves on S + 9 for the tile
    // the raider stands on and lands 4 later.
    while (g_w->tick < s + 10) tick_alive(1);
    RcTick hit_at = 0;
    for (int i = 0; i < 6 && !hit_at; i++) {
        p->current_hp = p->max_hp;
        tick(1);
        if (p->current_hp < p->max_hp) hit_at = g_w->tick;
    }
    assert(hit_at >= s + 13 && hit_at <= s + 14);

    // The first special, on S + 29: a dung strike. The raider at (25, 32)
    // is thrown straight west to the wall; the line falls from the ring at
    // (28, 32) to the tile before them.
    while (g_w->tick < s + 32 && !has_message("Kephri throws you back!")) tick_alive(1);
    assert(has_message("Kephri throws you back!"));
    assert(g_w->tick >= s + 29 && g_w->tick <= s + 30);
    assert(p->x == kx(23) && p->y == ky(32));
    tick_alive(6);
    for (int x = 24; x <= 28; x++) assert(raid_loc_present(g_w, 45504, kx(x), ky(32), 0));
    assert(!raid_loc_present(g_w, 45504, kx(23), ky(32), 0));

    // The first eggs on S + 67, down on S + 71: twelve, two hatching.
    assert(rc_world_relocate_player(g_w, kx(37), ky(26), 0));
    for (int i = 0; i < 90 && count_npcs(11728) + count_npcs(11729) < 12; i++) tick_alive(1);
    assert(g_w->tick >= s + 71 && g_w->tick <= s + 73);
    assert(count_npcs(11728) + count_npcs(11729) == 12);
    // Lively Larvae: 3-6 hatching solo.
    int hatching = count_npcs(11729);
    assert(hatching >= 3 && hatching <= 6);
    // A hatching egg killed pops harmlessly; the others leave agile scarabs
    // 15 after landing.
    RcNpc *egg = find_npc(11729);
    hit_npc(egg, egg->current_hp);
    while (g_w->tick < s + 88) tick_alive(1);
    assert(count_npcs(11727) == hatching - 1);
    assert(count_npcs(11728) + count_npcs(11729) == 0);

    // The first break: stunned, the spitting scarab, swarms healing her.
    k = toa_room_npc(g_w, room, 1);
    hit_npc(k, k->current_hp);
    k = toa_room_npc(g_w, room, 1);
    assert(k && form_of(k) == 11720);
    assert(count_npcs(11725) == 1);
    RcTick d = g_w->tick;
    for (int i = 0; i < 12; i++) tick_alive(1);
    assert(count_npcs(11723) >= 1);
    // A swarm killed does not heal her.
    RcNpc *swarm = find_npc(11723);
    hit_npc(swarm, swarm->current_hp);
    while (g_w->tick < d + 56) tick_alive(1);
    k = toa_room_npc(g_w, room, 1);
    assert(form_of(k) == 11719);
    assert(k->current_hp > 1 && k->current_hp <= 260 * 115 / 100);
    assert(count_npcs(11723) == 0);

    // The second break: the soldier and the arcane scarab; then the wake.
    hit_npc(k, k->current_hp);
    k = toa_room_npc(g_w, room, 1);
    assert(form_of(k) == 11720);
    tick_alive(2);
    assert(count_npcs(11724) == 1 && count_npcs(11726) == 1);
    d = g_w->tick;
    while (g_w->tick < d + 52) tick_alive(1);
    k = toa_room_npc(g_w, room, 1);
    assert(form_of(k) == 11719);

    // The third break: her body (140) and a strike on the same tick.
    int throws = count_messages("Kephri throws you back!");
    hit_npc(k, k->current_hp);
    k = toa_room_npc(g_w, room, 1);
    assert(form_of(k) == 11721);
    assert(k->current_hp == 140 && k->spawn_hp == 140);
    assert(count_messages("Kephri throws you back!") == throws + 1);

    // Her death: the body stays; 3 later her adds and dung go and the path
    // completes.
    tick_alive(3);
    hit_npc(k, k->current_hp);
    k = toa_room_npc(g_w, room, 1);
    assert(k && form_of(k) == 11722);
    tick_alive(4);
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Kephri."));
    assert(raid->paths_done & (1u << TOA_PATH_SCABARAS));
    assert(count_npcs(11725) == 0 && count_npcs(11724) == 0 && count_npcs(11726) == 0);
    assert(count_npcs(11727) == 0);
    assert(!raid_loc_present(g_w, 45504, kx(26), ky(32), 0));
    assert(count_npcs(11689) == 1);
    rc_world_destroy(g_w);
}

int main(void) {
    test_fight();
    puts("test_toa_kephri: OK");
    return 0;
}
