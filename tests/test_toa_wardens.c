// test_toa_wardens — the Wardens on installed data, through every phase:
// phase 1 (the orbs, a blocked gap, the discharges' shot, the obelisk's
// break, Elidinis' Warden surviving), phase 2 (the walk out, the shield in
// its own style, the kneel, the core taking five times over, the stand-up in
// the other style, the end), phase 3 in the next square (Tumeken's Warden at
// 1410, a slam, the four charges with their siphons and staggers, the
// phantoms), the enrage (the heal, a ripped row), its death, the crystal to
// the vault, and leaving.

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
    tick_alive(1);
}

static int px(int room, int x) { return toa_room_x(room, x); }
static int py(int room, int y) { return toa_room_y(room, y); }

static void test_wardens(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 99;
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
    toa_land(g_w, raid, TOA_WARDENS);
    tick_alive(1);
    ToaRoom *room = &raid->rooms[TOA_WARDENS];
    assert(count_npcs(11746) == 1 && count_npcs(11747) == 1 && count_npcs(11750) == 1);
    interact_until(45579, px(TOA_WARDENS, 32), py(TOA_WARDENS, 52), 1, 0);
    assert(room->flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: The Wardens."));
    RcTick s = room->started_tick;

    // Phase 1: orbs down both troughs; the raider blocks the east gap, so
    // Tumeken's Warden charges slower.
    assert(rc_world_relocate_player(g_w, px(TOA_WARDENS, 34), py(TOA_WARDENS, 34), 1));
    tick_alive(4);
    assert(count_npcs(11769) >= 1);
    for (int i = 0; i < 70 && !has_message("A large ball of energy is shot your way..."); i++)
        tick_alive(1);
    assert(has_message("A large ball of energy is shot your way..."));
    assert(g_w->tick < s + 70);

    // The obelisk breaks: the Warden with more charge survives.
    RcNpc *ob = find_npc(11751);
    assert(ob && ob->current_hp == 420);
    hit_npc(ob, ob->current_hp, COMBAT_RANGED);
    tick_alive(3);
    assert(has_message("As Tumeken's Warden falls, Elidinis' Warden powers up!"));
    RcNpc *e = find_npc(11753);
    assert(e && e->current_hp == 225);
    assert(count_npcs(11769) == 0);

    // Phase 2: out of her chamber, then the shield: magic through it, any
    // other style nothing.
    // (She then steps toward a raider more than 4 from her.)
    tick_alive(20);
    assert(e->x >= px(TOA_WARDENS, 21));
    assert(rc_world_relocate_player(g_w, px(TOA_WARDENS, 32), py(TOA_WARDENS, 40), 1));
    hit_npc(e, 50, COMBAT_RANGED);
    assert(e->current_hp == 225);
    hit_npc(e, e->current_hp, COMBAT_MAGIC);
    // The kneel; exposed on K + 5 at 5180, the core on K + 7.
    tick_alive(7);
    assert(form_of(e) == 11755 && e->current_hp == 5180);
    RcNpc *core = find_npc(11771);
    assert(core);
    hit_npc(core, 100, COMBAT_MELEE_STAB);
    assert(e->current_hp == 4680);
    // Back after its time out, standing up in range.
    for (int i = 0; i < 40 && form_of(e) != 11754; i++) tick_alive(1);
    assert(form_of(e) == 11754 && e->current_hp == 225);
    assert(count_npcs(11771) == 0);
    hit_npc(e, 30, COMBAT_MAGIC);
    assert(e->current_hp == 225);
    hit_npc(e, e->current_hp, COMBAT_RANGED);
    tick_alive(7);
    core = find_npc(11771);
    assert(core);
    hit_npc(core, 4680 / 5, COMBAT_MELEE_STAB);
    assert(has_message("Elidinis' Warden uses the last of its power to restore Tumeken's Warden!"));

    // Phase 3 in the next square, 15 later.
    tick_alive(16);
    ToaRoom *core_room = &raid->rooms[TOA_WARDENS_CORE];
    assert(core_room->flags & TOA_ROOM_STARTED);
    assert(toa_room_at(p->x, p->y, p->plane) == TOA_WARDENS_CORE);
    RcNpc *t = find_npc(11762);
    assert(t && t->current_hp == 1410);
    // The first slam is east: a raider east of the middle is hit.
    assert(rc_world_relocate_player(g_w, px(TOA_WARDENS_CORE, 36), py(TOA_WARDENS_CORE, 41), 1));
    bool slammed = false;
    for (int i = 0; i < 14 && !slammed; i++) {
        p->current_hp = p->max_hp;
        rc_world_tick(g_w);
        slammed = p->current_hp < p->max_hp;
    }
    assert(slammed);
    assert(rc_world_relocate_player(g_w, px(TOA_WARDENS_CORE, 32), py(TOA_WARDENS_CORE, 41), 1));

    // The four charges: siphons emptied by melee, then the stagger.
    static const int lines[4] = {80, 60, 40, 20};
    for (int c = 0; c < 4; c++) {
        t = find_npc(11762);
        if (!t) t = find_npc(11764);
        assert(t);
        int line = 1410 * lines[c] / 100;
        if (t->current_hp > line) hit_npc(t, t->current_hp - line + 10, COMBAT_RANGED);
        for (int i = 0; i < 20 && count_npcs(11772) == 0; i++) tick_alive(1);
        assert(count_npcs(11772) == 4 + c);
        int before = find_npc(11764)->current_hp;
        RcNpc *sp;
        while ((sp = find_npc(11772)) != NULL) hit_npc(sp, 1, COMBAT_MELEE_SLASH);
        tick_alive(3);
        t = find_npc(11762);
        assert(t && t->current_hp <= before - 70);
        if (c == 1) assert(count_npcs(11774) == 1);
        if (c == 2) assert(count_npcs(11775) == 1);
    }

    // To 5 %: the enrage, a fifth of the pool back; the back row goes.
    t = find_npc(11762);
    int five = 1410 * 5 / 100;
    hit_npc(t, t->current_hp - five + 1, COMBAT_RANGED);
    assert(t->current_hp >= five + 1410 / 5 - 1);
    tick_alive(8);
    assert(raid_loc_present(g_w, 26209, px(TOA_WARDENS_CORE, 32), py(TOA_WARDENS_CORE, 45), 1));

    // Its death: the challenge completes; the crystal 13 later.
    // (A margin over its hitpoints: it regenerates while the hit is queued.)
    hit_npc(t, t->current_hp + 20, COMBAT_RANGED);
    assert(core_room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: The Wardens."));
    tick_alive(14);
    assert(raid_loc_present(g_w, 45138, px(TOA_WARDENS_CORE, 32), py(TOA_WARDENS_CORE, 34), 1));

    // To the vault, and out.
    assert(rc_world_relocate_player(g_w, px(TOA_WARDENS_CORE, 32), py(TOA_WARDENS_CORE, 37), 1));
    tick_alive(1);
    interact_until(45138, px(TOA_WARDENS_CORE, 32), py(TOA_WARDENS_CORE, 34), 1, 0);
    tick_alive(4);
    assert(toa_room_at(p->x, p->y, p->plane) == TOA_VAULT);
    RcNpc *osm = find_npc(11693);
    assert(osm);
    rc_player_interact_npc(g_w, (int)osm->uid, 2);
    tick_alive(1);
    for (int i = 0; i < 30 && rc_interaction_is_active(p); i++) tick_alive(1);
    tick_alive(1);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick_alive(6);
    assert(!raid->in_raid);
    rc_world_destroy(g_w);
}

int main(void) {
    test_wardens();
    puts("test_toa_wardens: OK");
    return 0;
}
