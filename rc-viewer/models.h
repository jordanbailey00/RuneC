// Loads models from .models MDL2/MDL3 binary for Raylib rendering.
// RuneC raylib model loader.

#ifndef RC_MODELS_H
#define RC_MODELS_H

#include "../rc-core/io.h"
#include "raylib.h"
#include "atlas_mips.h"
#include "streaming.h"
#include "viewer_logging.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MDL2_MAGIC 0x4D444C32
#define MDL3_MAGIC 0x4D444C33
#define ATLS_MAGIC 0x41544C53
#ifndef TANM_MAGIC
#define TANM_MAGIC 0x4D4E4154
#endif
#ifndef TANM_VERSION
#define TANM_VERSION 1
#endif
#define MUV1_MAGIC 0x3156554D
#define MFA1_MAGIC 0x3141464D
#define MOF1_MAGIC 0x31464F4D
#define MSK1_MAGIC 0x314B534D
#define MODEL_ID_INDEX_MAX 20000

typedef struct {
    uint32_t texture_id;
    uint16_t x, y, w, h;
    uint8_t direction;
    uint8_t speed;
    uint16_t pad;
} ModelTextureAnimRow;

typedef struct {
    uint8_t textured;
    uint16_t tex_a, tex_b, tex_c;
    float u_base, v_base, u_scale, v_scale, repeat_v_margin;
} ModelFaceUvInfo;

typedef struct {
    uint32_t model_id;
    Model model;
    Mesh cpu_mesh;
    int loaded;
    int uploaded;
    float *rest_verts;
    float *rest_texcoords;
    unsigned char *rest_colors;
    int16_t *base_verts;
    uint8_t *vertex_skins;
    uint16_t *face_indices;
    uint8_t *face_priorities;
    uint8_t *face_alphas;
    uint8_t *face_skins;
    float *face_offsets;  // stacked-face offsets (MOF1), NULL when none
    // Skeletal weights (MSK1), NULL when none: base vertex v's bones and
    // 0-255 weights are skin_bones/skin_weights[skin_offsets[v]
    // .. skin_offsets[v + 1]).
    uint32_t *skin_offsets;
    uint8_t *skin_bones;
    uint8_t *skin_weights;
    ModelFaceUvInfo *face_uvs;
    int base_vert_count;
    int face_count;
} ModelEntry;

typedef struct {
    ModelEntry *entries;
    int *index_by_id;
    Texture2D atlas_texture;
    unsigned char *atlas_base_pixels;
    unsigned char *atlas_pixels;
    unsigned char *atlas_mips;  // base atlas mip levels 1+ (atlas_mips.h)
    ModelTextureAnimRow *texture_anims;
    int atlas_width;
    int atlas_height;
    int texture_anim_count;
    float texture_anim_ticks;
    int count;
    int index_limit;
    int has_textures;
    int owns_atlas_texture;
    int loaded;
    double cpu_decode_ms;
    double gpu_upload_ms;
} ModelSet;

static void models_free(ModelSet *set);

static size_t model_entry_upload_bytes(const ModelEntry *entry) {
    if (!entry || !entry->loaded || entry->uploaded
            || entry->cpu_mesh.vertexCount <= 0)
        return 0;
    size_t per_vertex = 3u * sizeof(float) + 3u * sizeof(float)
                      + 4u * sizeof(unsigned char);
    if (entry->cpu_mesh.texcoords)
        per_vertex += 2u * sizeof(float);
    return (size_t)entry->cpu_mesh.vertexCount * per_vertex;
}

static size_t models_upload_bytes(const ModelSet *set) {
    size_t total = 0;
    if (!set)
        return 0;
    if (set->has_textures && set->atlas_texture.id <= 0
            && set->atlas_base_pixels && set->atlas_width > 0
            && set->atlas_height > 0) {
        total = atlas_texture_bytes(set->atlas_width, set->atlas_height);
    }
    for (int i = 0; i < set->count; i++) {
        size_t bytes = model_entry_upload_bytes(&set->entries[i]);
        if (SIZE_MAX - total < bytes)
            return SIZE_MAX;
        total += bytes;
    }
    return total;
}

