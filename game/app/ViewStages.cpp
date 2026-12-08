// Iron Court - the three fighting stages (and the castle courtyard): scenery, life in the background,
// and the sounds the scenery makes. See View.h.
//
//  Beach at sunrise - the sun coming up out of the sea behind the fighters; Gerstner waves rolling in and
//                     breaking on the sloping sand; coastal cliffs and rocks, a wooden pier with barrels and a
//                     lantern, island trees, gulls wheeling and calling, sailing ships crossing the horizon.
//  Mountain temple  - a timber temple hall on a stone platform (red lacquered columns, plaster walls, a curved
//                     ceramic-tile roof with upturned eaves), stone lanterns, a bell pavilion whose bronze bell
//                     swings when it is struck, blossom trees shedding petals, incense smoke, prayer flags,
//                     wind chimes, swifts, and forested mountains behind.
//  Cliff top        - grass and rock at the edge of a sheer drop; a mountain range with snowy peaks, a sea of
//                     cloud far below, conifers, boulders and grass, eagles circling, prayer flags on a cairn,
//                     stones falling down the cliff.
// Models and textures: Poly Haven (CC0), assets\stages. Trees, the temple and the mountains are generated here.
#include "View.h"
#include "raymath.h"
#include "rlgl.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ic {

namespace {
    Vector3 R(float x, float y, float z) { return { x, y, -z }; }     // world -> render (z mirror)
    Matrix Mirror() { return MatrixScale(1, 1, -1); }
    float Rnd(std::mt19937& r, float a, float b) { return std::uniform_real_distribution<float>(a, b)(r); }
    float Hash(float x, float y) { float h = std::sin(x * 127.1f + y * 311.7f) * 43758.5453f; return h - std::floor(h); }
    float ValueNoise(float x, float y) {
        float ix = std::floor(x), iy = std::floor(y), fx = x - ix, fy = y - iy;
        fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
        float a = Hash(ix, iy), b = Hash(ix + 1, iy), c = Hash(ix, iy + 1), d = Hash(ix + 1, iy + 1);
        return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
    }
    float Ridged(float x, float y) {   // sharp mountain ridges
        float s = 0, amp = 0.55f, f = 1;
        for (int o = 0; o < 5; o++) { float n = 1 - std::fabs(ValueNoise(x * f, y * f) * 2 - 1); s += n * n * amp; f *= 2.07f; amp *= 0.5f; }
        return s;
    }
    // scale, turn about y (degrees), move - in world coordinates
    Matrix Place(Vector3 at, float yawDeg, float s) { return MatrixMultiply(MatrixMultiply(MatrixScale(s, s, s), MatrixRotateY(yawDeg * DEG2RAD)), MatrixTranslate(at.x, at.y, at.z)); }

    const char* kModels[] = {
        "coastal_cliff_01", "coastal_cliff_02", "coast_rocks_01", "coast_rocks_03", "coast_land_rocks_02", "sand_rocks_small_01",
        "modular_wooden_pier", "dutch_ship_large_01", "dutch_ship_medium", "ship_pinnace", "lateral_sea_marker", "ocean_buoy",
        "wooden_barrels_01", "wooden_crate_01", "wooden_lantern_01", "lambis_shell", "grass_bermuda_01",
        "brass_diya_lantern", "brass_vase_03", "ceramic_vase_02", "katana_stand_01", "wooden_bucket_01",
        "lantern_chandelier_01", "chinese_tea_table", "tea_set_01", "shrub_01", "shrub_02", "shrub_03", "boulder_01", "rock_moss_set_01",
        "mountainside", "rock_face_01", "rock_face_02", "rock_moss_set_02", "rock_07", "rock_09", "stone_01",
        "grass_medium_01", "grass_medium_02", "shrub_04", "dead_tree_trunk", "tree_stump_01", "namaqualand_cliff_01",
    };
    const char* kTextures[16] = { "coast_sand_01", "damp_beach_sand", "seaside_rock", "japanese_stone_wall", "hinoki_planks", "lacquered_cherry_wood",
                                  "red_plaster_weathered", "ceramic_roof_01", "granite_tile_02", "stone_tiles_02", "cliff_side", "rock_face",
                                  "leafy_grass", "rocky_terrain_02", "sparse_grass", "white_sandstone_blocks_02" };

    Mesh MeshFrom(std::vector<float>& v, std::vector<float>& n, std::vector<float>& uv, std::vector<unsigned char>* col, std::vector<unsigned short>& idx) {
        Mesh m{};
        m.vertexCount = (int)(v.size() / 3); m.triangleCount = (int)(idx.size() / 3);
        m.vertices = (float*)RL_MALLOC(v.size() * sizeof(float)); memcpy(m.vertices, v.data(), v.size() * sizeof(float));
        m.normals = (float*)RL_MALLOC(n.size() * sizeof(float)); memcpy(m.normals, n.data(), n.size() * sizeof(float));
        m.texcoords = (float*)RL_MALLOC(uv.size() * sizeof(float)); memcpy(m.texcoords, uv.data(), uv.size() * sizeof(float));
        if (col) { m.colors = (unsigned char*)RL_MALLOC(col->size()); memcpy(m.colors, col->data(), col->size()); }
        m.indices = (unsigned short*)RL_MALLOC(idx.size() * sizeof(unsigned short)); memcpy(m.indices, idx.data(), idx.size() * sizeof(unsigned short));
        UploadMesh(&m, false);
        return m;
    }
    // grid of rows x cols positions -> smooth normals and triangles
    void GridIndices(int rows, int cols, std::vector<unsigned short>& idx) {
        for (int r = 0; r + 1 < rows; r++) for (int c = 0; c + 1 < cols; c++) {
            unsigned short a = (unsigned short)(r * cols + c), b = (unsigned short)(a + 1), d = (unsigned short)(a + cols), e = (unsigned short)(d + 1);
            idx.insert(idx.end(), { a, d, b, b, d, e });
        }
    }
    void SmoothNormals(const std::vector<float>& v, const std::vector<unsigned short>& idx, std::vector<float>& n, bool up) {
        n.assign(v.size(), 0);
        for (size_t t = 0; t + 2 < idx.size(); t += 3) {
            Vector3 a{ v[idx[t] * 3], v[idx[t] * 3 + 1], v[idx[t] * 3 + 2] }, b{ v[idx[t + 1] * 3], v[idx[t + 1] * 3 + 1], v[idx[t + 1] * 3 + 2] }, c{ v[idx[t + 2] * 3], v[idx[t + 2] * 3 + 1], v[idx[t + 2] * 3 + 2] };
            Vector3 f = Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a));
            for (int k = 0; k < 3; k++) { n[idx[t + k] * 3] += f.x; n[idx[t + k] * 3 + 1] += f.y; n[idx[t + k] * 3 + 2] += f.z; }
        }
        for (size_t i = 0; i < n.size(); i += 3) {
            Vector3 q = Vector3Normalize({ n[i], n[i + 1], n[i + 2] });
            if (up && q.y < 0) q = Vector3Negate(q);
            n[i] = q.x; n[i + 1] = q.y; n[i + 2] = q.z;
        }
    }
}

// ------------------------------------------------------------------------------------------ loading
int View::FindModel(const char* name) const {
    for (size_t i = 0; i < sceneModelNames.size(); i++) if (sceneModelNames[i] == name) return (int)i;
    return -1;
}
int View::StageTex(const char* name) const {
    for (int i = 0; i < 16; i++) if (stageTexNames[i] == name && stageTex[i].ok) return i;
    return -1;
}

