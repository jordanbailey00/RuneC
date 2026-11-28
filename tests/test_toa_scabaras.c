// test_toa_scabaras — the Path of Scabaras on installed data: the build on
// arrival (four pads, their barriers, the memory wall and boards with four
// pairs matched), the start on the crossing, an east pad refusing to work
// before its way in opens, every pad puzzle solved by steps and hits
// (lights-out, addition, simon-says with a wrong plate, obelisks with wrong
// hits), the crawl hole and the stepping stone, scarabs, and the memory game
// completing the room.

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rc-content/content.h"
#include "../rc-content/raids/raid_util.h"
#include "../rc-content/raids/toa.h"
#include "../rc-core/api.h"
#include "../rc-core/combat_hit.h"
#include "../rc-core/dialogue.h"
#include "../rc-core/interaction.h"

static RcWorld *g_w;

enum { LIGHTS = 0, ADDITION, SIMON, OBELISKS };
static const int8_t g_pad_xz[4][2] = {{20, 24}, {20, 36}, {37, 24}, {37, 36}};
static const int8_t g_gate[4][2] = {{29, 38}, {29, 26}, {44, 38}, {44, 26}};
static const int8_t g_ring[8][2] = {{0, 4}, {2, 4}, {4, 4}, {4, 2},
                                    {4, 0}, {2, 0}, {0, 0}, {0, 2}};
static const int8_t g_ring_from[8][2] = {{-1, 4}, {2, 5}, {5, 4}, {5, 2},
                                         {5, 0}, {2, -1}, {-1, 0}, {-1, 2}};
static const uint8_t g_numbers[5][5] = {{1, 9, 5, 4, 3}, {6, 2, 7, 2, 4},
                                        {8, 6, 3, 8, 5}, {7, 6, 4, 1, 1},
                                        {9, 3, 7, 2, 9}};
static const int8_t g_diamond[9][2] = {{0, 2}, {1, 1}, {1, 3}, {2, 0}, {2, 2},
                                       {2, 4}, {3, 1}, {3, 3}, {4, 2}};
static const int8_t g_diamond_from[9][2] = {{-1, 2}, {1, 0}, {1, 4}, {2, -1}, {2, 1},
                                            {2, 5}, {3, 0}, {3, 4}, {5, 2}};
static const int8_t g_obelisks[6][2] = {{0, -1}, {2, -1}, {4, -1}, {0, 5}, {2, 5}, {4, 5}};

static int sx(int lx) { return toa_room_x(TOA_SCABARAS, lx); }
static int sz(int lz) { return toa_room_y(TOA_SCABARAS, lz); }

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

static const char *last_message_with(const char *text) {
    const RcGameMessage *m, *found = NULL;
    for (uint64_t seq = 0; (m = rc_player_next_game_message(&g_w->player, seq));
         seq = m->sequence)
        if (strstr(m->text, text)) found = m;
    return found ? found->text : NULL;
}

static void interact_until(int obj_id, int x, int y, int option) {
    assert(rc_player_interact_object_at(g_w, obj_id, x, y, 0, option));
    tick_alive(1);
    for (int i = 0; i < 40 && rc_interaction_is_active(&g_w->player); i++) tick_alive(1);
    tick_alive(2);
}

static bool loc_at(int loc, int x, int z) { return raid_loc_present(g_w, loc, sx(x), sz(z), 0); }

static int form_of(const RcNpc *npc) {
    const RcNpcDef *def = rc_npc_def_for_npc(g_w, npc);
    return def ? def->id : -1;
}

static RcNpc *npc_at(int x, int z) {
    for (int i = 0; i < g_w->npc_count; i++) {
        RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && npc->x == sx(x) && npc->y == sz(z)) return npc;
    }
    return NULL;
}

static int count_npcs(int npc_id) {
    int n = 0;
    for (int i = 0; i < g_w->npc_count; i++) {
        const RcNpc *npc = &g_w->npcs[i];
        if (npc->active && !npc->is_dead && form_of(npc) == npc_id) n++;
    }
    return n;
}