static int models_upload_budgeted(ModelSet *set, Texture2D shared_atlas,
                                  int *cursor, size_t used_bytes,
                                  size_t budget_bytes,
                                  size_t *uploaded_bytes) {
    if (!set || !set->loaded)
        return 0;
    if (uploaded_bytes)
        *uploaded_bytes = 0;
    double started_ms = viewer_streaming_now_ms();

    if (shared_atlas.id > 0) {
        set->atlas_texture = shared_atlas;
        set->owns_atlas_texture = 0;
    } else if (set->has_textures && set->atlas_texture.id <= 0
            && set->atlas_base_pixels && set->atlas_width > 0
            && set->atlas_height > 0) {
        size_t bytes = atlas_texture_bytes(set->atlas_width,
                                           set->atlas_height);
        if (!viewer_streaming_upload_budget_admit(
                used_bytes, bytes, budget_bytes)) {
            return 1;
        }
        free(set->atlas_mips);
        set->atlas_mips = NULL;
        set->atlas_texture = atlas_load_texture(
            set->atlas_base_pixels, set->atlas_width, set->atlas_height,
            &set->atlas_mips);
        if (set->atlas_texture.id <= 0)
            return 0;
        set->owns_atlas_texture = 1;
        used_bytes += bytes;
        if (uploaded_bytes)
            *uploaded_bytes += bytes;
    }

    Texture2D atlas = set->atlas_texture;
    int i = cursor ? *cursor : 0;
    if (i < 0)
        i = 0;
    for (; i < set->count; i++) {
        ModelEntry *entry = &set->entries[i];
        if (!entry->loaded || entry->uploaded)
            continue;
        if (entry->cpu_mesh.vertexCount > 0 && !entry->cpu_mesh.vertices)
            return 0;
        size_t bytes = model_entry_upload_bytes(entry);
        if (!viewer_streaming_upload_budget_admit(
                used_bytes, bytes, budget_bytes)) {
            break;
        }
        UploadMesh(&entry->cpu_mesh, false);
        entry->model = LoadModelFromMesh(entry->cpu_mesh);
        entry->cpu_mesh = (Mesh){0};
        entry->uploaded = entry->model.meshCount > 0;
        if (!entry->uploaded)
            return 0;
        if (set->has_textures && atlas.id > 0) {
            entry->model.materials[0].maps[MATERIAL_MAP_DIFFUSE].texture =
                atlas;
        }
        used_bytes += bytes;
        if (uploaded_bytes)
            *uploaded_bytes += bytes;
    }
    if (cursor)
        *cursor = i;
    set->gpu_upload_ms += viewer_streaming_now_ms() - started_ms;
    return 1;
}

static int models_upload_with_shared_atlas(ModelSet *set,
                                           Texture2D shared_atlas) {
    int cursor = 0;
    size_t uploaded = 0;
    if (!models_upload_budgeted(set, shared_atlas, &cursor, 0, SIZE_MAX,
                                &uploaded)) {
        return 0;
    }
    return cursor >= set->count;
}

static void models_load_texture_anims(ModelSet *set, const char *atlas_path) {
    if (!set || !atlas_path) return;

    char tanm_path[1024];
    strncpy(tanm_path, atlas_path, sizeof(tanm_path) - 1);
    tanm_path[sizeof(tanm_path) - 1] = '\0';
    char *dot = strrchr(tanm_path, '.');
    if (dot) strcpy(dot, ".tanim");

    FILE *f = rc_asset_fopen(tanm_path, "rb");
    if (!f) return;

    uint32_t magic, version, count;
    if (!rc_read_exact(f, &magic, sizeof(magic), 1, tanm_path, "tanim magic")
            || !rc_read_exact(f, &version, sizeof(version), 1, tanm_path,
                              "tanim version")
            || !rc_read_exact(f, &count, sizeof(count), 1, tanm_path,
                              "tanim count")
            || magic != TANM_MAGIC || version != TANM_VERSION) {
        rc_asset_close(f);
        return;
    }

    set->texture_anims = calloc(count, sizeof(*set->texture_anims));
    if (count > 0 && !set->texture_anims) {
        rc_asset_close(f);
        return;
    }
    set->texture_anim_count = (int)count;
    for (uint32_t i = 0; i < count; i++) {
        if (!rc_read_exact(f, &set->texture_anims[i],
                           sizeof(set->texture_anims[i]), 1, tanm_path,
                           "tanim row")) {
            free(set->texture_anims);
            set->texture_anims = NULL;
            set->texture_anim_count = 0;
            rc_asset_close(f);
            return;
        }
    }
    rc_asset_close(f);
    fprintf(stderr, "models atlas anim: %d animated cells loaded from %s\n",
            set->texture_anim_count, tanm_path);
}

