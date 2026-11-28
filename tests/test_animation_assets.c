#include "../rc-viewer/anims.h"
#include <assert.h>
#include <unistd.h>

static int near(float a, float b) { return fabsf(a - b) < 1e-4f; }

// A stacked face moves its MOF1 offset along the posed face's front normal;
// other faces and models without offsets expand as posed.
static void test_posed_mesh_keeps_stacked_face_offsets(void) {
    int16_t flat[] = {0, 0, 0, 100, 0, 0, 0, 0, 100};
    int16_t upright[] = {0, 0, 0, 100, 0, 0, 0, -100, 0};
    uint16_t faces[] = {0, 1, 2, 0, 1, 2};
    float offsets[] = {0.0f, 0.5f};
    float mesh[18];

    AnimModelState state = {.verts = flat, .vert_count = 3};
    anim_update_mesh(mesh, &state, faces, offsets, 2);
    for (int k = 0; k < 3; k++) {
        assert(near(mesh[k * 3 + 1], 0.0f));
        assert(near(mesh[9 + k * 3 + 1], 0.5f));
    }
    assert(near(mesh[12], 100.0f) && near(mesh[17], 100.0f));

    state.verts = upright;  // the same faces posed upright: push follows
    anim_update_mesh(mesh, &state, faces, offsets, 2);
    for (int k = 0; k < 3; k++) {
        assert(near(mesh[k * 3 + 2], 0.0f));
        assert(near(mesh[9 + k * 3 + 2], -0.5f));
    }
    assert(near(mesh[16], 100.0f));

    anim_update_mesh(mesh, &state, faces, NULL, 2);
    assert(near(mesh[11], 0.0f));

    int16_t line[] = {0, 0, 0, 50, 0, 0, 100, 0, 0};  // zero area: unmoved
    state.verts = line;
    anim_update_mesh(mesh, &state, faces, offsets, 2);
    assert(near(mesh[10], 0.0f) && near(mesh[11], 0.0f));
}

// Every attack the visuals table names has to ship in both runtime caches.
static void test_visual_attack_sequences_ship(AnimCache *all) {
    AnimCache *player = anim_cache_load(RC_TEST_SOURCE_DIR "/data/anims/player.anims");
    FILE *table = fopen(RC_TEST_SOURCE_DIR "/content/combat_visuals/visuals.tsv", "r");
    assert(player && table);
    static char line[2048];
    int checked = 0;
    while (fgets(line, sizeof(line), table)) {
        int seq = -1;
        if (strncmp(line, "item|", 5) && strncmp(line, "special|", 8)) continue;
        if (sscanf(line, "%*[^|]|%*[^|]|%*[^|]|%d", &seq) != 1) continue;
        AnimSequence *shared = anim_get_sequence(all, (uint16_t)seq);
        AnimSequence *own = anim_get_sequence(player, (uint16_t)seq);
        if (!shared || !own) fprintf(stderr, "missing attack sequence %d: %s", seq, line);
        assert(shared && own);
        for (int f = 0; f < own->frame_count; f++)
            assert(own->frames[f].frame.framebase_id == 0xFFFF
                   || anim_get_framebase(player, own->frames[f].frame.framebase_id));
        checked++;
    }
    assert(checked > 3000);
    fclose(table);
    table = fopen(RC_TEST_SOURCE_DIR "/content/items/block_anims.tsv", "r");
    assert(table);
    checked = 0;
    while (fgets(line, sizeof(line), table)) {
        int item = 0, seq = -1;
        if (sscanf(line, "%d|%*[^|]|%d", &item, &seq) != 2) continue;
        if (!anim_get_sequence(all, (uint16_t)seq) || !anim_get_sequence(player, (uint16_t)seq))
            fprintf(stderr, "missing block sequence %d: %s", seq, line);
        assert(anim_get_sequence(all, (uint16_t)seq) && anim_get_sequence(player, (uint16_t)seq));
        checked++;
    }
    assert(checked > 1000);
    fclose(table);
    anim_cache_free(player);
}

// Throws empty the hand so the launch graphic can carry the weapon; 512 up is
// an item, so dragon knives keep theirs and need no launch graphic.
static void test_sequences_carry_hand_items(AnimCache *all) {
    AnimSequence *knife = anim_get_sequence(all, 7617);
    AnimSequence *dart = anim_get_sequence(all, 7554);
    AnimSequence *dragon_knife = anim_get_sequence(all, 8194);
    AnimSequence *blowpipe = anim_get_sequence(all, 5061);
    AnimSequence *bow = anim_get_sequence(all, 426);
    assert(knife && dart && dragon_knife && blowpipe && bow);
    assert(knife->right_hand_item == 0 && knife->left_hand_item == -1);
    assert(dart->right_hand_item == 0);
    assert(dragon_knife->right_hand_item == 22804 + 512);
    assert(blowpipe->right_hand_item == 12926 + 512
           && blowpipe->left_hand_item == 0);
    assert(bow->right_hand_item == -1 && bow->left_hand_item == -1);
}