// One step onto (x, z) from the tile beside it, counted the tick after.
static void step_onto(int x, int z, int fx, int fz) {
    assert(rc_world_relocate_player(g_w, sx(fx), sz(fz), 0));
    tick_alive(1);
    assert(rc_player_walk_to(g_w, sx(x), sz(z)));
    tick_alive(2);
    assert(g_w->player.x == sx(x) && g_w->player.y == sz(z));
}

static int pad_kind(int pad) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    if (loc_at(45344, x, z + 4)) return LIGHTS;
    if (loc_at(45345, x, z)) return ADDITION;
    if (loc_at(45340, x, z + 2)) return SIMON;
    assert(npc_at(x, z - 1));
    return OBELISKS;
}

static void solve_lights(int pad) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    unsigned lit = 0;
    for (int k = 0; k < 8; k++)
        if (loc_at(45384, x + g_ring[k][0], z + g_ring[k][1])) lit |= 1u << k;
    assert(lit != 0xFF);
    unsigned presses = 0;
    for (unsigned set = 0; set < 256 && !presses; set++) {
        unsigned m = lit;
        for (int k = 0; k < 8; k++)
            if (set & (1u << k)) m ^= (1u << k) | (1u << ((k + 1) % 8)) | (1u << ((k + 7) % 8));
        if (m == 0xFF) presses = set ? set : 0x100;
    }
    assert(presses);
    for (int k = 0; k < 8; k++)
        if (presses & (1u << k))
            step_onto(x + g_ring[k][0], z + g_ring[k][1], x + g_ring_from[k][0],
                      z + g_ring_from[k][1]);
    for (int k = 0; k < 8; k++) assert(loc_at(45384, x + g_ring[k][0], z + g_ring[k][1]));
}

static void solve_addition(int pad) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    assert(rc_world_relocate_player(g_w, sx(x - 3), sz(z + 4), 0));
    tick_alive(1);
    interact_until(45339, sx(x - 2), sz(z + 4), 0);
    const char *line = last_message_with("has been hastily chipped into the stone.");
    assert(line);
    const char *num = strstr(line, "<col=ff3045>");
    assert(num);
    int target = atoi(num + strlen("<col=ff3045>"));
    assert(target >= 20 && target <= 45);
    // A subset of the border plates summing to it, each stepped on from
    // outside the board.
    int cells[16][2], froms[16][2], n = 0;
    for (int c = 0; c < 5; c++) {
        cells[n][0] = c; cells[n][1] = 0; froms[n][0] = c; froms[n][1] = -1; n++;
        cells[n][0] = c; cells[n][1] = 4; froms[n][0] = c; froms[n][1] = 5; n++;
    }
    for (int r = 1; r < 4; r++) {
        cells[n][0] = 0; cells[n][1] = r; froms[n][0] = -1; froms[n][1] = r; n++;
        cells[n][0] = 4; cells[n][1] = r; froms[n][0] = 5; froms[n][1] = r; n++;
    }
    int pick = -1;
    for (int set = 1; set < (1 << n) && pick < 0; set++) {
        int sum = 0;
        for (int i = 0; i < n; i++)
            if (set & (1 << i)) sum += g_numbers[cells[i][1]][cells[i][0]];
        if (sum == target) pick = set;
    }
    assert(pick > 0);
    for (int i = 0; i < n; i++)
        if (pick & (1 << i))
            step_onto(x + cells[i][0], z + cells[i][1], x + froms[i][0], z + froms[i][1]);
}

static void simon_show(int pad, int seq[5]) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    assert(rc_world_relocate_player(g_w, sx(x - 3), sz(z + 4), 0));
    tick_alive(1);
    assert(rc_player_interact_object_at(g_w, 45338, sx(x - 2), sz(z + 4), 0, 0));
    int seen = 0, idle = 0;
    for (int t = 0; t < 30 && (seen < 5 || idle < 2); t++) {
        tick_alive(1);
        int shown = -1;
        for (int i = 0; i < 9; i++)
            if (loc_at(45341, x + g_diamond[i][0], z + g_diamond[i][1])) shown = i;
        if (shown >= 0 && (seen == 0 || seq[seen - 1] != shown)) seq[seen++] = shown;
        idle = shown < 0 && seen == 5 ? idle + 1 : 0;
    }
    assert(seen == 5);
}

