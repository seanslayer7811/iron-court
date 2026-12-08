// Iron Court - real-time 3D view (raylib / OpenGL 3.3).
//
// Hybrid ray tracing: the camera's view is rasterised, then every pixel traces rays through the
// actual scene geometry in the fragment shader (the fighters' body parts, the braziers, the walls
// and the floor, uploaded each frame): soft shadows from the moon and from both torch flames
// (penumbra sized by each light's real size and distance), ray-traced ambient occlusion and
// contact shadows, and mirror/glossy reflections on the water, puddles, wet stone, fresh blood
// and iron. The stream's surface comes from the shallow-water simulation (FightFx::water).
// The older shadow-map path stays as a fallback when ray tracing is switched off.
#pragma once
#include "raylib.h"
#include "../Sim.h"
#include "../FightFx.h"
#include <random>
#include <string>
#include <vector>

namespace ic {

struct Look {
    const char* name;
    Color gi, giDark, skin, hair, band, hands, feet;
};

class View {
public:
    bool Load(const std::string& assetDir, void (*progress)(float, const char*));
    void Unload();

    void Update(const MatchState& s, float dt, bool demo);
    void Draw(const MatchState& s, const FightFx& fx, const Look looks[2], bool demo);
    void DrawHud(const MatchState& s, const FightFx& fx, const Look looks[2], bool vsCpu);

    // effects
    void OnFootfall(float x, float strength, Surface s);
    void OnHit(float x, float y, bool heavy, bool blocked, int facing);
    void OnKO();
    void Announce(const std::string& text, float seconds, Color c, const std::string& sub = "");
    void ShowCombo(int player, int hits);
    void ShowInjury(int player, const std::string& text);
    void ResetHud();
    void Lightning(float strength = 1) { lightning = std::max(lightning, 0.35f * strength); }
    void SetTraining(bool on, const std::string& info) { training = on; trainingInfo = info; }
    void RebuildFloor() { floorDirty = true; }

    // text
    void Text(const std::string& t, float x, float y, float size, Color c, float align = 0, bool shadow = true);
    float UiScale() const { return GetScreenHeight() / 1080.0f; }
    float cameraX = 0, camDist = 4.0f;
    int footwear[2] = {};     // Sfx::Footwear per fighter: drawn over the feet
    bool aftermath = false; float aftermathT = 0;   // camera rises and looks down over a body on the ground
    int weather = 0;          // 0 none, 1 rain, 2 snow (the particles themselves are simulated in FightFx)
    bool rayTracing = true;   // false: shadow map, no reflections
    int closeup = -1;         // test option: frame this fighter's upper body
    bool ShadersOk() const;   // every shader compiled (a GLSL error falls back to raylib's default shader)
    // lighting: night, sunset, day, overcast, storm, sunrise (sun or moon, sky, haze and exposure together)
    int lighting = 1;
    // stages (Stage::Id): scenery, life in the background, and the sounds it makes
    int stage = 0;
    void SetStage(int id);
    struct StageEvent { int kind; float x, y, z; };   // see StageSound in ViewStages.cpp
    enum StageSoundKind { SndGull, SndWave, SndBell, SndEagle, SndRockfall, SndChimes, SndFlag, SndShipBell, SndCount };
    std::vector<StageEvent> TakeStageEvents() { auto e = std::move(stageEvents); stageEvents.clear(); return e; }
    static int LightingCount();
    static const char* LightingName(int i);