void View::LoadStageAssets(const std::string& dir, void (*progress)(float, const char*)) {
    Image n = GenImageColor(4, 4, { 128, 128, 255, 255 }); defNormal = LoadTextureFromImage(n); UnloadImage(n);
    Image a = GenImageColor(4, 4, { 255, 200, 0, 255 }); defArm = LoadTextureFromImage(a); UnloadImage(a);
    Image d = GenImageGradientRadial(64, 64, 0.0f, WHITE, BLANK); softDot = LoadTextureFromImage(d); UnloadImage(d);
    int total = (int)(sizeof(kModels) / sizeof(kModels[0])) + 16, done = 0;
    for (const char* name : kModels) {
        if (progress) progress((float)done++ / total, name);
        std::string path = dir + "/stages/models/" + name + "/" + name + ".gltf";
        if (!FileExists(path.c_str())) continue;
        Model m = ::LoadModel(path.c_str());
        if (m.meshCount <= 0) continue;
        for (int i = 0; i < m.materialCount; i++)
            for (int k : { (int)MATERIAL_MAP_ALBEDO, (int)MATERIAL_MAP_NORMAL, (int)MATERIAL_MAP_METALNESS })
                if (m.materials[i].maps[k].texture.id > 1) { GenTextureMipmaps(&m.materials[i].maps[k].texture); SetTextureFilter(m.materials[i].maps[k].texture, TEXTURE_FILTER_ANISOTROPIC_8X); SetTextureWrap(m.materials[i].maps[k].texture, TEXTURE_WRAP_REPEAT); }
        sceneModels.push_back(m); sceneModelNames.push_back(name);
    }
    for (int i = 0; i < 16; i++) {
        if (progress) progress((float)done++ / total, kTextures[i]);
        stageTexNames[i] = kTextures[i];
        std::string base = dir + "/stages/textures/" + kTextures[i] + "/";
        Tex3& t = stageTex[i];
        t.d = LoadTexture((base + "diff.jpg").c_str()); t.n = LoadTexture((base + "nor_dx.jpg").c_str()); t.a = LoadTexture((base + "arm.jpg").c_str());
        t.ok = t.d.id && t.n.id && t.a.id;
        for (Texture2D* x : { &t.d, &t.n, &t.a }) if (x->id) { GenTextureMipmaps(x); SetTextureFilter(*x, TEXTURE_FILTER_ANISOTROPIC_16X); SetTextureWrap(*x, TEXTURE_WRAP_REPEAT); }
    }
    for (auto& s : floorTex) for (int& v : s) v = -1;
    floorTex[Stage::Beach][(int)Surface::Sand] = StageTex("coast_sand_01");
    floorTex[Stage::Beach][(int)Surface::Water] = StageTex("damp_beach_sand");
    floorTex[Stage::Temple][(int)Surface::Tile] = StageTex("granite_tile_02");
    floorTex[Stage::Temple][(int)Surface::Wood] = StageTex("hinoki_planks");
    floorTex[Stage::Cliff][(int)Surface::Stone] = StageTex("rocky_terrain_02");
    floorTex[Stage::Cliff][(int)Surface::Grass] = StageTex("leafy_grass");

    // ---- procedural meshes
    {   // the sea: a grid that is fine near the beach and coarse toward the horizon (40,000 vertices)
        const int rows = 200, cols = 200;
        std::vector<float> v, nn, uv; std::vector<unsigned short> idx;
        for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
            float t = (float)r / (rows - 1), u = (float)c / (cols - 1) * 2 - 1;
            float z = 9.0f + 3200.0f * std::pow(t, 2.6f), x = (u < 0 ? -1 : 1) * 3200.0f * std::pow(std::fabs(u), 2.3f);
            v.insert(v.end(), { x, 0, z }); nn.insert(nn.end(), { 0, 1, 0 }); uv.insert(uv.end(), { 0, 0 });
        }
        GridIndices(rows, cols, idx);
        oceanMesh = MeshFrom(v, nn, uv, nullptr, idx);
    }
    {   // a mountain range: ridged noise, snow on the heights, bare rock on the steep faces, forest in the valleys
        const int rows = 120, cols = 180;
        std::vector<float> v, nn, uv; std::vector<unsigned char> col; std::vector<unsigned short> idx;
        for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
            float t = (float)r / (rows - 1), u = (float)c / (cols - 1) * 2 - 1;
            float z = 2600.0f + 20000.0f * std::pow(t, 1.4f), x = u * 16000.0f;
            float h = Ridged(x / 8000.0f + 3.1f, z / 8000.0f + 7.7f) * 2600.0f - 700.0f;
            h *= std::min(1.0f, (z - 2600.0f) / 2500.0f + 0.25f);   // lower near the valley in front
            v.insert(v.end(), { x, h, z }); uv.insert(uv.end(), { 0, 0 });
        }
        GridIndices(rows, cols, idx);
        SmoothNormals(v, idx, nn, true);
        for (size_t i = 0; i < v.size(); i += 3) {
            float h = v[i + 1], steep = 1 - nn[i + 1], k = ValueNoise(v[i] / 900.0f, v[i + 2] / 900.0f);
            Color c = h > 1250 + 300 * k && steep < 0.45f ? Color{ 236, 240, 248, 255 }
                    : steep > 0.38f ? Color{ (unsigned char)(98 + 20 * k), (unsigned char)(94 + 18 * k), (unsigned char)(90 + 16 * k), 255 }
                    : h < 250 + 200 * k ? Color{ 34, (unsigned char)(54 + 12 * k), 32, 255 }
                    : Color{ (unsigned char)(72 + 25 * k), (unsigned char)(88 + 20 * k), 54, 255 };
            col.insert(col.end(), { c.r, c.g, c.b, 255 });
        }
        terrainMesh = MeshFrom(v, nn, uv, &col, idx);
    }
    {   // temple roof: four curved tile slopes with upturned corners (hip roof), 1 x 1 footprint, eave 0 -> ridge 1
        const int nu = 28, nv = 14;
        std::vector<float> v, nn, uv; std::vector<unsigned short> idx;
        const float X = 1.0f, Z = 0.52f, Xr = X - Z * 0.9f;
        for (int face = 0; face < 4; face++) {
            unsigned short base = (unsigned short)(v.size() / 3);
            for (int j = 0; j < nv; j++) for (int i = 0; i < nu; i++) {
                float uu = (float)i / (nu - 1), vv = (float)j / (nv - 1);
                Vector3 e0, e1, r0, r1;   // eave and ridge lines
                if (face == 0) { e0 = { -X, 0, -Z }; e1 = { X, 0, -Z }; r0 = { -Xr, 1, 0 }; r1 = { Xr, 1, 0 }; }
                else if (face == 1) { e0 = { X, 0, Z }; e1 = { -X, 0, Z }; r0 = { Xr, 1, 0 }; r1 = { -Xr, 1, 0 }; }
                else if (face == 2) { e0 = { X, 0, -Z }; e1 = { X, 0, Z }; r0 = { Xr, 1, 0 }; r1 = { Xr, 1, 0 }; }
                else { e0 = { -X, 0, Z }; e1 = { -X, 0, -Z }; r0 = { -Xr, 1, 0 }; r1 = { -Xr, 1, 0 }; }
                Vector3 e = Vector3Lerp(e0, e1, uu), rr = Vector3Lerp(r0, r1, uu);
                Vector3 p = Vector3Lerp(e, rr, vv);
                p.y = std::pow(vv, 1.7f);   // concave sweep: steep at the ridge, flaring out at the eaves
                float corner = std::pow(std::fabs(uu * 2 - 1), 5.0f);
                p.y += 0.16f * corner * (1 - vv) * (1 - vv);   // eave corners turn up
                v.insert(v.end(), { p.x, p.y, p.z }); uv.insert(uv.end(), { uu * (face < 2 ? 9.0f : 5.0f), vv * 4.0f }); nn.insert(nn.end(), { 0, 1, 0 });
            }
            for (int j = 0; j + 1 < nv; j++) for (int i = 0; i + 1 < nu; i++) {
                unsigned short a0 = (unsigned short)(base + j * nu + i), b0 = (unsigned short)(a0 + 1), d0 = (unsigned short)(a0 + nu), e0 = (unsigned short)(d0 + 1);
                idx.insert(idx.end(), { a0, d0, b0, b0, d0, e0 });
            }
        }
        SmoothNormals(v, idx, nn, true);
        roofMesh = MeshFrom(v, nn, uv, nullptr, idx);
    }
    cloudMesh = GenMeshPlane(1, 1, 1, 1);
    coneMesh = GenMeshCone(1, 1, 16);
    bellMesh = GenMeshCylinder(1, 1, 24);
    // wide shadow cascade for the scenery (the tight one follows the fighters)
    shadowWide.id = rlLoadFramebuffer();
    shadowWide.texture.width = shadowWide.texture.height = 4096;
    shadowWide.depth.id = rlLoadTextureDepth(4096, 4096, false);
    shadowWide.depth.width = shadowWide.depth.height = 4096; shadowWide.depth.format = 19; shadowWide.depth.mipmaps = 1;
    rlEnableFramebuffer(shadowWide.id);
    rlFramebufferAttach(shadowWide.id, shadowWide.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
    rlFramebufferComplete(shadowWide.id);
    rlDisableFramebuffer();

    // ---- placements (world metres: x along the stage, y up, z away from the camera; the fight line is z = 0)
    auto put = [&](int st, const char* name, float x, float y, float z, float yaw, float size, float sway = 0) {
        int m = FindModel(name);
        if (m < 0) return;
        BoundingBox bb = GetModelBoundingBox(sceneModels[m]);
        Vector3 ext = Vector3Subtract(bb.max, bb.min);
        float s = size > 0 ? size / std::max({ ext.x, ext.y, ext.z, 0.001f }) : 1.0f;
        Matrix xf = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixTranslate(-(bb.min.x + bb.max.x) / 2, -bb.min.y, -(bb.min.z + bb.max.z) / 2), MatrixScale(s, s, s)),
                                                  MatrixRotateY(yaw * DEG2RAD)), MatrixTranslate(x, y, z));
        props.push_back({ m, xf, st, sway, { x, y, z } });
    };
    // beach
    put(Stage::Beach, "coastal_cliff_01", -19, -1.0f, 17, 70, 24);
    put(Stage::Beach, "coastal_cliff_02", 26, -2.0f, 46, -110, 34);
    put(Stage::Beach, "coast_rocks_01", -11, -0.3f, 10, 20, 5);
    put(Stage::Beach, "coast_rocks_03", -13.5f, -0.2f, 4, 160, 4);
    put(Stage::Beach, "coast_land_rocks_02", -17, -0.2f, -1, 90, 7);
    put(Stage::Beach, "sand_rocks_small_01", -6.8f, -0.05f, 6.6f, 0, 2.2f);
    put(Stage::Beach, "sand_rocks_small_01", 7.4f, -0.4f, 9.5f, 120, 1.7f);
    put(Stage::Beach, "modular_wooden_pier", 9.5f, -0.6f, 16, 90, 0);
    put(Stage::Beach, "wooden_barrels_01", 7.8f, 0, 5.6f, 30, 0);
    put(Stage::Beach, "wooden_crate_01", 8.6f, 0, 4.4f, 20, 0);
    put(Stage::Beach, "wooden_lantern_01", 8.7f, 0.6f, 4.4f, 0, 0);
    put(Stage::Beach, "lambis_shell", -2.6f, 0, 3.4f, 40, 0.25f);
    put(Stage::Beach, "grass_bermuda_01", -8, 0, 7, 0, 1.4f, 0.5f);
    put(Stage::Beach, "grass_bermuda_01", -11.5f, 0, 6, 70, 1.6f, 0.5f);
    put(Stage::Beach, "grass_bermuda_01", 10.5f, 0, 6.5f, 140, 1.4f, 0.5f);
    put(Stage::Beach, "lateral_sea_marker", 34, -0.6f, 130, 0, 0);
    put(Stage::Beach, "ocean_buoy", -15, -0.5f, 48, 0, 0);
    // temple
    put(Stage::Temple, "brass_vase_03", 0, 0, 6.2f, 0, 0.9f);
    put(Stage::Temple, "brass_diya_lantern", 7.9f, 0, 5.9f, 30, 0.45f);
    put(Stage::Temple, "ceramic_vase_02", -6.2f, 0, 6.6f, 0, 0.9f);
    put(Stage::Temple, "katana_stand_01", 8.9f, 0, 6.4f, -90, 0);
    put(Stage::Temple, "wooden_bucket_01", -7.3f, 0, 5.7f, 15, 0);
    put(Stage::Temple, "lantern_chandelier_01", -3.75f, 3.9f, 7.7f, 0, 0.7f);
    put(Stage::Temple, "lantern_chandelier_01", 3.75f, 3.9f, 7.7f, 0, 0.7f);
    put(Stage::Temple, "chinese_tea_table", 9.3f, 0, 4.4f, 15, 0);
    put(Stage::Temple, "tea_set_01", 9.3f, 0.42f, 4.4f, 30, 0);
    put(Stage::Temple, "shrub_01", -9.6f, 0, 4.8f, 0, 1.6f, 0.4f);
    put(Stage::Temple, "shrub_02", -11.5f, 0, 7.5f, 60, 1.8f, 0.4f);
    put(Stage::Temple, "shrub_03", 11, 0, 7.6f, 120, 1.6f, 0.4f);
    put(Stage::Temple, "boulder_01", -7.6f, 0, 2.6f, 30, 1.3f);
    put(Stage::Temple, "rock_moss_set_01", -10, 0, 0.6f, 0, 1.6f);
    // cliff top
    put(Stage::Cliff, "rock_face_01", -3.5f, -2.6f, 7.9f, 180, 5.5f);
    put(Stage::Cliff, "rock_face_02", 4.2f, -2.8f, 8.1f, 170, 6);
    put(Stage::Cliff, "namaqualand_cliff_01", -12, -5, 8.5f, 160, 11);
    put(Stage::Cliff, "mountainside", 19, -3, 13, -60, 34);
    put(Stage::Cliff, "boulder_01", -9.2f, 0, 4.2f, 10, 2.4f);
    put(Stage::Cliff, "boulder_01", -12.8f, 0, -1.6f, 200, 1.8f);
    put(Stage::Cliff, "rock_moss_set_02", 10.6f, 0, 4.6f, 40, 2.2f);
    put(Stage::Cliff, "rock_07", -6.6f, 0, 6.2f, 0, 1.3f);
    put(Stage::Cliff, "rock_09", 7.6f, 0, 6.6f, 90, 1.1f);
    put(Stage::Cliff, "stone_01", 2.6f, 0, 5.6f, 30, 0.6f);
    put(Stage::Cliff, "dead_tree_trunk", -10.8f, 0, 6.6f, 30, 0);
    put(Stage::Cliff, "tree_stump_01", 9.4f, 0, 2.8f, 0, 0);
    put(Stage::Cliff, "shrub_04", -8.2f, 0, 1.8f, 0, 1.2f, 0.6f);
    put(Stage::Cliff, "shrub_04", 11.6f, 0, -1, 90, 1.3f, 0.6f);
    std::mt19937 g(77);
    for (int i = 0; i < 46; i++) {   // tufts of grass blowing in the wind, kept off the fight line
        float x = Rnd(g, -13, 13), z = Rnd(g, -2.5f, 6.8f);
        if (std::fabs(z) < 1.3f && std::fabs(x) < 8) continue;
        put(Stage::Cliff, i % 2 ? "grass_medium_01" : "grass_medium_02", x, 0, z, Rnd(g, 0, 360), Rnd(g, 0.5f, 0.9f), 1);
    }
    // trees generated here
    trees = {
        { Stage::Temple, { -11, 0, 9 }, 6.5f, 11, 0 }, { Stage::Temple, { 12.5f, 0, 11 }, 7, 23, 0 }, { Stage::Temple, { -14.5f, 0, 0 }, 5.5f, 37, 0 },
        { Stage::Beach, { -9.5f, 0, 5.5f }, 9, 51, 2 }, { Stage::Beach, { 12, 0, 3 }, 8.5f, 52, 2 }, { Stage::Beach, { -13.5f, 0, 9.5f }, 10.5f, 53, 2 },
        { Stage::Beach, { 15, 0, 9 }, 9.5f, 54, 2 },
    };
    for (int i = 0; i < 26; i++) trees.push_back({ Stage::Temple, { Rnd(g, -38, 38), 0, Rnd(g, 20, 42) }, Rnd(g, 11, 19), (uint32_t)(i + 100), 1 });
    for (int i = 0; i < 14; i++) trees.push_back({ Stage::Cliff, { Rnd(g, 13, 24), Rnd(g, 0, 3), Rnd(g, 4, 16) }, Rnd(g, 8, 15), (uint32_t)(i + 300), 1 });
    for (int i = 0; i < 9; i++) trees.push_back({ Stage::Cliff, { Rnd(g, -24, -14), 0, Rnd(g, 0, 9) }, Rnd(g, 7, 13), (uint32_t)(i + 400), 1 });
    flagLines = {
        { Stage::Temple, { -8, 4.6f, 7.6f }, { 8, 4.6f, 7.6f }, 40, 0.5f },
        { Stage::Cliff, { -7.2f, 2.6f, 5.6f }, { -2.5f, 0.9f, 7.2f }, 14, 0.35f },
        { Stage::Cliff, { -7.2f, 2.6f, 5.6f }, { -11.0f, 0.8f, 7.0f }, 12, 0.3f },
    };
    stageLoaded = true;
    SetStage(stage);
}

