// test_toa_spirit — the Helpful Spirit on installed data: none before two
// paths; after the second it waits in the Nexus and its Claim gives the
// restore bundle at Need Some Help?'s recorded sizes, once; after the fourth
// it is back for one more.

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

static void tick(int n) {
    for (int i = 0; i < n; i++) rc_world_tick(g_w);
}

static void interact_until(int obj_id, int x, int y, int plane, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, plane, option));
    tick(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick(1);
    tick(2);
}

static int form_of(const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(g_w, npc);
    return def ? def->id : -1;
}

static RcNpc *find_npc(int npc_id) {
    for (int i = 0; i < g_w->npc_count; i++) {
        RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && form_of(npc) == npc_id) return npc;
    }
    return NULL;
}

// A boss done; Osmumten's Proceed back to the Nexus.
static void boss_done(ToaRaid *raid, int room) {
    toa_land(g_w, raid, room);
    tick(1);
    toa_start_room(g_w, raid, room);
    toa_complete_room(g_w, raid, room);
    RcNpc *osm = find_npc(11689);
    assert(osm);
    assert(rc_world_relocate_player(g_w, osm->x + 1, osm->y, osm->plane));
    tick(1);
    rc_player_interact_npc(g_w, (int)osm->uid, 2);
    for (int i = 0; i < 12; i++) tick(1);
    assert(toa_room_at(g_w->player.x, g_w->player.y, g_w->player.plane) == TOA_NEXUS);
}

static void claim(void) {
    RcNpc *spirit = find_npc(11694);
    assert(spirit);
    rc_player_interact_npc(g_w, (int)spirit->uid, 0);
    tick(1);
    for (int i = 0; i < 30 && rc_interaction_is_active(&g_w->player); i++) tick(1);
    tick(1);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick(2);
}

int main(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 101;
    g_w = rc_world_create_config(&cfg);
    assert(g_w && rc_world_install_content(g_w, rc_content_register_all));
    assert(rc_world_relocate_player(g_w, 3359, 9113, 0));
    interact_until(46089, 3357, 9112, 0, 0);
    assert(rc_player_widget_action(g_w, RC_CHOICE_WIDGET, 0, 0));
    tick(2);
    ToaRaid *raid = toa_raid(g_w);
    assert(!find_npc(11694));

    boss_done(raid, TOA_ZEBAK);
    assert(!find_npc(11694));
    boss_done(raid, TOA_BABA);
    // After two paths: the spirit and its restore bundle.
    claim();
    RcPlayer *p = &g_w->player;
    assert(raid_inventory_count(p, 27315) == 4);   // nectar (4)
    assert(raid_inventory_count(p, 27327) == 4);   // tears of Elidinis (4)
    assert(raid_inventory_count(p, 27347) == 1);   // ambrosia (2)
    assert(raid_inventory_count(p, 27323) == 1);   // silk dressing (2)
    assert(raid_inventory_count(p, 27335) == 1);   // blessed crystal scarab (2)
    tick(1);
    assert(!find_npc(11694));

    // After four, once more.
    boss_done(raid, TOA_KEPHRI);
    assert(!find_npc(11694));
    boss_done(raid, TOA_AKKHA);
    assert(find_npc(11694));
    rc_world_destroy(g_w);
    puts("test_toa_spirit: OK");
    return 0;
}