static void simon_step(int pad, int i) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    step_onto(x + g_diamond[i][0], z + g_diamond[i][1], x + g_diamond_from[i][0],
              z + g_diamond_from[i][1]);
}

static void solve_simon(int pad) {
    int seq[5];
    // A wrong plate first: the hit the tick after, and the sequence gone.
    simon_show(pad, seq);
    int wrong = 0;
    while (wrong == seq[0]) wrong++;
    simon_step(pad, wrong);
    g_w->player.current_hp = g_w->player.max_hp;
    rc_world_tick(g_w);
    assert(g_w->player.current_hp < g_w->player.max_hp);
    simon_show(pad, seq);
    for (int k = 0; k < 5; k++) simon_step(pad, seq[k]);
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    for (int i = 0; i < 9; i++) assert(loc_at(45341, x + g_diamond[i][0], z + g_diamond[i][1]));
}

static void hit_obelisk(RcNpc *ob) {
    rc_queue_hit_meta(ob->pending_hits, &ob->num_pending_hits, 1, 0, COMBAT_RANGED,
                      RC_HIT_SOURCE_PLAYER, 0, g_w->tick, 0, 1);
    tick_alive(3);
}

static void solve_obelisks(int pad) {
    int x = g_pad_xz[pad][0], z = g_pad_xz[pad][1];
    RcNpc *obs[6];
    for (int i = 0; i < 6; i++) {
        obs[i] = npc_at(x + g_obelisks[i][0], z + g_obelisks[i][1]);
        assert(obs[i]);
        assert(form_of(obs[i]) == (i == 2 ? 11699 : 11698));
    }
    // Out of the rocks' way, which start with the first hit.
    assert(rc_world_relocate_player(g_w, sx(x - 3), sz(z + 2), 0));
    int order[5], known = 0, wrong_hits = 0;
    while (known < 5) {
        bool found = false;
        for (int i = 0; i < 6 && !found; i++) {
            bool used = i == 2;
            for (int k = 0; k < known; k++) used |= order[k] == i;
            if (used) continue;
            hit_obelisk(obs[i]);
            if (form_of(obs[i]) == 11699) {
                order[known++] = i;
                found = true;
            } else {
                // Every lit one went out; light the known ones again.
                wrong_hits++;
                for (int k = 0; k < known; k++) assert(form_of(obs[order[k]]) == 11698);
                for (int k = 0; k < known; k++) hit_obelisk(obs[order[k]]);
            }
        }
        assert(found);
    }
    for (int i = 0; i < 6; i++) assert(form_of(obs[i]) == 11699);
    (void)wrong_hits;
}

static void solve_pad(int pad) {
    switch (pad_kind(pad)) {
    case LIGHTS: solve_lights(pad); break;
    case ADDITION: solve_addition(pad); break;
    case SIMON: solve_simon(pad); break;
    case OBELISKS: solve_obelisks(pad); break;
    }
    assert(!loc_at(45335, g_gate[pad][0], g_gate[pad][1]));
}

// The memory boards: x 49 / 51 / 53, south z 24-28, north 36-40.
static int memory_face(int x, int z) {
    for (int n = 1; n <= 9; n++)
        if (loc_at(45365 + n - 1, x, z)) return n;
    return 0;
}

static bool memory_matched(int x, int z) {
    for (int fx = 45386; fx <= 45395; fx++)
        if (loc_at(fx, x, z)) return true;
    return false;
}