void View::SetStage(int id) {
    stage = std::clamp(id, 0, (int)Stage::Count - 1);
    stageTime = 0;
    birds.clear(); ships.clear(); petals.clear(); smoke.clear();
    std::mt19937& g = stageRng;
    if (stage == Stage::Beach) {
        for (int i = 0; i < 8; i++) birds.push_back({ { Rnd(g, -22, 22), 0, Rnd(g, 10, 45) }, Rnd(g, 6, 18), Rnd(g, 0.22f, 0.4f) * (i % 2 ? 1 : -1), Rnd(g, 0, 6.28f), Rnd(g, 6, 22), 1, 0, Rnd(g, 4, 18) });
        // real sizes: a 17th-century Dutch ship about 45 m long, a smaller one 30 m, a ship's boat 9 m
        auto ship = [&](const char* name, float length, float x, float z, float speed, float yaw, float bob) {
            int m = FindModel(name);
            if (m < 0) return;
            BoundingBox bb = GetModelBoundingBox(sceneModels[m]);
            Vector3 ext = Vector3Subtract(bb.max, bb.min);
            float s = length / std::max(ext.x, ext.z);
            Ship sh{ m, x, z, speed, yaw, s, bob };
            sh.fit = MatrixMultiply(MatrixTranslate(-(bb.min.x + bb.max.x) / 2, -bb.min.y - ext.y * 0.16f, -(bb.min.z + bb.max.z) / 2), MatrixScale(s, s, s));   // hull 16 % under water
            ships.push_back(sh);
        };
        ship("dutch_ship_large_01", 45, -260, 700, 1.3f, 90, 0);
        ship("dutch_ship_medium", 30, 240, 420, -0.9f, -90, 1.3f);
        ship("ship_pinnace", 9, -36, 75, 0.25f, 80, 2.1f);
    } else if (stage == Stage::Temple) {
        for (int i = 0; i < 6; i++) birds.push_back({ { Rnd(g, -10, 10), 0, Rnd(g, 8, 20) }, Rnd(g, 4, 9), Rnd(g, 0.8f, 1.3f) * (i % 2 ? 1 : -1), Rnd(g, 0, 6.28f), Rnd(g, 7, 14), 0.4f, 2, 999 });
        bellTimer = Rnd(g, 6, 14); chimeTimer = Rnd(g, 4, 10);
    } else if (stage == Stage::Cliff) {
        for (int i = 0; i < 3; i++) birds.push_back({ { Rnd(g, -30, 30), 0, Rnd(g, 25, 70) }, Rnd(g, 25, 55), Rnd(g, 0.06f, 0.11f) * (i % 2 ? 1 : -1), Rnd(g, 0, 6.28f), Rnd(g, 15, 45), 2.0f, 1, Rnd(g, 8, 25) });
        rockTimer = Rnd(g, 15, 40);
    }
}