// Little-endian writers for the hand-built v4 file below.
static void put_u8(FILE *f, unsigned v) { fputc((int)(v & 0xFF), f); }
static void put_u16(FILE *f, unsigned v) { put_u8(f, v); put_u8(f, v >> 8); }
static void put_u32(FILE *f, uint32_t v) { put_u16(f, v & 0xFFFF); put_u16(f, v >> 16); }
static void put_f32(FILE *f, float v) { uint32_t b; memcpy(&b, &v, 4); put_u32(f, b); }

// A two-bone rig (root at the origin, child 100 up its x axis) with two
// skeletal sequences: 900 turns the child a quarter about z over the first
// cycle and fades slot 0's faces; 901 (the movement) leaves it straight.
// 900's mask hands bone 1 to the movement.
static const char *write_skeletal_file(void) {
    static char path[] = "/tmp/runec_skeletal_test_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "wb");
    assert(f);
    fwrite("ANM2", 1, 4, f);
    put_u16(f, 4); put_u16(f, 24);
    put_u32(f, 1); put_u32(f, 2); put_u32(f, 0); put_u32(f, 7);
    put_u16(f, 5); put_u8(f, 1); put_u8(f, 5); put_u8(f, 1); put_u8(f, 3);  // framemap 5
    for (int s = 0; s < 2; s++) {
        put_u16(f, 900 + s); put_u16(f, 0); put_u8(f, 0); put_u8(f, 0xFF);
        put_u16(f, 0xFFFF); put_u16(f, 0xFFFF);
        put_u32(f, s ? 0x20000u : 0x10000u); put_u16(f, 0); put_u16(f, 2);
        if (s) {
            put_u8(f, 0);
        } else {
            put_u8(f, 32);
            for (int b = 0; b < 32; b++) put_u8(f, b == 0 ? 0x02 : 0);
        }
    }
    put_u32(f, 1); put_u32(f, 2);
    put_u16(f, 5); put_u16(f, 2); put_u8(f, 1);
    for (int b = 0; b < 2; b++) {
        float defaults[9] = {0, 0, 0, b ? 100.0f : 0, 0, 0, 1, 1, 1};
        float inverse[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, b ? -100.0f : 0, 0, 0};
        put_u16(f, (unsigned)(b ? 0 : 0xFFFF));
        for (int k = 0; k < 9; k++) put_f32(f, defaults[k]);
        for (int k = 0; k < 12; k++) put_f32(f, inverse[k]);
    }
    // clip 0x10000: child rotation z 0 then pi/2; slot 0 alpha +0.5
    put_u32(f, 0x10000u); put_u16(f, 5); put_u8(f, 0); put_u16(f, 2);
    put_u16(f, 1); put_u16(f, 1);
    put_u16(f, 1); put_u8(f, 2); put_u8(f, 1); put_f32(f, 0.0f);
    put_f32(f, 1.5707964f / 65535.0f); put_u16(f, 0); put_u16(f, 65535);
    put_u16(f, 0); put_u8(f, 0); put_u8(f, 0); put_f32(f, 0.5f); put_f32(f, 0.0f);
    // clip 0x20000: nothing animated
    put_u32(f, 0x20000u); put_u16(f, 5); put_u8(f, 0); put_u16(f, 2);
    put_u16(f, 0); put_u16(f, 0);
    fclose(f);
    return path;
}