static void solve_memory(void) {
    for (int sp = 0; sp < 9; sp++) {
        int ax = 49 + 2 * (sp % 3), az = 24 + 2 * (sp / 3);
        if (memory_matched(ax, az)) continue;
        bool done = false;
        for (int np = 0; np < 9 && !done; np++) {
            int bx = 49 + 2 * (np % 3), bz = 36 + 2 * (np / 3);
            if (memory_matched(bx, bz)) continue;
            step_onto(ax, az, ax + 1, az);
            int n = memory_face(ax, az);
            assert(n > 0);
            step_onto(bx, bz, bx + 1, bz);
            tick_alive(1);
            done = memory_matched(ax, az);
            if (!done) assert(!memory_face(ax, az) && !memory_face(bx, bz));
        }
        assert(done);
    }
}

static void test_room(void) {
    RcWorldConfig cfg = rc_preset_full_game();
    cfg.seed = 81;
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
    assert(toa_room_at(p->x, p->y, p->plane) == TOA_SCABARAS);
    ToaRoom *room = &raid->rooms[TOA_SCABARAS];

    // Built on arrival: the pads' barriers, the memory wall, the boards with
    // four pairs matched, and the four puzzles, one of each.
    int kinds = 0;
    for (int pad = 0; pad < 4; pad++) {
        assert(loc_at(45335, g_gate[pad][0], g_gate[pad][1]));
        kinds |= 1 << pad_kind(pad);
    }
    assert(kinds == 0xF);
    for (int z = 24; z <= 40; z++) assert(loc_at(45335, 55, z));
    int faces = 0;
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 9; i++)
            faces += memory_face(49 + 2 * (i % 3), (b ? 36 : 24) + 2 * (i / 3)) > 0;
    assert(faces == 8);

    // The crossing starts it.
    interact_until(45135, sx(12), sz(26), 0);
    assert(room->flags & TOA_ROOM_STARTED);
    assert(has_message("Challenge started: Path of Scabaras."));
    RcTick s = room->started_tick;

    // An east pad does nothing before its way in opens (the south-east
    // behind Puzzle 1, the west north pad).
    int east = pad_kind(2) != OBELISKS ? 2 : 3;
    int ex = g_pad_xz[east][0], ez = g_pad_xz[east][1];
    switch (pad_kind(east)) {
    case LIGHTS: step_onto(ex, ez + 4, ex - 1, ez + 4); break;
    case ADDITION: step_onto(ex, ez, ex, ez - 1); break;
    case SIMON: step_onto(ex, ez + 2, ex - 1, ez + 2); break;
    }
    assert(has_message("This device won't function yet."));

    // The crawl hole: from beside the south one out on (28,36) 2 later.
    assert(rc_world_relocate_player(g_w, sx(28), sz(28), 0));
    tick_alive(1);
    interact_until(45343, sx(28), sz(29), 0);
    assert(p->x == sx(28) && p->y == sz(36));

    // Every pad, the west first.
    for (int pad = 0; pad < 4; pad++) {
        solve_pad(pad);
        char line[64];
        static const int numbers[4] = {2, 1, 4, 3};
        snprintf(line, sizeof(line), "Puzzle %d has been completed!", numbers[pad]);
        assert(has_message(line));
    }

    // The stepping stone: from three tiles south, onto it and over.
    assert(rc_world_relocate_player(g_w, sx(40), sz(29), 0));
    tick_alive(1);
    interact_until(45396, sx(40), sz(32), 0);
    assert(p->x == sx(40) && p->y == sz(35));

    // Scarabs by now: two at most.
    assert(g_w->tick > s + 33);
    assert(count_npcs(11697) >= 1 && count_npcs(11697) <= 2);

    // The memory game: the wall opens, then the room completes.
    solve_memory();
    tick_alive(2);
    assert(has_message("Puzzle 5 has been completed!"));
    for (int z = 24; z <= 40; z++) assert(!loc_at(45335, 55, z));
    assert(room->flags & TOA_ROOM_COMPLETE);
    assert(has_message("Challenge complete: Path of Scabaras."));
    assert(count_npcs(11697) == 0);
    rc_world_destroy(g_w);
}

int main(void) {
    test_room();
    puts("test_toa_scabaras: OK");
    return 0;
}