// ------------------------------------------------------------------------------------------ life
void View::UpdateStage(float dt) {
    stageTime += dt;
    std::mt19937& g = stageRng;
    auto emit = [&](int kind, Vector3 p) { stageEvents.push_back({ kind, p.x, p.y, p.z }); };
    for (Bird& b : birds) {
        b.phase += b.speed * dt;
        if ((b.callTimer -= dt) <= 0 && b.kind != 2) {
            b.callTimer = b.kind == 0 ? Rnd(g, 6, 22) : Rnd(g, 14, 40);
            emit(b.kind == 0 ? SndGull : SndEagle, { b.centre.x + std::cos(b.phase) * b.radius, b.height, b.centre.z + std::sin(b.phase) * b.radius });
        }
    }
    for (Ship& s : ships) {
        s.x += s.speed * dt;
        if (s.x > 420) s.x = -420; if (s.x < -420) s.x = 420;
    }
    if (stage == Stage::Beach) {
        // the swash runs up the sand every 8.4 s (see kOceanVS): a wave breaks a moment before
        float before = std::fmod(stageTime - dt, 8.38f), now = std::fmod(stageTime, 8.38f);
        if (now < before) {
            emit(SndWave, { Rnd(g, -8, 8), 0, 14.5f });
            // the breaker throws spray along its whole length; higher seas throw more and higher
            int n = (int)(60 * seaState);
            for (int k = 0; k < n && seaSpray.size() < 900; k++)
                seaSpray.push_back({ { Rnd(g, -30, 30), Rnd(g, -0.3f, 0.1f), Rnd(g, 12.5f, 15.0f) },
                                     { Rnd(g, -0.4f, 0.4f) + windNow * 0.3f, Rnd(g, 1.0f, 2.6f) * std::sqrt(seaState), Rnd(g, -0.8f, 0.3f) }, 0, Rnd(g, 0.12f, 0.4f) });
        }
        // in a strong wind it tears spindrift off the crests all the time
        if (windNow > 3.5f && Rnd(g, 0, 1) < dt * (windNow - 3.5f) * 6 && seaSpray.size() < 900)
            seaSpray.push_back({ { Rnd(g, -30, 30), Rnd(g, -0.2f, 0.3f), Rnd(g, 13, 40) }, { windNow * 0.8f, Rnd(g, 0.3f, 1.0f), 0 }, 0, Rnd(g, 0.15f, 0.5f) });
        if ((waveTimer -= dt) <= 0) { waveTimer = Rnd(g, 70, 140); if (!ships.empty()) emit(SndShipBell, { ships[0].x, 10, ships[0].z }); }
    }
    if (stage == Stage::Temple) {
        // the bell: a pendulum, struck by a swinging log every so often
        float L = 0.9f;
        bellVel += (-9.81f / L * std::sin(bellAngle) - 0.25f * bellVel) * dt;
        bellAngle += bellVel * dt;
        if ((bellTimer -= dt) <= 0) { bellTimer = Rnd(g, 28, 55); bellVel += 0.55f; emit(SndBell, { -10.5f, 2.6f, 10.5f }); }
        if ((chimeTimer -= dt) <= 0) { chimeTimer = Rnd(g, 8, 20); emit(SndChimes, { 8.5f, 3.3f, 7.6f }); }
        // blossom petals: shed from the canopies, flutter down on the breeze, lie on the ground a while
        for (const Tree& t : trees) {
            if (t.stage != Stage::Temple || t.kind != 0) continue;
            int n = (int)(dt * 9) + (Rnd(g, 0, 1) < std::fmod(dt * 9, 1.0f) ? 1 : 0);
            for (int k = 0; k < n && petals.size() < 1400; k++) {
                float a = Rnd(g, 0, 6.28f), r = Rnd(g, 0, t.height * 0.45f);
                petals.push_back({ { t.base.x + std::cos(a) * r, t.height * Rnd(g, 0.55f, 0.95f), t.base.z + std::sin(a) * r }, { 0, 0, 0 }, Rnd(g, 0, 6.28f), 0, false });
            }
        }
        // incense smoke from the burner in front of the hall
        if (smoke.size() < 120 && Rnd(g, 0, 1) < dt * 7) smoke.push_back({ { Rnd(g, -0.05f, 0.05f), 0.95f, 6.2f + Rnd(g, -0.05f, 0.05f) }, { 0, Rnd(g, 0.18f, 0.3f), 0 }, 0, Rnd(g, 0.08f, 0.14f) });
    }
    if (stage == Stage::Cliff && (rockTimer -= dt) <= 0) { rockTimer = Rnd(g, 35, 80); emit(SndRockfall, { Rnd(g, -12, 12), -25, Rnd(g, 20, 45) }); }
    if ((stage == Stage::Temple || stage == Stage::Cliff) && Rnd(g, 0, 1) < dt / 9.0f) emit(SndFlag, stage == Stage::Temple ? Vector3{ Rnd(g, -6, 6), 3.6f, 7 } : Vector3{ -6, 2, 6.2f });
    float wind = stage == Stage::Cliff ? 1.6f : 0.6f;
    for (Petal& p : petals) {
        p.life += dt;
        if (p.lying) continue;
        p.v.x += ((wind * (0.6f + 0.4f * std::sin(stageTime * 0.7f))) - p.v.x) * std::min(1.0f, dt * 1.5f);
        p.v.y += (-0.55f - p.v.y) * std::min(1.0f, dt * 2.0f);
        p.v.z = 0.35f * std::sin(p.life * 3.1f + p.spin);
        p.p = Vector3Add(p.p, Vector3Scale(p.v, dt));
        p.spin += dt * 4.0f;
        if (p.p.y <= 0.004f) { p.p.y = 0.004f; p.lying = true; p.life = 0; }
    }
    petals.erase(std::remove_if(petals.begin(), petals.end(), [](const Petal& p) { return p.lying ? p.life > 25 : p.life > 30; }), petals.end());
    for (Smoke& s : smoke) {
        s.life += dt;
        s.v.x += (0.35f - s.v.x) * dt * 0.3f;   // drifts on the breeze as it cools
        s.p = Vector3Add(s.p, Vector3Scale(s.v, dt));
        s.p.x += std::sin(s.life * 1.7f + s.p.y * 3) * 0.08f * dt;
        s.size += dt * 0.12f;
    }
    smoke.erase(std::remove_if(smoke.begin(), smoke.end(), [](const Smoke& s) { return s.life > 7; }), smoke.end());
    // sea spray: droplets fly up, the mist spreads and drifts off on the wind, then evaporates or falls back
    for (Smoke& s : seaSpray) {
        s.life += dt;
        s.v.y -= 9.81f * 0.35f * dt;                         // fine spray is held up by the air
        s.v.x += (windNow - s.v.x) * dt * 0.8f;
        s.p = Vector3Add(s.p, Vector3Scale(s.v, dt));
        s.size += dt * 0.3f;
    }
    seaSpray.erase(std::remove_if(seaSpray.begin(), seaSpray.end(), [](const Smoke& s) { return s.life > 2.2f || s.p.y < -0.6f; }), seaSpray.end());
}