static void models_update_texture_anims(ModelSet *set, float dt) {
    if (!set || !set->atlas_pixels || !set->atlas_base_pixels
            || set->atlas_texture.id <= 0 || set->texture_anim_count <= 0)
        return;

    set->texture_anim_ticks += dt * 50.0f;
    // Each frame rewrites and uploads only the animated cells; the rest of
    // atlas_pixels stays equal to the base atlas.
    int uploaded = 1;
    for (int r = 0; r < set->texture_anim_count; r++) {
        ModelTextureAnimRow *row = &set->texture_anims[r];
        if (row->w == 0 || row->h == 0
                || row->x + row->w > set->atlas_width
                || row->y + row->h > set->atlas_height
                || row->speed == 0)
            continue;

        int shift = (int)(set->texture_anim_ticks * (float)row->speed);
        int pad = 0, center_h = row->h;
        int vertical = row->direction == 1 || row->direction == 3;
        if (vertical) {
            pad = row->pad;
            if (pad * 2 >= row->h) pad = 0;
            center_h = row->h - pad * 2;
            if (center_h <= 0) center_h = row->h;
            shift %= center_h;
            if (row->direction == 1) shift = -shift;
        } else if (row->direction == 2 || row->direction == 4) {
            shift %= row->w;
            if (row->direction == 2) shift = -shift;
        } else {
            continue;
        }
        size_t at = ((size_t)row->y * set->atlas_width + row->x) * 4;
        atlas_scroll_rect(set->atlas_pixels + at, set->atlas_width,
                          set->atlas_base_pixels + at, set->atlas_width,
                          row->w, row->h, pad, center_h, vertical, shift);
        uploaded &= atlas_upload_rect(set->atlas_texture, set->atlas_pixels,
                                      set->atlas_width, row->x, row->y,
                                      row->w, row->h);
        atlas_scroll_mips(set->atlas_texture, set->atlas_mips,
                          set->atlas_width, set->atlas_height, row->x, row->y,
                          row->w, row->h, pad, center_h, vertical, shift);
    }
    if (!uploaded)
        UpdateTexture(set->atlas_texture, set->atlas_pixels);
}

static int model_id_filter_contains(const uint32_t *ids, int id_count, uint32_t id) {
    if (!ids) return 1;
    if (id_count <= 0) return 0;
    for (int i = 0; i < id_count; i++)
        if (ids[i] == id) return 1;
    return 0;
}

static ModelEntry *model_find(ModelSet *set, uint32_t id) {
    if (!set) return NULL;
    if (id < (uint32_t)set->index_limit && set->index_by_id) {
        int idx = set->index_by_id[id];
        if (idx >= 0 && idx < set->count) return &set->entries[idx];
    }
    for (int i = 0; i < set->count; i++)
        if (set->entries[i].model_id == id && set->entries[i].loaded) return &set->entries[i];
    return NULL;
}