static void test_skeletal_sequences_skin_models(void) {
    const char *path = write_skeletal_file();
    AnimCache *cache = anim_cache_load(path);
    remove(path);
    assert(cache && cache->rig_count == 1 && cache->clip_count == 2);
    AnimSequence *action = anim_get_sequence(cache, 900);
    AnimSequence *walk = anim_get_sequence(cache, 901);
    assert(action && action->clip && action->frame_count == 2);
    assert(action->frames[1].delay == 1 && action->frames[1].frame.framebase_id == 0xFFFF);
    assert(walk && walk->clip && !walk->maya_mask);
    assert(anim_sequence_game_ticks(action) == 1);

    // Vertex 0 rides the child fully, vertex 1 half, vertex 2 the root.
    int16_t base[] = {200, 0, 0, 200, 0, 0, 50, -5, 7};
    uint8_t labels[] = {0, 0, 0};
    uint8_t face_skins[] = {3, 1};
    uint8_t face_alphas[] = {10, 0};
    uint32_t offsets[] = {0, 1, 2, 3};
    uint8_t bones[] = {1, 1, 0};
    uint8_t weights[] = {255, 128, 255};
    AnimModelState *state = anim_model_state_create_with_faces(labels, 3, face_skins, 2, face_alphas);
    assert(state);
    const AnimFrameBase *fb = anim_get_framebase(cache, 5);
    assert(fb);

    // Without weights the model keeps its base pose.
    assert(anim_apply_skeletal(state, base, fb, action, 1, NULL, 0));
    assert(state->verts[0] == 200 && state->verts[1] == 0);

    anim_model_state_set_skin(state, offsets, bones, weights);
    assert(anim_apply_skeletal(state, base, fb, action, 0, NULL, 0));
    assert(state->verts[0] == 200 && state->verts[1] == 0 && state->verts[2] == 0);
    assert(state->face_alphas[0] == 10 + 127 && state->face_alphas[1] == 0);

    // A quarter turn about the child: (200, 0, 0) becomes (100, 100, 0) in
    // the rig's Y-up space, (100, -100, 0) in model space.
    assert(anim_apply_skeletal(state, base, fb, action, 1, NULL, 0));
    assert(state->verts[0] == 100 && state->verts[1] == -100 && state->verts[2] == 0);
    assert(state->verts[3] == 50 && state->verts[4] == -50);  // half of it
    assert(state->verts[6] == 50 && state->verts[7] == -5 && state->verts[8] == 7);

    // Under the movement, the masked child follows the walk: straight.
    assert(anim_apply_skeletal(state, base, fb, action, 1, walk, 0));
    assert(state->verts[0] == 200 && state->verts[1] == 0);
    assert(!anim_apply_skeletal(state, base, fb, NULL, 0, NULL, 0));

    anim_model_state_free(state);
    anim_cache_free(cache);
}

int main(void) {
    test_posed_mesh_keeps_stacked_face_offsets();
    test_skeletal_sequences_skin_models();
    AnimSequenceFrame frames[] = {{.delay = 30}, {.delay = 0}, {.delay = 35}};
    AnimSequence timed = {.frame_count = 3, .frames = frames};
    assert(anim_sequence_game_ticks(NULL) == 0);
    assert(anim_sequence_game_ticks(&timed) == 3);
    timed.frame_count = 1;
    assert(anim_sequence_game_ticks(&timed) == 1);
    timed.frame_count = 0;
    assert(anim_sequence_game_ticks(&timed) == 0);
    AnimCache empty = {0};
    assert(!anim_get_sequence(NULL, 1));
    assert(!anim_get_sequence(&empty, 1));
    assert(!anim_get_framebase(NULL, 1));
    assert(!anim_get_framebase(&empty, 1));
    AnimSequence seq[] = {{.seq_id = 9}, {.seq_id = 1}, {.seq_id = 4}};
    AnimFrameBase base[] = {{.base_id = 8}, {.base_id = 2}, {.base_id = 5}};
    AnimCache synthetic = {.sequences = seq, .seq_count = 3, .bases = base, .base_count = 3};
    qsort(seq, 3, sizeof(*seq), anim_compare_sequence);
    qsort(base, 3, sizeof(*base), anim_compare_framebase);
    assert(anim_get_sequence(&synthetic, 4) == &seq[1]);
    assert(anim_get_framebase(&synthetic, 5) == &base[1]);
    assert(!anim_get_sequence(&synthetic, 8));
    assert(!anim_get_framebase(&synthetic, 1));

    AnimCache *cache = anim_cache_load(RC_TEST_SOURCE_DIR "/data/anims/all.anims");
    assert(cache && cache->seq_count > 0 && cache->base_count > 0);
    for (int i = 0; i < cache->seq_count; i++) {
        AnimSequence *s = &cache->sequences[i];
        assert(i == 0 || cache->sequences[i - 1].seq_id < s->seq_id);
        assert(anim_get_sequence(cache, s->seq_id) == s);
    }
    for (int i = 0; i < cache->base_count; i++) {
        AnimFrameBase *b = &cache->bases[i];
        assert(i == 0 || cache->bases[i - 1].base_id < b->base_id);
        assert(anim_get_framebase(cache, b->base_id) == b);
    }
    test_visual_attack_sequences_ship(cache);
    test_sequences_carry_hand_items(cache);
    assert(anim_get_sequence(cache, 10501) && "warped sceptre cast missing");
    assert(anim_get_sequence(cache, 12397) && "Eye of Ayak cast missing");
    int casts[] = {1162, 1167, 1978, 1979, 7855, 8972, 8977};
    for (size_t i = 0; i < sizeof(casts) / sizeof(casts[0]); i++) {
        AnimSequence *cast = anim_get_sequence(cache, casts[i]);
        assert(cast && cast->frame_count && "combat cast sequence missing");
        assert(anim_sequence_game_ticks(cast) > 0);
        for (int f = 0; f < cast->frame_count; f++)
            assert(anim_get_framebase(cache, cast->frames[f].frame.framebase_id));
    }
    anim_cache_free(cache);
    puts("Shared animation cache: every sequence/base resolves; missing keys fail explicitly.");
    return 0;
}