// ------------------------------------------------------------------------------------------ drawing
void View::DrawSceneModel(int mi, Matrix xf, bool casters) {
    if (mi < 0 || mi >= (int)sceneModels.size()) return;
    Model& M = sceneModels[mi];
    float one = 1, ngl = 1; Vector2 uv1{ 1, 1 }, off{ 0, 0 };
    SetShaderValue(lit, locUseMaps, &one, SHADER_UNIFORM_FLOAT);
    SetShaderValue(lit, locUv, &uv1, SHADER_UNIFORM_VEC2);
    SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &off, SHADER_UNIFORM_VEC2);
    SetShaderValue(lit, GetShaderLocation(lit, "normalGl"), &ngl, SHADER_UNIFORM_FLOAT);
    for (int i = 0; i < M.meshCount; i++) {
        ::Material& mm = M.materials[M.meshMaterial[i]];
        material.maps[MATERIAL_MAP_ALBEDO].texture = mm.maps[MATERIAL_MAP_ALBEDO].texture.id ? mm.maps[MATERIAL_MAP_ALBEDO].texture : Texture2D{ rlGetTextureIdDefault(), 1, 1, 1, 7 };
        material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
        material.maps[MATERIAL_MAP_NORMAL].texture = mm.maps[MATERIAL_MAP_NORMAL].texture.id > 1 ? mm.maps[MATERIAL_MAP_NORMAL].texture : defNormal;
        material.maps[MATERIAL_MAP_ROUGHNESS].texture = mm.maps[MATERIAL_MAP_METALNESS].texture.id > 1 ? mm.maps[MATERIAL_MAP_METALNESS].texture : defArm;
        DrawMesh(M.meshes[i], material, MatrixMultiply(MatrixMultiply(M.transform, xf), Mirror()));
    }
    float zero = 0;
    SetShaderValue(lit, locUseMaps, &zero, SHADER_UNIFORM_FLOAT);
    SetShaderValue(lit, GetShaderLocation(lit, "normalGl"), &zero, SHADER_UNIFORM_FLOAT);
    material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    (void)casters;
}

void View::DrawTexturedBox(int ti, Matrix xf, Vector2 uvScale, bool casters) {
    if (ti < 0) { DrawPart(cube, xf, { 150, 140, 130, 255 }); return; }
    float one = 1, zero = 0; Vector2 off{ 0, 0 };
    SetShaderValue(lit, locUseMaps, &one, SHADER_UNIFORM_FLOAT);
    SetShaderValue(lit, locUv, &uvScale, SHADER_UNIFORM_VEC2);
    SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &off, SHADER_UNIFORM_VEC2);
    material.maps[MATERIAL_MAP_ALBEDO].texture = stageTex[ti].d; material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
    material.maps[MATERIAL_MAP_NORMAL].texture = stageTex[ti].n;
    material.maps[MATERIAL_MAP_ROUGHNESS].texture = stageTex[ti].a;
    DrawMesh(cube, material, MatrixMultiply(xf, Mirror()));
    SetShaderValue(lit, locUseMaps, &zero, SHADER_UNIFORM_FLOAT);
    material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    (void)casters;
}

static int DebugFlags() { static int f = [] { char* v = nullptr; size_t n = 0; int r = 0; if (_dupenv_s(&v, &n, "IC_STAGEDBG") == 0 && v) { r = atoi(v); free(v); } return r; }(); return f; }

void View::DrawBlossomTree(Vector3 b, float h, uint32_t seed, Color bloom, bool casters) {
    std::mt19937 g(seed);
    Color bark{ 66, 48, 38, 255 };
    float lean = Rnd(g, -8, 8);
    Matrix trunk = MatrixMultiply(MatrixMultiply(MatrixScale(0.17f, h * 0.48f, 0.17f), MatrixRotateZ(lean * DEG2RAD)), MatrixTranslate(b.x, b.y, b.z));
    DrawPart(cyl, trunk, bark);
    Vector3 top = Vector3Add(b, { -std::sin(lean * DEG2RAD) * h * 0.48f, h * 0.48f, 0 });
    std::vector<Vector3> ends;
    for (int k = 0; k < 5; k++) {   // limbs spreading up and out
        float yaw = Rnd(g, 0, 360) * DEG2RAD, tilt = Rnd(g, 35, 62) * DEG2RAD, len = h * Rnd(g, 0.28f, 0.4f);
        Vector3 dir{ std::cos(yaw) * std::sin(tilt), std::cos(tilt), std::sin(yaw) * std::sin(tilt) };
        Matrix limb = MatrixMultiply(MatrixMultiply(MatrixScale(0.07f, len, 0.07f), QuaternionToMatrix(QuaternionFromVector3ToVector3({ 0, 1, 0 }, dir))), MatrixTranslate(top.x, top.y, top.z));
        DrawPart(cyl, limb, bark);
        ends.push_back(Vector3Add(top, Vector3Scale(dir, len)));
    }
    if (!(DebugFlags() & 4)) SetSurface(12);
    for (size_t k = 0; k < ends.size(); k++)
        for (int c = 0; c < 2; c++) {
            float r = h * Rnd(g, 0.13f, 0.2f);
            Vector3 p = Vector3Add(ends[k], { Rnd(g, -0.6f, 0.6f), Rnd(g, -0.3f, 0.4f), Rnd(g, -0.6f, 0.6f) });
            Color col = c ? bloom : Color{ (unsigned char)(bloom.r * 0.92f), (unsigned char)(bloom.g * 0.85f), (unsigned char)(bloom.b * 0.95f), 255 };
            DrawPart(sphere, MatrixMultiply(MatrixScale(r * 1.25f, r * 0.85f, r * 1.25f), MatrixTranslate(p.x, p.y, p.z)), col);
        }
    SetSurface(0);
    (void)casters;
}