static float model_clamp_uv(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float model_repeat_uv_with_margin(float v, float margin) {
    if (margin <= 0.0f)
        return model_clamp_uv(v);
    while (v < -margin) v += 1.0f;
    while (v > 1.0f + margin) v -= 1.0f;
    if (v < -margin) return -margin;
    if (v > 1.0f + margin) return 1.0f + margin;
    return v;
}

static void model_project_uvs_for_face(const int16_t *verts,
                                       int tri_a, int tri_b, int tri_c,
                                       int tex_a, int tex_b, int tex_c,
                                       float *u, float *v) {
    u[0] = 0.0f; u[1] = 1.0f; u[2] = 0.0f;
    v[0] = 0.0f; v[1] = 0.0f; v[2] = 1.0f;

    float v1x = (float)verts[tex_a * 3];
    float v1y = (float)verts[tex_a * 3 + 1];
    float v1z = (float)verts[tex_a * 3 + 2];
    float v2x = (float)verts[tex_b * 3] - v1x;
    float v2y = (float)verts[tex_b * 3 + 1] - v1y;
    float v2z = (float)verts[tex_b * 3 + 2] - v1z;
    float v3x = (float)verts[tex_c * 3] - v1x;
    float v3y = (float)verts[tex_c * 3 + 1] - v1y;
    float v3z = (float)verts[tex_c * 3 + 2] - v1z;
    float v4x = (float)verts[tri_a * 3] - v1x;
    float v4y = (float)verts[tri_a * 3 + 1] - v1y;
    float v4z = (float)verts[tri_a * 3 + 2] - v1z;
    float v5x = (float)verts[tri_b * 3] - v1x;
    float v5y = (float)verts[tri_b * 3 + 1] - v1y;
    float v5z = (float)verts[tri_b * 3 + 2] - v1z;
    float v6x = (float)verts[tri_c * 3] - v1x;
    float v6y = (float)verts[tri_c * 3 + 1] - v1y;
    float v6z = (float)verts[tri_c * 3 + 2] - v1z;

    float v7x = v2y * v3z - v2z * v3y;
    float v7y = v2z * v3x - v2x * v3z;
    float v7z = v2x * v3y - v2y * v3x;

    float v8x = v3y * v7z - v3z * v7y;
    float v8y = v3z * v7x - v3x * v7z;
    float v8z = v3x * v7y - v3y * v7x;
    float denom = v8x * v2x + v8y * v2y + v8z * v2z;
    if (fabsf(denom) < 1.0e-6f)
        return;
    float inv = 1.0f / denom;
    u[0] = (v8x * v4x + v8y * v4y + v8z * v4z) * inv;
    u[1] = (v8x * v5x + v8y * v5y + v8z * v5z) * inv;
    u[2] = (v8x * v6x + v8y * v6y + v8z * v6z) * inv;

    v8x = v2y * v7z - v2z * v7y;
    v8y = v2z * v7x - v2x * v7z;
    v8z = v2x * v7y - v2y * v7x;
    denom = v8x * v3x + v8y * v3y + v8z * v3z;
    if (fabsf(denom) < 1.0e-6f)
        return;
    inv = 1.0f / denom;
    v[0] = (v8x * v4x + v8y * v4y + v8z * v4z) * inv;
    v[1] = (v8x * v5x + v8y * v5y + v8z * v5z) * inv;
    v[2] = (v8x * v6x + v8y * v6y + v8z * v6z) * inv;
}

static void models_recompute_texture_uvs_from_vertices(ModelEntry *entry,
                                                       const int16_t *verts) {
    if (!entry || !entry->loaded || !entry->face_uvs || !verts)
        return;
    Mesh *mesh = &entry->model.meshes[0];
    if (!mesh->texcoords || !entry->face_indices)
        return;
    for (int fi = 0; fi < entry->face_count; fi++) {
        ModelFaceUvInfo *info = &entry->face_uvs[fi];
        if (!info->textured)
            continue;
        int tri_a = entry->face_indices[fi * 3];
        int tri_b = entry->face_indices[fi * 3 + 1];
        int tri_c = entry->face_indices[fi * 3 + 2];
        if (tri_a >= entry->base_vert_count || tri_b >= entry->base_vert_count
                || tri_c >= entry->base_vert_count
                || info->tex_a >= entry->base_vert_count
                || info->tex_b >= entry->base_vert_count
                || info->tex_c >= entry->base_vert_count)
            continue;
        float u[3], v[3];
        model_project_uvs_for_face(verts, tri_a, tri_b, tri_c,
                                   info->tex_a, info->tex_b, info->tex_c,
                                   u, v);
        for (int j = 0; j < 3; j++) {
            float cu = model_clamp_uv(u[j]);
            float cv = model_repeat_uv_with_margin(v[j],
                                                   info->repeat_v_margin);
            int out = (fi * 3 + j) * 2;
            mesh->texcoords[out] = info->u_base + cu * info->u_scale;
            mesh->texcoords[out + 1] = info->v_base + cv * info->v_scale;
        }
    }
    UpdateMeshBuffer(*mesh, 1, mesh->texcoords,
                     mesh->vertexCount * 2 * sizeof(float), 0);
}

static ModelSet *models_load_filtered_with_shared_atlas(
    const char *path, const uint32_t *ids, int id_count,
    Texture2D shared_atlas, int cpu_only_shared) {
    double load_started_ms = viewer_streaming_now_ms();
    FILE *f = rc_asset_fopen(path, "rb");
    if (!f) { fprintf(stderr, "models: can't open %s\n", path); return NULL; }

    uint32_t magic, count;
    if (!rc_read_exact(f, &magic, sizeof(magic), 1, path, "model magic")
            || (magic != MDL2_MAGIC && magic != MDL3_MAGIC)) {
        fprintf(stderr, "models: bad magic\n");
        rc_asset_close(f);
        return NULL;
    }
    int has_tex = (magic == MDL3_MAGIC);
    if (!rc_read_exact(f, &count, sizeof(count), 1, path, "model count")) {
        rc_asset_close(f);
        return NULL;
    }
    uint32_t *offsets = malloc(count * 4);
    if (!offsets
            || !rc_read_exact(f, offsets, sizeof(offsets[0]), count, path, "model offsets")) {
        free(offsets);
        rc_asset_close(f);
        return NULL;
    }

    ModelSet *set = calloc(1, sizeof(ModelSet));
    if (!set) {
        free(offsets);
        rc_asset_close(f);
        return NULL;
    }
    set->entries = calloc(count, sizeof(ModelEntry));
    set->index_limit = MODEL_ID_INDEX_MAX;
    set->index_by_id = malloc(sizeof(int) * set->index_limit);
    if (!set->entries || !set->index_by_id) {
        free(offsets);
        rc_asset_close(f);
        models_free(set);
        return NULL;
    }
    for (int i = 0; i < set->index_limit; i++) set->index_by_id[i] = -1;
    set->count = (int)count;
    set->has_textures = has_tex;

    if (has_tex && shared_atlas.id > 0) {
        set->atlas_texture = shared_atlas;
    } else if (has_tex && cpu_only_shared != 1) {
        char atlas_path[1024];
        strncpy(atlas_path, path, sizeof(atlas_path) - 1);
        atlas_path[sizeof(atlas_path) - 1] = '\0';
        char *dot = strrchr(atlas_path, '.');
        if (dot) strcpy(dot, ".atlas");

        FILE *af = rc_asset_fopen(atlas_path, "rb");
        if (af) {
            uint32_t atlas_magic, width, height;
            if (rc_read_exact(af, &atlas_magic, sizeof(atlas_magic), 1, atlas_path, "atlas magic")
                    && atlas_magic == ATLS_MAGIC
                    && rc_read_exact(af, &width, sizeof(width), 1, atlas_path, "atlas width")
                    && rc_read_exact(af, &height, sizeof(height), 1, atlas_path, "atlas height")) {
                size_t sz = (size_t)width * height * 4;
                unsigned char *pixels = malloc(sz);
                if (pixels
                        && rc_read_exact(af, pixels, sizeof(unsigned char), sz, atlas_path, "atlas pixels")) {
                    set->atlas_width = (int)width;
                    set->atlas_height = (int)height;
                    set->atlas_base_pixels = malloc(sz);
                    set->atlas_pixels = malloc(sz);
                    if (set->atlas_base_pixels && set->atlas_pixels) {
                        memcpy(set->atlas_base_pixels, pixels, sz);
                        memcpy(set->atlas_pixels, pixels, sz);
                        models_load_texture_anims(set, atlas_path);
                    } else {
                        free(set->atlas_base_pixels);
                        free(set->atlas_pixels);
                        set->atlas_base_pixels = NULL;
                        set->atlas_pixels = NULL;
                    }
                    fprintf(stderr, "models atlas: %ux%u loaded from %s\n",
                            width, height, atlas_path);
                }
                free(pixels);
            }
            rc_asset_close(af);
        } else {
            fprintf(stderr, "models atlas: can't open %s\n", atlas_path);
        }
    }

    long model_file_end = 0;
    long model_file_pos = ftell(f);
    if (model_file_pos >= 0 && fseek(f, 0, SEEK_END) == 0) {
        model_file_end = ftell(f);
        fseek(f, model_file_pos, SEEK_SET);
    }

    int loaded_count = 0;
    for (uint32_t m = 0; m < count; m++) {
        if (!rc_seek(f, offsets[m], SEEK_SET, path, "model offset table")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        uint32_t mid; uint16_t evc, fc, bvc;
        if (!rc_read_exact(f, &mid, sizeof(mid), 1, path, "model id")
                || !rc_read_exact(f, &evc, sizeof(evc), 1, path, "model expanded vertex count")
                || !rc_read_exact(f, &fc, sizeof(fc), 1, path, "model face count")
                || !rc_read_exact(f, &bvc, sizeof(bvc), 1, path, "model base vertex count")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        if (!model_id_filter_contains(ids, id_count, mid)) continue;

        int vc = (int)evc, tc = (int)fc;
        float *verts = malloc(vc * 3 * sizeof(float));
        if (!verts
                || !rc_read_exact(f, verts, sizeof(float), vc * 3, path, "model vertices")) {
            free(verts);
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        unsigned char *colors = malloc(vc * 4);
        if (!colors
                || !rc_read_exact(f, colors, sizeof(unsigned char), vc * 4, path, "model colors")) {
            free(verts);
            free(colors);
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        float *texcoords = NULL;
        if (has_tex) {
            texcoords = malloc(vc * 2 * sizeof(float));
            if (!texcoords
                    || !rc_read_exact(f, texcoords, sizeof(float), vc * 2, path, "model texcoords")) {
                free(verts);
                free(colors);
                free(texcoords);
                free(offsets);
                rc_asset_close(f);
                models_free(set);
                return NULL;
            }
        }

        // OSRS units -> tile units, flip Z for Raylib
        for (int i = 0; i < vc; i++) {
            verts[i*3]   /=  128.0f;
            verts[i*3+1] /=  128.0f;
            verts[i*3+2] /= -128.0f;
        }
        float *rest_verts = malloc(vc * 3 * sizeof(float));
        if (!rest_verts) {
            free(verts);
            free(colors);
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        memcpy(rest_verts, verts, vc * 3 * sizeof(float));
        unsigned char *rest_colors = malloc((size_t)vc * 4);
        if (!rest_colors) {
            free(verts);
            free(colors);
            free(rest_verts);
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        memcpy(rest_colors, colors, (size_t)vc * 4);

        Mesh mesh = {0};
        mesh.vertexCount = vc;
        mesh.triangleCount = tc;
        mesh.vertices = verts;
        mesh.colors = colors;
        mesh.texcoords = texcoords;
        mesh.normals = calloc(vc * 3, sizeof(float));
        for (int i = 0; i < tc; i++) {
            int i0 = i*3, i1 = i*3+1, i2 = i*3+2;
            float ax = verts[i1*3]-verts[i0*3], ay = verts[i1*3+1]-verts[i0*3+1], az = verts[i1*3+2]-verts[i0*3+2];
            float bx = verts[i2*3]-verts[i0*3], by = verts[i2*3+1]-verts[i0*3+1], bz = verts[i2*3+2]-verts[i0*3+2];
            float nx = ay*bz-az*by, ny = az*bx-ax*bz, nz = ax*by-ay*bx;
            float len = sqrtf(nx*nx+ny*ny+nz*nz);
            if (len > 1e-4f) { nx/=len; ny/=len; nz/=len; }
            for (int j = 0; j < 3; j++) {
                mesh.normals[(i*3+j)*3] = nx; mesh.normals[(i*3+j)*3+1] = ny; mesh.normals[(i*3+j)*3+2] = nz;
            }
        }
        // Animation data
        int16_t *bv = malloc(bvc * 3 * sizeof(int16_t));
        if (!bv
                || !rc_read_exact(f, bv, sizeof(int16_t), bvc * 3, path, "model base vertices")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        uint8_t *skins = malloc(bvc);
        if (!skins
                || !rc_read_exact(f, skins, sizeof(uint8_t), bvc, path, "model vertex skins")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        uint16_t *fi = malloc(tc * 3 * sizeof(uint16_t));
        if (!fi
                || !rc_read_exact(f, fi, sizeof(uint16_t), tc * 3, path, "model face indices")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }
        uint8_t *pri = malloc(tc);
        if (!pri
                || !rc_read_exact(f, pri, sizeof(uint8_t), tc, path, "model priorities")) {
            free(offsets);
            rc_asset_close(f);
            models_free(set);
            return NULL;
        }

        ModelFaceUvInfo *face_uvs = NULL;
        uint8_t *face_alphas = NULL;
        uint8_t *face_skins = NULL;
        float *face_offsets = NULL;
        uint32_t *skin_offsets = NULL;
        uint8_t *skin_bones = NULL;
        uint8_t *skin_weights = NULL;
        long next_off = (m + 1 < count) ? (long)offsets[m + 1] : model_file_end;
        while (1) {
            long opt_pos = ftell(f);
            if (opt_pos < 0 || next_off < opt_pos + 8)
                break;
            uint32_t opt_magic = 0;
            uint32_t opt_count = 0;
            if (!rc_read_exact(f, &opt_magic, sizeof(opt_magic), 1, path,
                               "model optional magic")
                    || !rc_read_exact(f, &opt_count, sizeof(opt_count), 1,
                                      path, "model optional count")) {
                break;
            }
            if (has_tex && opt_magic == MUV1_MAGIC
                    && opt_count == (uint32_t)tc) {
                face_uvs = calloc(tc, sizeof(*face_uvs));
                if (!face_uvs) {
                    free(offsets);
                    rc_asset_close(f);
                    models_free(set);
                    return NULL;
                }
                for (int i = 0; i < tc; i++) {
                    uint8_t textured = 0, pad[3];
                    if (!rc_read_exact(f, &textured, sizeof(textured), 1,
                                       path, "model uv textured")
                            || !rc_read_exact(f, pad, sizeof(pad), 1,
                                              path, "model uv pad")
                            || !rc_read_exact(f, &face_uvs[i].tex_a,
                                              sizeof(face_uvs[i].tex_a), 1,
                                              path, "model uv tex a")
                            || !rc_read_exact(f, &face_uvs[i].tex_b,
                                              sizeof(face_uvs[i].tex_b), 1,
                                              path, "model uv tex b")
                            || !rc_read_exact(f, &face_uvs[i].tex_c,
                                              sizeof(face_uvs[i].tex_c), 1,
                                              path, "model uv tex c")
                            || !rc_read_exact(f, &face_uvs[i].u_base,
                                              sizeof(face_uvs[i].u_base), 1,
                                              path, "model uv u base")
                            || !rc_read_exact(f, &face_uvs[i].v_base,
                                              sizeof(face_uvs[i].v_base), 1,
                                              path, "model uv v base")
                            || !rc_read_exact(f, &face_uvs[i].u_scale,
                                              sizeof(face_uvs[i].u_scale), 1,
                                              path, "model uv u scale")
                            || !rc_read_exact(f, &face_uvs[i].v_scale,
                                              sizeof(face_uvs[i].v_scale), 1,
                                              path, "model uv v scale")
                            || !rc_read_exact(f,
                                              &face_uvs[i].repeat_v_margin,
                                              sizeof(face_uvs[i].repeat_v_margin),
                                              1, path, "model uv repeat v")) {
                        free(face_uvs);
                        free(offsets);
                        rc_asset_close(f);
                        models_free(set);
                        return NULL;
                    }
                    face_uvs[i].textured = textured != 0;
                }
                continue;
            } else if (opt_magic == MFA1_MAGIC && opt_count == (uint32_t)tc) {
                face_alphas = calloc(tc, sizeof(*face_alphas));
                face_skins = calloc(tc, sizeof(*face_skins));
                if ((tc > 0 && (!face_alphas || !face_skins))) {
                    free(face_alphas);
                    free(face_skins);
                    free(offsets);
                    rc_asset_close(f);
                    models_free(set);
                    return NULL;
                }
                for (int i = 0; i < tc; i++) {
                    uint16_t pad = 0;
                    if (!rc_read_exact(f, &face_alphas[i],
                                       sizeof(face_alphas[i]), 1, path,
                                       "model face alpha")
                            || !rc_read_exact(f, &face_skins[i],
                                              sizeof(face_skins[i]), 1, path,
                                              "model face skin")
                            || !rc_read_exact(f, &pad, sizeof(pad), 1, path,
                                              "model face alpha pad")) {
                        free(face_alphas);
                        free(face_skins);
                        free(face_uvs);
                        free(offsets);
                        rc_asset_close(f);
                        models_free(set);
                        return NULL;
                    }
                }
                continue;
            } else if (opt_magic == MSK1_MAGIC && !skin_offsets
                    && (long)opt_count * 4 <= next_off - opt_pos - 8) {
                // Entries come grouped by vertex in vertex order.
                skin_offsets = calloc((size_t)bvc + 1, sizeof(*skin_offsets));
                skin_bones = malloc(opt_count > 0 ? opt_count : 1);
                skin_weights = malloc(opt_count > 0 ? opt_count : 1);
                if (!skin_offsets || !skin_bones || !skin_weights) {
                    free(skin_offsets);
                    free(skin_bones);
                    free(skin_weights);
                    free(face_offsets);
                    free(face_alphas);
                    free(face_skins);
                    free(face_uvs);
                    free(offsets);
                    rc_asset_close(f);
                    models_free(set);
                    return NULL;
                }
                int ok = 1;
                uint32_t last_vertex = 0;
                for (uint32_t i = 0; i < opt_count && ok; i++) {
                    uint16_t vertex = 0;
                    uint8_t bone = 0, weight = 0;
                    ok = rc_read_exact(f, &vertex, sizeof(vertex), 1, path,
                                       "model skin vertex")
                        && rc_read_exact(f, &bone, sizeof(bone), 1, path,
                                         "model skin bone")
                        && rc_read_exact(f, &weight, sizeof(weight), 1, path,
                                         "model skin weight")
                        && vertex < bvc && vertex >= last_vertex;
                    if (!ok) break;
                    last_vertex = vertex;
                    skin_bones[i] = bone;
                    skin_weights[i] = weight;
                    skin_offsets[vertex + 1]++;
                }
                if (!ok) {
                    free(skin_offsets);
                    free(skin_bones);
                    free(skin_weights);
                    skin_offsets = NULL;
                    skin_bones = NULL;
                    skin_weights = NULL;
                    fseek(f, opt_pos, SEEK_SET);
                    break;
                }
                for (uint32_t v = 0; v < bvc; v++)
                    skin_offsets[v + 1] += skin_offsets[v];
                continue;
            } else if (opt_magic == MOF1_MAGIC && opt_count <= (uint32_t)tc
                    && !face_offsets) {
                face_offsets = calloc(tc > 0 ? tc : 1, sizeof(*face_offsets));
                if (!face_offsets) {
                    free(face_alphas);
                    free(face_skins);
                    free(face_uvs);
                    free(skin_offsets);
                    free(skin_bones);
                    free(skin_weights);
                    free(offsets);
                    rc_asset_close(f);
                    models_free(set);
                    return NULL;
                }
                for (uint32_t i = 0; i < opt_count; i++) {
                    uint16_t face = 0, pad = 0;
                    float offset = 0.0f;
                    if (!rc_read_exact(f, &face, sizeof(face), 1, path,
                                       "model stacked face")
                            || !rc_read_exact(f, &pad, sizeof(pad), 1, path,
                                              "model stacked face pad")
                            || !rc_read_exact(f, &offset, sizeof(offset), 1,
                                              path, "model stacked offset")) {
                        free(face_offsets);
                        free(face_alphas);
                        free(face_skins);
                        free(face_uvs);
                        free(skin_offsets);
                        free(skin_bones);
                        free(skin_weights);
                        free(offsets);
                        rc_asset_close(f);
                        models_free(set);
                        return NULL;
                    }
                    if (face < tc && offset > 0.0f)
                        face_offsets[face] = offset;
                }
                continue;
            } else {
                fseek(f, opt_pos, SEEK_SET);
                break;
            }
        }

        set->entries[m] = (ModelEntry){
            .model_id = mid, .cpu_mesh = mesh, .loaded = 1,
            .rest_verts = rest_verts,
            .rest_texcoords = texcoords && vc > 0
                ? malloc((size_t)vc * 2 * sizeof(float)) : NULL,
            .rest_colors = rest_colors,
            .base_verts = bv, .vertex_skins = skins, .face_indices = fi,
            .face_priorities = pri, .face_alphas = face_alphas,
            .face_skins = face_skins, .face_offsets = face_offsets,
            .skin_offsets = skin_offsets, .skin_bones = skin_bones,
            .skin_weights = skin_weights,
            .face_uvs = face_uvs,
            .base_vert_count = (int)bvc, .face_count = tc,
        };
        if (texcoords && set->entries[m].rest_texcoords)
            memcpy(set->entries[m].rest_texcoords, texcoords,
                   (size_t)vc * 2 * sizeof(float));
        if (mid < (uint32_t)set->index_limit) set->index_by_id[mid] = (int)m;
        loaded_count++;
        if (runec_viewer_verbose_asset_logs()) {
            fprintf(stderr, "  model %u: %d tris, %d base verts\n",
                    mid, tc, (int)bvc);
        }
    }
    free(offsets); rc_asset_close(f);
    set->loaded = 1;
    set->cpu_decode_ms = viewer_streaming_now_ms() - load_started_ms;
    if (!cpu_only_shared
            && !models_upload_with_shared_atlas(set, shared_atlas)) {
        models_free(set);
        return NULL;
    }
    fprintf(stderr, "models: loaded %d from %s\n", loaded_count, path);
    return set;
}

static ModelSet *models_load_filtered(const char *path, const uint32_t *ids,
                                      int id_count) {
    return models_load_filtered_with_shared_atlas(
        path, ids, id_count, (Texture2D){0}, 0);
}

static ModelSet *models_load_with_shared_atlas(const char *path,
                                               Texture2D shared_atlas) {
    return models_load_filtered_with_shared_atlas(
        path, NULL, 0, shared_atlas, 0);
}

static ModelSet *models_load_cpu_with_shared_atlas(const char *path) {
    return models_load_filtered_with_shared_atlas(
        path, NULL, 0, (Texture2D){0}, 1);
}

static ModelSet *models_load_filtered_cpu(const char *path,
                                          const uint32_t *ids,
                                          int id_count) {
    return models_load_filtered_with_shared_atlas(
        path, ids, id_count, (Texture2D){0}, 2);
}

static ModelSet *models_load(const char *path) {
    return models_load_filtered(path, NULL, 0);
}

static void models_set_shader(ModelSet *set, Shader shader) {
    if (!set || !set->loaded || shader.id <= 0) return;
    for (int i = 0; i < set->count; i++) {
        ModelEntry *entry = &set->entries[i];
        if (!entry->loaded || !entry->uploaded) continue;
        for (int m = 0; m < entry->model.materialCount; m++)
            entry->model.materials[m].shader = shader;
    }
}

static void models_free(ModelSet *set) {
    if (!set) return;
    for (int i = 0; i < set->count; i++) {
        if (set->entries[i].loaded) {
            if (set->entries[i].uploaded) {
                UnloadModel(set->entries[i].model);
            } else {
                free(set->entries[i].cpu_mesh.vertices);
                free(set->entries[i].cpu_mesh.texcoords);
                free(set->entries[i].cpu_mesh.texcoords2);
                free(set->entries[i].cpu_mesh.normals);
                free(set->entries[i].cpu_mesh.tangents);
                free(set->entries[i].cpu_mesh.colors);
                free(set->entries[i].cpu_mesh.indices);
            }
            free(set->entries[i].base_verts);
            free(set->entries[i].rest_verts);
            free(set->entries[i].rest_texcoords);
            free(set->entries[i].rest_colors);
            free(set->entries[i].vertex_skins);
            free(set->entries[i].face_indices);
            free(set->entries[i].face_priorities);
            free(set->entries[i].face_alphas);
            free(set->entries[i].face_skins);
            free(set->entries[i].face_offsets);
            free(set->entries[i].skin_offsets);
            free(set->entries[i].skin_bones);
            free(set->entries[i].skin_weights);
            free(set->entries[i].face_uvs);
        }
    }
    if (set->owns_atlas_texture && set->atlas_texture.id > 0)
        UnloadTexture(set->atlas_texture);
    free(set->atlas_base_pixels);
    free(set->atlas_pixels);
    free(set->atlas_mips);
    free(set->texture_anims);
    free(set->entries);
    free(set->index_by_id);
    free(set);
}

#endif