    static constexpr float TorchX = 5.4f, TorchZ = 2.6f;

private:
    struct Particle { Vector3 p, v; float life, max, size; Color c; float grav; };
    std::vector<Particle> parts;
    Font font{};
    bool fontLoaded = false;
    Shader lit{}, litBatch{};
    int locView = -1, locLightVP = -1, locShadow = -1, locTime = -1, locUv = -1, locUseMaps = -1, locMoonDir = -1, locTorch = -1, locTorchCol = -1, locFlash = -1;
    int locViewB = -1, locLightVPB = -1, locShadowB = -1, locTorchB = -1, locTorchColB = -1, locFlashB = -1, locMoonDirB = -1;
    // ray tracing / material uniforms, per shader (0 lit, 1 batch)
    struct RtLocs { int rtOn, capCount, capA, capB, capCol, bound, groupEnd, surfaceMode, wetness, porosity, puddles, snowCover, rain, time, waterRect, waterTexel, wallTex, waterTex, roughness,
                    keyColor, keyTan, ambTop, ambBottom, fogColor, fogDensity, skyZenith, skyHorizon; } rl[4]{};
    Shader& ShaderK(int k);   // 0 lit, 1 batch, 2 skinned, 3 ocean
    // realistic fighters: MakeHuman bodies skinned to the live ragdoll (tools/build_fighters.py)
    Shader skin{};
    struct SkinnedModel {
        struct Sub { Mesh mesh{}; Texture2D tex{}; int mode = 6; unsigned int vboIds = 0, vboWeights = 0; };
        std::vector<Sub> subs;
        Color cloth{}, wraps{};
        bool ok = false;
    } models[2];
    bool LoadModel(SkinnedModel& m, const std::string& dir);
    void DrawSkinned(const FightFx& fx, int p, bool casters);

    // ---- stage scenery (ViewStages.cpp)
    struct Tex3 { Texture2D d{}, n{}, a{}; bool ok = false; };
    struct Prop { int model; Matrix xf; int stage; float sway = 0; Vector3 at{}; };
    struct Tree { int stage; Vector3 base; float height; uint32_t seed; int kind; };   // kind 0 blossom, 1 conifer
    struct FlagLine { int stage; Vector3 a, b; int count; float sag; };
    std::vector<Tree> trees;
    std::vector<FlagLine> flagLines;
    struct Bird { Vector3 centre; float radius, speed, phase, height, size; int kind; float callTimer; };
    struct Petal { Vector3 p, v; float spin, life; bool lying; };
    struct Smoke { Vector3 p, v; float life, size; };
    struct Ship { int model; float x, z, speed, yaw, scale, bob; Matrix fit = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; };   // fit: centre, scale to a real length, sit at the waterline
    std::vector<Model> sceneModels;
    std::vector<std::string> sceneModelNames;
    std::vector<Prop> props;
    std::vector<Bird> birds;
    std::vector<Petal> petals;
    std::vector<Smoke> smoke;
    std::vector<Ship> ships;
    std::vector<StageEvent> stageEvents;
    Tex3 stageTex[16];
    std::string stageTexNames[16];
    int floorTex[Stage::Count][Stage::SurfaceCount + 1];   // per stage: surface -> stageTex index, -1 default
    Mesh roofMesh{}, terrainMesh{}, oceanMesh{}, cloudMesh{}, coneMesh{}, bellMesh{};
    Shader oceanShader{};
    Texture2D defNormal{}, defArm{}, softDot{};
    RenderTexture2D shadowWide{};
    Matrix lightVPWide{};
    Camera3D lightCamWide{};
    float stageTime = 0, bellAngle = 0, bellVel = 0, bellTimer = 20, waveTimer = 0, rockTimer = 30, chimeTimer = 12;
    std::mt19937 stageRng{ 4242 };
    bool stageLoaded = false;
    void LoadStageAssets(const std::string& dir, void (*progress)(float, const char*));
    int FindModel(const char* name) const;
    int StageTex(const char* name) const;
    void UpdateStage(float dt);
    void DrawStageSet(bool casters);
    void DrawSceneModel(int m, Matrix xf, bool casters);
    void DrawTexturedBox(int tex, Matrix xf, Vector2 uvScale, bool casters);
    void DrawOcean();
    void DrawSeaSpray();
    void DrawCloudSea();
    void DrawFarScenery();
    void DrawTemple(bool casters);
    void DrawBlossomTree(Vector3 base, float h, uint32_t seed, Color bloom, bool casters);
    void DrawConifer(Vector3 base, float h, uint32_t seed, bool casters);
    void DrawPalm(Vector3 base, float h, uint32_t seed, bool casters);
    Vector3 cullCentre{}; float cullRadius = 0;   // shadow pass culling (0 = draw everything)
    void DrawBirds(bool casters);
    Vector3 KeyFrom() const;   // direction toward the sun or moon (animated at sunrise)
    static constexpr int MaxCaps = 40;
    Vector4 capA[MaxCaps]{}, capB[MaxCaps]{}, capCol[MaxCaps]{}, groupBound[3]{};
    int groupEnd[3]{}, capCount = 0;
    Texture2D waterTex{}; int waterW = 0, waterH = 0;
    std::vector<float> waterPixels;
    // the deformable ground (GroundSim): height, snow layer, standing water, flattened grass per 2 cm cell,
    // drawn as 1 m wide tiles of a 4 cm grid that the vertex shader presses in and lifts
    Texture2D groundTex{}; int groundW = 0, groundH = 0;
    std::vector<float> groundPixels;
    Mesh groundTile{};
    void UploadGround(const FightFx& fx);
    Texture2D liquidTex{}; int liquidW = 0, liquidH = 0;   // blood film, soaked stain, age, crust per 2 cm cell
    std::vector<float> liquidPixels;
    void UploadLiquid(const FightFx& fx);
    Vector3 torchWorld[2] = { { -TorchX, 1.35f, TorchZ }, { TorchX, 1.35f, TorchZ } };
    float wetness = 0, snowCover = 0, rainOn = 0;
    // the sky from the weather simulation: cloud cover and darkness, fog, the drift of the cloud field with the wind
    float skyCover = 0.3f, skyDark = 0.1f, skyFog = 0, cloudBase = 1400, cloudTop = 3200, lastSkyTime = 0;
    Vector2 cloudDrift{ 0, 0 };
    float seaState = 1, windNow = 1;   // waves build and calm down slowly with the wind
    std::vector<Smoke> seaSpray;       // spray thrown up where the waves break, carried off by the wind
    Shader cloudShader{};
    RenderTexture2D cloudRT{};
    void DrawClouds();
    // HDR pipeline: scene in 16-bit float with depth -> bloom chain -> composite (tone map, grade) -> FXAA
    Shader skyShader{}, downShader{}, upShader{}, compositeShader{}, fxaaShader{}, glowShader{};
    RenderTexture2D hdr{}, ldr{}, bloom[6]{};
    int targetW = 0, targetH = 0;
    float particleLight = 1;   // how brightly the scene's light falls on dust, rain and snow
    void EnsureTargets(int w, int h);
    void ReleaseTargets();
    void DrawSky();
    void PostProcess();
    void Glow(float intensity);   // begin drawing particles with the HDR particle shader