void View::DrawConifer(Vector3 b, float h, uint32_t seed, bool casters) {
    std::mt19937 g(seed);
    DrawPart(cyl, MatrixMultiply(MatrixScale(h * 0.025f, h * 0.35f, h * 0.025f), MatrixTranslate(b.x, b.y, b.z)), { 62, 44, 34, 255 });
    if (!(DebugFlags() & 4)) SetSurface(12);
    Color green{ (unsigned char)Rnd(g, 26, 40), (unsigned char)Rnd(g, 48, 64), (unsigned char)Rnd(g, 30, 40), 255 };
    for (int k = 0; k < 7; k++) {   // tiers of needle-covered branches, narrowing to the tip
        float t = k / 6.0f, y = h * (0.2f + 0.72f * t), r = h * (0.3f - 0.24f * t), th = h * 0.28f;
        DrawPart(coneMesh, MatrixMultiply(MatrixMultiply(MatrixScale(r, th, r), MatrixRotateY(Rnd(g, 0, 6.28f))), MatrixTranslate(b.x, b.y + y, b.z)), green);
    }
    SetSurface(0);
    (void)casters;
}

void View::DrawPalm(Vector3 b, float h, uint32_t seed, bool casters) {
    // a coconut palm: a slender curving ringed trunk and a crown of drooping, feathery fronds that move in the breeze
    std::mt19937 g(seed);
    float lean = Rnd(g, 8, 18) * DEG2RAD, dir = Rnd(g, 0, 6.28f);
    Vector3 p = b, top = b;
    const int segs = 9;
    for (int i = 0; i < segs; i++) {
        float t = (float)i / segs, ang = lean * (0.3f + 1.2f * t);
        Vector3 d{ std::cos(dir) * std::sin(ang), std::cos(ang), std::sin(dir) * std::sin(ang) };
        float len = h / segs;
        Matrix m = MatrixMultiply(MatrixMultiply(MatrixScale(0.17f - 0.05f * t, len * 1.02f, 0.17f - 0.05f * t), QuaternionToMatrix(QuaternionFromVector3ToVector3({ 0, 1, 0 }, d))), MatrixTranslate(p.x, p.y, p.z));
        DrawPart(cyl, m, { (unsigned char)(118 - 10 * (i % 2)), (unsigned char)(100 - 8 * (i % 2)), 78, 255 });
        p = Vector3Add(p, Vector3Scale(d, len));
    }
    top = p;
    for (int c = 0; c < 4; c++) DrawPart(sphere, MatrixMultiply(MatrixScale(0.11f, 0.12f, 0.11f), MatrixTranslate(top.x + Rnd(g, -0.18f, 0.18f), top.y - 0.25f, top.z + Rnd(g, -0.18f, 0.18f))), { 92, 70, 40, 255 });
    if (!(DebugFlags() & 4)) SetSurface(12);
    float wind = std::sin(stageTime * 1.1f + seed) * 0.08f;
    for (int f = 0; f < 11; f++) {   // each frond: segments arching out and drooping toward the tip
        float yaw = f * 6.283f / 11 + Rnd(g, -0.2f, 0.2f), rise = Rnd(g, 0.25f, 0.55f);
        Vector3 q = top;
        for (int s = 0; s < 6; s++) {
            float t = s / 5.0f, pitch = rise - 1.1f * t * t + wind * t;
            Vector3 d{ std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch) };
            float len = h * 0.065f, wdt = h * (0.05f - 0.03f * t);
            Matrix m = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixScale(len, 0.01f, wdt), MatrixRotateZ(pitch)), MatrixRotateY(-yaw)), MatrixTranslate(q.x + d.x * len * 0.5f, q.y + d.y * len * 0.5f, q.z + d.z * len * 0.5f));
            DrawPart(cube, m, { 52, (unsigned char)(92 + 10 * (f % 3)), 38, 255 });
            q = Vector3Add(q, Vector3Scale(d, len));
        }
    }
    SetSurface(0);
    (void)casters;
}

void View::DrawBirds(bool casters) {
    for (const Bird& b : birds) {
        float x = b.centre.x + std::cos(b.phase) * b.radius, z = b.centre.z + std::sin(b.phase) * b.radius;
        float y = b.height + std::sin(b.phase * 2.3f) * 1.2f;
        float heading = std::atan2(std::cos(b.phase) * (b.speed > 0 ? 1.0f : -1.0f), -std::sin(b.phase) * (b.speed > 0 ? 1.0f : -1.0f));
        // gulls glide with bursts of flapping; eagles soar on still wings with a dihedral; swifts flicker
        float flap = b.kind == 1 ? 0.18f + 0.04f * std::sin(stageTime * 1.3f + b.phase)
                   : b.kind == 0 ? 0.08f + 0.55f * std::sin(stageTime * 9.0f + b.phase * 5) * std::max(0.0f, std::sin(stageTime * 0.6f + b.phase))
                   : 0.5f * std::sin(stageTime * 22.0f + b.phase * 7);
        Color body = b.kind == 0 ? Color{ 232, 234, 238, 255 } : b.kind == 1 ? Color{ 74, 54, 38, 255 } : Color{ 28, 28, 32, 255 };
        Color wing = b.kind == 0 ? Color{ 150, 156, 168, 255 } : body;
        Matrix base = MatrixMultiply(MatrixRotateY(heading), MatrixTranslate(x, y, z));
        float s = b.size;
        DrawPart(sphere, MatrixMultiply(MatrixScale(0.26f * s, 0.07f * s, 0.07f * s), base), body);
        for (int side : { -1, 1 }) {
            Matrix w = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixScale(0.2f * s, 0.008f * s, 0.6f * s), MatrixTranslate(0, 0, side * 0.32f * s)),
                                                    MatrixRotateX(side * flap)), base);
            DrawPart(cube, w, wing);
        }
    }
    (void)casters;
}

void View::DrawTemple(bool casters) {
    int stone = StageTex("japanese_stone_wall"), granite = StageTex("granite_tile_02"), hinoki = StageTex("hinoki_planks"),
        lacquer = StageTex("lacquered_cherry_wood"), plaster = StageTex("red_plaster_weathered"), roof = StageTex("ceramic_roof_01");
    auto box = [&](int t, Vector3 c, Vector3 s, float uvk) { DrawTexturedBox(t, MatrixMultiply(MatrixScale(s.x, s.y, s.z), MatrixTranslate(c.x, c.y, c.z)), { std::max(s.x, s.z) / uvk, s.y / uvk }, casters); };
    // stone platform and steps
    box(stone, { 0, 0.6f, 12.2f }, { 18, 1.2f, 9.6f }, 2.0f);
    box(granite, { 0, 1.21f, 12.2f }, { 17.8f, 0.04f, 9.4f }, 2.2f);
    for (int s = 0; s < 5; s++) box(granite, { 0, 0.12f + s * 0.24f, 7.2f - (4 - s) * 0.3f }, { 4.6f, 0.24f, 0.32f }, 1.5f);
    // columns, beams, walls
    for (int row = 0; row < 2; row++)
        for (int k = 0; k < 6; k++) {
            float x = -6.25f + 2.5f * k, z = row ? 15.9f : 8.1f;
            box(stone, { x, 1.32f, z }, { 0.6f, 0.2f, 0.6f }, 1.0f);
            if (lacquer >= 0) {
                float one = 1; Vector2 uv{ 1, 3 }, off{ 0, 0 };
                SetShaderValue(lit, locUseMaps, &one, SHADER_UNIFORM_FLOAT); SetShaderValue(lit, locUv, &uv, SHADER_UNIFORM_VEC2);
                SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &off, SHADER_UNIFORM_VEC2);
                material.maps[MATERIAL_MAP_ALBEDO].texture = stageTex[lacquer].d; material.maps[MATERIAL_MAP_NORMAL].texture = stageTex[lacquer].n; material.maps[MATERIAL_MAP_ROUGHNESS].texture = stageTex[lacquer].a;
                material.maps[MATERIAL_MAP_ALBEDO].color = { 200, 60, 50, 255 };   // vermilion lacquer over the wood
                DrawMesh(cyl, material, MatrixMultiply(MatrixMultiply(MatrixScale(0.2f, 3.5f, 0.2f), MatrixTranslate(x, 1.4f, z)), Mirror()));
                float zero = 0; SetShaderValue(lit, locUseMaps, &zero, SHADER_UNIFORM_FLOAT);
                material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
            }
        }
    box(hinoki, { 0, 4.95f, 8.1f }, { 13.2f, 0.3f, 0.32f }, 2.0f);
    box(hinoki, { 0, 4.95f, 15.9f }, { 13.2f, 0.3f, 0.32f }, 2.0f);
    for (float x : { -6.25f, 6.25f }) box(hinoki, { x, 4.95f, 12 }, { 0.32f, 0.3f, 8.1f }, 2.0f);
    box(plaster, { 0, 3.1f, 15.9f }, { 12.5f, 3.6f, 0.16f }, 2.5f);
    for (float x : { -6.25f, 6.25f }) box(plaster, { x, 3.1f, 12 }, { 0.16f, 3.6f, 7.8f }, 2.5f);
    box(hinoki, { 0, 2.9f, 13.4f }, { 7.4f, 3.2f, 0.1f }, 1.6f);   // the screened shrine at the back of the hall
    // roof: curved tile slopes over the hall, with a ridge
    if (roof >= 0) {
        float one = 1; Vector2 uv{ 1, 1 }, off{ 0, 0 };
        SetShaderValue(lit, locUseMaps, &one, SHADER_UNIFORM_FLOAT); SetShaderValue(lit, locUv, &uv, SHADER_UNIFORM_VEC2);
        SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &off, SHADER_UNIFORM_VEC2);
        material.maps[MATERIAL_MAP_ALBEDO].texture = stageTex[roof].d; material.maps[MATERIAL_MAP_NORMAL].texture = stageTex[roof].n; material.maps[MATERIAL_MAP_ROUGHNESS].texture = stageTex[roof].a;
        material.maps[MATERIAL_MAP_ALBEDO].color = { 120, 125, 135, 255 };   // grey glazed tiles
        DrawMesh(roofMesh, material, MatrixMultiply(MatrixMultiply(MatrixScale(9.4f, 3.4f, 9.4f), MatrixTranslate(0, 5.05f, 12)), Mirror()));
        DrawMesh(roofMesh, material, MatrixMultiply(MatrixMultiply(MatrixScale(2.2f, 0.9f, 2.2f), MatrixTranslate(-10.5f, 3.0f, 10.5f)), Mirror()));   // bell pavilion
        float zero = 0; SetShaderValue(lit, locUseMaps, &zero, SHADER_UNIFORM_FLOAT);
        material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
        material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
    }
    box(-1, { 0, 8.47f, 12 }, { 8.6f, 0.22f, 0.3f }, 1);
    // stone lanterns in front of the steps
    for (float x : { -3.6f, 3.6f }) {
        box(stone, { x, 0.1f, 6.2f }, { 0.7f, 0.2f, 0.7f }, 1);
        box(stone, { x, 0.65f, 6.2f }, { 0.22f, 0.9f, 0.22f }, 1);
        box(stone, { x, 1.25f, 6.2f }, { 0.46f, 0.36f, 0.46f }, 1);
        DrawPart(coneMesh, MatrixMultiply(MatrixScale(0.48f, 0.3f, 0.48f), MatrixTranslate(x, 1.43f, 6.2f)), { 120, 116, 108, 255 });
    }
    // bell pavilion with its bronze bell (swings when struck)
    for (float dx : { -1.2f, 1.2f }) for (float dz : { -1.2f, 1.2f }) box(hinoki, { -10.5f + dx, 1.5f, 10.5f + dz }, { 0.2f, 3.0f, 0.2f }, 1.5f);
    box(hinoki, { -10.5f, 2.95f, 10.5f }, { 2.6f, 0.18f, 0.2f }, 1.5f);
    Matrix swing = MatrixMultiply(MatrixMultiply(MatrixTranslate(0, -0.95f, 0), MatrixRotateX(bellAngle)), MatrixTranslate(-10.5f, 2.85f, 10.5f));
    DrawPart(bellMesh, MatrixMultiply(MatrixScale(0.42f, 0.85f, 0.42f), swing), { 112, 86, 52, 255 });
    DrawPart(sphere, MatrixMultiply(MatrixMultiply(MatrixScale(0.42f, 0.2f, 0.42f), MatrixTranslate(0, 0.85f, 0)), swing), { 112, 86, 52, 255 });
    // low garden walls
    for (float x : { -9.7f, 9.7f }) box(stone, { x, 0.55f, 2.0f }, { 0.5f, 1.1f, 11.0f }, 2.0f);
}

void View::DrawOcean() {
    if (!stageLoaded) return;
    Shader keep = material.shader;
    material.shader = oceanShader;
    SetupLights(3);
    float sea = -0.45f;
    SetShaderValue(oceanShader, GetShaderLocation(oceanShader, "seaLevel"), &sea, SHADER_UNIFORM_FLOAT);
    SetShaderValue(oceanShader, GetShaderLocation(oceanShader, "seaState"), &seaState, SHADER_UNIFORM_FLOAT);
    SetSurface(8, 0, 0, 3);
    material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
    DrawMesh(oceanMesh, material, Mirror());
    SetSurface(0, 0, 0, 3);
    material.shader = keep;
}

void View::DrawFarScenery() {
    // kilometres away: drawn in its own depth range (see View::Draw), so it never fights the near stage for depth precision
    if (!stageLoaded) return;
    float rough = 0.9f, def = 0.6f;   // rock, scree and forest: matte (no mirror reflections kilometres away)
    SetShaderValue(lit, GetShaderLocation(lit, "roughness"), &rough, SHADER_UNIFORM_FLOAT);
    SetSurface(0);
    if (stage == Stage::Temple || stage == Stage::Cliff)
        DrawPart(terrainMesh, MatrixTranslate(0, stage == Stage::Cliff ? -900.0f : -250.0f, stage == Stage::Cliff ? 0.0f : 1500.0f), WHITE);
    SetShaderValue(lit, GetShaderLocation(lit, "roughness"), &def, SHADER_UNIFORM_FLOAT);
    if (stage == Stage::Cliff && !(DebugFlags() & 16)) DrawCloudSea();
}

void View::DrawCloudSea() {
    SetSurface(10);
    rlDisableDepthMask();
    DrawPart(cloudMesh, MatrixMultiply(MatrixScale(40000, 1, 30000), MatrixTranslate(0, -320, 9000)), WHITE);
    rlEnableDepthMask();
    SetSurface(0);
}