    struct Mat { Texture2D diff{}, nor{}, arm{}; bool ok = false; };
    Mat mats[Stage::SurfaceCount + 1];   // + wall
    Mesh plane{}, cube{}, sphere{}, cyl{};
    ::Material material{};   // raylib's (ic::Material is the acoustics one)
    RenderTexture2D shadow{};
    Camera3D cam{}, lightCam{};
    Matrix lightVP{};
    float time = 0, shake = 0, lightning = 0, flash = 0;
    bool training = false, floorDirty = true;
    std::string trainingInfo;
    std::string annText, annSub; float annTime = 0, annMax = 0; Color annColor = WHITE;
    int comboHits[2] = {}; float comboTime[2] = {};
    std::string injuryText[2]; float injuryTime[2] = {};
    float shownHealth[2] = { 1, 1 };

    void SetupLights(int k);   // 0 lit, 1 batch, 2 skinned, 3 ocean
    void SetSurface(int mode, float porosity = 0, float puddles = 0, int k = 0);
    void BuildRtScene(const FightFx& fx, const Look looks[2]);
    void UploadWater(const FightFx& fx);
    void DrawWorld(const MatchState& s, const FightFx& fx, const Look looks[2], bool casters);
    void DrawStage(const FightFx& fx, bool casters);
    void DrawFighter(const FightFx& fx, int p, const Look& look, bool casters);
    void DrawBlood(const FightFx& fx);
    void DrawWater(const FightFx& fx);
    void DrawWeather(const FightFx& fx);
    void DrawPart(Mesh& m, Matrix t, Color c);
    void DrawCapsuleM(Matrix base, float halfHeight, float radius, Color c);
    Color FighterColor(const FightFx& fx, int p, int bone, const Look& look) const;
};

} // namespace ic