void View::DrawStageSet(bool casters) {
    if (!stageLoaded || stage == Stage::Courtyard) return;
    static int dbg = [] { char* v = nullptr; size_t n = 0; int r = 0; if (_dupenv_s(&v, &n, "IC_STAGEDBG") == 0 && v) { r = atoi(v); free(v); } return r; }();
    if ((dbg & 1) && casters) return;   // 1: no scenery in the shadow maps
    if (dbg & 2) return;                // 2: no scenery at all
    float t = stageTime;
    // shadow passes: the tight map only needs what stands near the fighters
    auto culled = [&](Vector3 at, float r) { return casters && cullRadius > 0 && Vector3Distance({ at.x, 0, at.z }, { cullCentre.x, 0, cullCentre.z }) > cullRadius + r; };
    for (const Prop& p : props) {
        if (p.stage != stage || culled(p.at, 6)) continue;
        Matrix xf = p.xf;
        if (p.sway > 0) {   // plants bend with the wind about their base
            float a = p.sway * 0.035f * std::sin(t * 1.3f + p.at.x * 0.7f + p.at.z) * (stage == Stage::Cliff ? 1.8f : 1.0f);
            xf = MatrixMultiply(MatrixMultiply(MatrixMultiply(xf, MatrixTranslate(-p.at.x, -p.at.y, -p.at.z)), MatrixRotateZ(a)), MatrixTranslate(p.at.x, p.at.y, p.at.z));
        }
        DrawSceneModel(p.model, xf, casters);
    }
    for (const Ship& s : ships) {
        if (casters) break;   // far out at sea: no shadow on the stage
        float bob = std::sin(t * 0.5f + s.bob) * 0.4f, roll = std::sin(t * 0.37f + s.bob) * 2.5f * DEG2RAD;
        Matrix xf = MatrixMultiply(MatrixMultiply(MatrixMultiply(s.fit, MatrixRotateZ(roll)), MatrixRotateY(s.yaw * DEG2RAD)), MatrixTranslate(s.x, -0.45f + bob * 0.4f, s.z));
        DrawSceneModel(s.model, xf, casters);
    }
    for (const Tree& tr : trees) {
        if (tr.stage != stage || culled(tr.base, tr.height)) continue;
        if (tr.kind == 0) DrawBlossomTree(tr.base, tr.height, tr.seed, { 246, 178, 206, 255 }, casters);
        else if (tr.kind == 2) DrawPalm(tr.base, tr.height, tr.seed, casters);
        else DrawConifer(tr.base, tr.height, tr.seed, casters);
    }
    if (stage == Stage::Temple) DrawTemple(casters);
    if (stage == Stage::Cliff) {   // a cairn of stones with a pole for the prayer flags
        std::mt19937 g(9);
        for (int i = 0; i < 9; i++) DrawPart(sphere, MatrixMultiply(MatrixScale(Rnd(g, 0.25f, 0.45f), Rnd(g, 0.15f, 0.25f), Rnd(g, 0.25f, 0.4f)), MatrixTranslate(-7.2f + Rnd(g, -0.4f, 0.4f), 0.12f + i * 0.09f, 5.6f + Rnd(g, -0.4f, 0.4f))), { 128, 124, 118, 255 });
        DrawPart(cyl, MatrixMultiply(MatrixScale(0.04f, 2.7f, 0.04f), MatrixTranslate(-7.2f, 0, 5.6f)), { 90, 70, 50, 255 });
    }
    if (casters) return;
    DrawBirds(false);
    // the beach falls away under the sea; the cliff top drops away to nothing
    if (stage == Stage::Beach) {
        int damp = StageTex("damp_beach_sand");
        Matrix slope = MatrixMultiply(MatrixMultiply(MatrixScale(90, 0.02f, 70), MatrixRotateX(std::atan(0.06f))), MatrixTranslate(0, -2.1f - 0.01f, 42));
        DrawTexturedBox(damp, slope, { 90 / 2.4f, 70 / 2.4f }, false);
    }
    if (stage == Stage::Cliff) {
        int cliff = StageTex("cliff_side");
        DrawTexturedBox(cliff, MatrixMultiply(MatrixScale(80, 120, 2), MatrixTranslate(0, -61.2f, 8.4f)), { 80 / 8.0f, 120 / 8.0f }, false);
        // the lip of the cliff, seen up close by the low fighting camera: broken slabs of rock jutting and tilting
        // along the edge instead of a ruler-straight line where the grass stops
        int rock = StageTex("rocky_terrain_02");
        std::mt19937 g(77);
        for (float x = -18.0f; x < 18.0f; x += Rnd(g, 0.45f, 0.9f)) {
            float w = Rnd(g, 0.6f, 1.5f), h = Rnd(g, 0.25f, 0.7f), d = Rnd(g, 0.5f, 1.3f);
            float z = 7.15f + Rnd(g, -0.15f, 0.55f), top = Rnd(g, -0.12f, 0.18f);
            Matrix xf = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixScale(w, h, d), MatrixRotateX(Rnd(g, -14, 8) * DEG2RAD)),
                                                      MatrixMultiply(MatrixRotateZ(Rnd(g, -10, 10) * DEG2RAD), MatrixRotateY(Rnd(g, -30, 30) * DEG2RAD))),
                                       MatrixTranslate(x, top - h * 0.5f, z));
            DrawTexturedBox(rock, xf, { w / 1.6f, h / 1.6f }, false);
        }
    }
    // prayer flags strung between poles, flapping in the wind; petals; incense smoke
    rlDrawRenderBatchActive();
    BeginShaderMode(litBatch);
    SetupLights(1);
    float flutter = stage == Stage::Cliff ? 1.8f : 1.0f;
    const Color flagCols[5] = { { 40, 80, 190, 255 }, { 235, 235, 230, 255 }, { 200, 40, 40, 255 }, { 40, 140, 70, 255 }, { 235, 200, 40, 255 } };
    rlBegin(RL_QUADS);
    auto quad = [&](Vector3 a, Vector3 b, Vector3 c, Vector3 d, Color col) {
        Vector3 n = Vector3Normalize(Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(d, a)));
        rlColor4ub(col.r, col.g, col.b, 255); rlNormal3f(n.x, n.y, n.z); rlTexCoord2f(0, 0);
        for (Vector3 v : { a, b, c, d }) { Vector3 r = R(v.x, v.y, v.z); rlVertex3f(r.x, r.y, r.z); }
    };
    for (const FlagLine& fl : flagLines) {
        if (fl.stage != stage) continue;
        for (int i = 0; i < fl.count; i++) {
            float u = (i + 0.5f) / fl.count;
            Vector3 p = Vector3Lerp(fl.a, fl.b, u); p.y -= fl.sag * 4 * u * (1 - u);
            float w = 0.19f, h = 0.24f, phase = t * 7.0f * flutter + i * 0.9f;
            Vector3 along = Vector3Normalize(Vector3Subtract(fl.b, fl.a));
            Vector3 blow{ 0.10f * std::sin(phase) * flutter, 0, 0.22f * flutter + 0.08f * std::sin(phase * 1.3f) };
            Vector3 a0 = Vector3Subtract(p, Vector3Scale(along, w / 2)), a1 = Vector3Add(p, Vector3Scale(along, w / 2));
            Vector3 b1 = Vector3Add(Vector3Add(a1, { 0, -h, 0 }), blow), b0 = Vector3Add(Vector3Add(a0, { 0, -h, 0 }), blow);
            quad(a0, a1, b1, b0, flagCols[i % 5]);
        }
    }
    for (const Petal& p : petals) {
        float s = 0.012f, c = std::cos(p.spin), sn = std::sin(p.spin);
        Vector3 ax{ c * s, p.lying ? 0 : sn * s * 0.6f, sn * s }, az{ -sn * s * 0.7f, 0, c * s * 0.7f };
        Vector3 q = p.p;
        quad(Vector3Subtract(Vector3Subtract(q, ax), az), Vector3Subtract(Vector3Add(q, ax), az), Vector3Add(Vector3Add(q, ax), az), Vector3Add(Vector3Subtract(q, ax), az), { 250, 190, 214, 255 });
    }
    rlEnd();
    rlDrawRenderBatchActive();
    EndShaderMode();
    if (!smoke.empty()) {
        Glow(particleLight * 0.8f);
        for (const Smoke& s : smoke) {
            float a = std::min(1.0f, s.life * 2) * std::max(0.0f, 1 - s.life / 7);
            DrawBillboard(cam, softDot, R(s.p.x, s.p.y, s.p.z), s.size, { 200, 200, 205, (unsigned char)(a * 90) });
        }
        EndShaderMode();
    }
}

void View::DrawSeaSpray() {   // after the sea, without writing depth: soft spray in front of the water it rises from
    if (seaSpray.empty()) return;
    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    Glow(particleLight * 1.1f);
    for (const Smoke& s : seaSpray) {
        float a = std::min(1.0f, s.life * 6) * std::max(0.0f, 1 - s.life / 2.2f);
        DrawBillboard(cam, softDot, R(s.p.x, s.p.y, s.p.z), s.size, { 235, 240, 245, (unsigned char)(a * 110) });
    }
    EndShaderMode();
    rlEnableDepthMask();
}

} // namespace ic
