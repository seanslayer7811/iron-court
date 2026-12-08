// Iron Court - physical effects layer (Jolt Physics). See FightFx.h.
#define NOMINMAX
#include "FightFx.h"
#include <unordered_map>
#include "JoltConfig.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Skeleton/SkeletonPose.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Skeleton/Skeleton.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>

using namespace JPH;

namespace ic {

namespace {
    constexpr float M = 0.001f;            // sim units -> metres
    constexpr float WallX = Sim::StageHalf * M + 0.5f;

    // Corpse: a body that is no longer a fighter (the dismemberment test). It lies on the floor, rolls against debris
    // and its own head, but a living fighter walks over and through it instead of being shoved or tipped by it.
    namespace Layer { constexpr ObjectLayer Static = 0, Body = 1, Debris = 2, Corpse = 3; }

    class BPIface final : public BroadPhaseLayerInterface {
    public:
        uint GetNumBroadPhaseLayers() const override { return 2; }
        BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer l) const override { return BroadPhaseLayer(l == Layer::Static ? 0 : 1); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
        const char* GetBroadPhaseLayerName(BroadPhaseLayer l) const override { return (BroadPhaseLayer::Type)l == 0 ? "static" : "moving"; }
#endif
    };
    class ObjVsBP final : public ObjectVsBroadPhaseLayerFilter {
    public: bool ShouldCollide(ObjectLayer o, BroadPhaseLayer b) const override { return o != Layer::Static || b == BroadPhaseLayer(1); }
    };
    class ObjPair final : public ObjectLayerPairFilter {
    public: bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override {
        if (a == Layer::Static && b == Layer::Static) return false;
        if ((a == Layer::Corpse && b == Layer::Body) || (a == Layer::Body && b == Layer::Corpse)) return false;
        return true;
    }
    };

    // user data tags, so a ray hit knows what it struck
    constexpr uint64 TagFloor = 1, TagWall = 2;
    uint64 TagBone(int player, int bone) { return (uint64)(player + 1) * 100 + bone; }
    constexpr int ProxyBone = 99;          // the living fighter's collision capsule

    std::once_flag joltOnce;

    // Ragdoll layout for an ~80 kg, 1.78 m fighter (fighter-local: x forward, y up, z sideways).
    struct PartDef {
        const char* name; int parent; int shape;   // 0 box, 1 capsule, 2 sphere
        float a, b, c;                            // box half extents | capsule half height, radius | sphere radius
        float cy, cz;                             // centre
        float jy;                                 // joint height (same z as the part)
        float twistDir;                           // +1 child above the joint, -1 below
        float normalCone, planeCone, twist;       // limits, radians
        float mass;
        HitRegion region;
    };
    const PartDef kParts[FightFx::BoneCount] = {
        { "pelvis",     -1, 0, 0.10f, 0.09f, 0.15f, 0.95f,  0.00f, 0,     0,  0,     0,     0,    11.0f, HitRegion::Body },
        { "abdomen",     0, 1, 0.06f, 0.12f, 0,     1.14f,  0.00f, 1.04f, 1,  0.35f, 0.35f, 0.30f, 9.0f, HitRegion::Body },
        { "chest",       1, 0, 0.11f, 0.13f, 0.17f, 1.37f,  0.00f, 1.24f, 1,  0.30f, 0.30f, 0.30f, 17.0f, HitRegion::Body },
        { "head",        2, 2, 0.11f, 0,     0,     1.65f,  0.00f, 1.52f, 1,  0.60f, 0.50f, 0.80f, 5.5f, HitRegion::Head },
        { "upperarm_l",  2, 1, 0.11f, 0.05f, 0,     1.32f,  0.23f, 1.46f, -1, 1.40f, 1.20f, 0.60f, 2.2f, HitRegion::Limb },
        { "forearm_l",   4, 1, 0.11f, 0.045f,0,     1.05f,  0.23f, 1.18f, -1, 1.30f, 0.10f, 0.60f, 1.8f, HitRegion::Limb },
        { "upperarm_r",  2, 1, 0.11f, 0.05f, 0,     1.32f, -0.23f, 1.46f, -1, 1.40f, 1.20f, 0.60f, 2.2f, HitRegion::Limb },
        { "forearm_r",   6, 1, 0.11f, 0.045f,0,     1.05f, -0.23f, 1.18f, -1, 1.30f, 0.10f, 0.60f, 1.8f, HitRegion::Limb },
        { "thigh_l",     0, 1, 0.16f, 0.075f,0,     0.70f,  0.10f, 0.90f, -1, 1.20f, 0.60f, 0.40f, 9.5f, HitRegion::Legs },
        { "shin_l",      8, 1, 0.17f, 0.055f,0,     0.30f,  0.10f, 0.52f, -1, 1.20f, 0.05f, 0.10f, 5.0f, HitRegion::Legs },
        { "thigh_r",     0, 1, 0.16f, 0.075f,0,     0.70f, -0.10f, 0.90f, -1, 1.20f, 0.60f, 0.40f, 9.5f, HitRegion::Legs },
        { "shin_r",     10, 1, 0.17f, 0.055f,0,     0.30f, -0.10f, 0.52f, -1, 1.20f, 0.05f, 0.10f, 5.0f, HitRegion::Legs },
    };

    int BoneForRegion(HitRegion r) {
        switch (r) { case HitRegion::Head: return FightFx::Head; case HitRegion::Legs: return FightFx::ThighL; case HitRegion::Limb: return FightFx::ForearmL; default: return FightFx::Chest; }
    }

    // how each floor material takes blood lives in Environment.cpp (PhysicsOf)
    constexpr float BloodDensity = 1060.0f;
    // the two braziers (iron stands with a bowl of burning coals), matching View::TorchX / TorchZ
    constexpr float BrazierX = 5.4f, BrazierZ = 2.6f;

    Vec3f F(Vec3 v) { return { v.GetX(), v.GetY(), v.GetZ() }; }
}

struct FightFx::Impl {
    BPIface bp; ObjVsBP ovb; ObjPair op;
    std::unique_ptr<TempAllocatorImpl> temp;
    std::unique_ptr<JobSystemThreadPool> jobs;
    PhysicsSystem sys;
    Ref<Ragdoll> rag[2];
    BodyID proxy[2];
    bool proxyIn[2] = {}, proxyCrouch[2] = {};
    RefConst<Shape> standShape, crouchShape;
    struct Deb { BodyID id; float size; Surface s; };
    std::deque<Deb> debris;
    std::mt19937 rng{ 20261116 };
    float fx[2] = {}, fy[2] = {}, fvx[2] = {}; int facing[2] = { 1, -1 };
    int bloodyFeet[2] = {}, footSide[2] = {};
    float dripTimer[2] = {};
    // environment bodies: one floor slab per material zone (its own friction), two braziers
    std::vector<BodyID> floor;
    int zoneKey = -999;
    BodyID brazier[2];
    float subVol[2][FightFx::BoneCount] = {};   // submerged volume of each body part last step (m^3)
    Vec3 restCentre[2][FightFx::BoneCount];     // rest pose of each part (fighter space), for skinning
    // active ragdolls: living fighters are physical bodies held in their stance by joint motors
    bool powered[2] = {}, limp[2] = {};
    // dismemberment test: the neck cut through, how long ago, the heartbeat that drives the arterial spurts
    bool decap[2] = {}, headLanded[2] = {}, bodyLanded[2] = {};
    float decapT[2] = {}, beatT[2] = {}, oozeT[2] = {}, headOoze[2] = {}, arrestT[2] = { -1, -1 };
    float pulseT[2] = { -1, -1 }, pulseDur[2] = { 0.3f, 0.3f }, pulseVol[2] = {}, pulsePeak[2] = {}, pulseFill[2] = {};   // the jet of the current heartbeat
    // motion capture: how much of the pose comes from the recording, the idle segment playing, its rest directions
    float mocapW[2] = {}, idleT[2] = {}, segMeanY[2] = {}, playX0[2] = {};
    int seg[2] = { -1, -1 }, lastClip[2] = { -1, -1 }, curSet[2] = {};
    std::unordered_map<int, int> decalCells;   // spatter stains per 5 cm patch of floor
    MotionLibrary::Rest rest[2];
    int createdFacing[2] = { 1, -1 };
    float pelvisY[2] = { 0.94f, 0.94f }, pelvisYaw[2] = {};
    FightFx::PartDims dims[2][FightFx::BoneCount];
    Ref<RagdollSettings> rset[2];
    SkeletonPose pose[2];
    // rig joint centres (fighter space), measured on the real skeleton by tools/build_anatomy.py
    std::map<std::string, Vec3> joints = {
        { "pelvis", Vec3(-0.002f, 0.922f, 0) }, { "spine_01", Vec3(-0.005f, 1.018f, 0) }, { "spine_02", Vec3(-0.015f, 1.179f, 0) },
        { "spine_03", Vec3(-0.040f, 1.334f, 0) }, { "neck_01", Vec3(-0.018f, 1.494f, 0) }, { "head", Vec3(-0.012f, 1.605f, 0) },
        { "head_end", Vec3(0.008f, 1.775f, 0) },
        { "upperarm_l", Vec3(0, 1.446f, 0.173f) }, { "lowerarm_l", Vec3(-0.016f, 1.159f, 0.218f) }, { "hand_l", Vec3(0.035f, 0.922f, 0.259f) },
        { "upperarm_r", Vec3(0, 1.444f, -0.172f) }, { "lowerarm_r", Vec3(-0.016f, 1.159f, -0.215f) }, { "hand_r", Vec3(0.036f, 0.922f, -0.259f) },
        { "thigh_l", Vec3(-0.002f, 0.922f, 0.084f) }, { "calf_l", Vec3(-0.003f, 0.466f, 0.076f) }, { "foot_l", Vec3(-0.014f, 0.074f, 0.086f) },
        { "thigh_r", Vec3(-0.003f, 0.922f, -0.084f) }, { "calf_r", Vec3(-0.003f, 0.466f, -0.075f) }, { "foot_r", Vec3(-0.014f, 0.074f, -0.084f) },
    };
    Vec3 J(const char* n) const { auto it = joints.find(n); return it == joints.end() ? Vec3::sZero() : it->second; }

    float U(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }

    ~Impl() {
        for (auto& r : rag) if (r) { r->RemoveFromPhysicsSystem(); r = nullptr; }
        BodyInterface& bi = sys.GetBodyInterface();
        for (auto& d : debris) { bi.RemoveBody(d.id); bi.DestroyBody(d.id); }
        for (int i = 0; i < 2; i++) if (!proxy[i].IsInvalid()) { if (proxyIn[i]) bi.RemoveBody(proxy[i]); bi.DestroyBody(proxy[i]); }
    }
};

FightFx::FightFx() = default;
FightFx::~FightFx() = default;

bool FightFx::Init(const std::string& anatomyTxt) {
    anatomy.Load(anatomyTxt);   // optional: without it hits still bruise and bleed, but nothing breaks inside
    std::call_once(joltOnce, [] { RegisterDefaultAllocator(); Factory::sInstance = new Factory(); RegisterTypes(); });
    m = std::make_unique<Impl>();
    m->temp = std::make_unique<TempAllocatorImpl>(16 * 1024 * 1024);
    int threads = std::max(1, (int)std::thread::hardware_concurrency() - 2);
    m->jobs = std::make_unique<JobSystemThreadPool>(cMaxPhysicsJobs, cMaxPhysicsBarriers, threads);
    m->sys.Init(4096, 0, 8192, 4096, m->bp, m->ovb, m->op);
    m->sys.SetGravity(Vec3(0, -9.81f, 0));
    PhysicsSettings ps = m->sys.GetPhysicsSettings();
    ps.mNumVelocitySteps = 12;     // stiffer joints for the ragdolls (default 10)
    ps.mNumPositionSteps = 4;
    m->sys.SetPhysicsSettings(ps);

    BodyInterface& bi = m->sys.GetBodyInterface();
    RebuildFloor();   // one slab per floor material, each with its own friction and bounce
    // braziers: iron stand, bowl of coals and a foot plate, ~30 kg and top-heavy; they can be knocked over
    {
        StaticCompoundShapeSettings cs;
        cs.AddShape(Vec3(0, 0.525f, 0), Quat::sIdentity(), new CylinderShape(0.525f, 0.025f, 0.005f));
        cs.AddShape(Vec3(0, 1.09f, 0), Quat::sIdentity(), new CylinderShape(0.07f, 0.22f, 0.005f));
        cs.AddShape(Vec3(0, 0.012f, 0), Quat::sIdentity(), new CylinderShape(0.012f, 0.2f, 0.005f));
        Shape::ShapeResult sr = cs.Create();
        if (sr.IsValid())
            for (int i = 0; i < 2; i++) {
                BodyCreationSettings b(sr.Get(), RVec3(i ? BrazierX : -BrazierX, 0.0005f, BrazierZ), Quat::sIdentity(), EMotionType::Dynamic, Layer::Debris);
                b.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
                b.mMassPropertiesOverride.mMass = 30.0f;
                b.mFriction = 0.6f; b.mRestitution = 0.1f;
                m->brazier[i] = bi.CreateAndAddBody(b, EActivation::DontActivate);
            }
    }
    for (float side : { -1.0f, 1.0f }) {
        BodyCreationSettings wall(new BoxShape(Vec3(0.5f, 6, 10)), RVec3(side * (WallX + 0.5f), 6, 0), Quat::sIdentity(), EMotionType::Static, Layer::Static);
        wall.mUserData = TagWall;
        bi.CreateAndAddBody(wall, EActivation::DontActivate);
    }
    // simple capsule stand-ins, only used when active ragdolls are switched off
    m->standShape = new CapsuleShape(0.62f, 0.24f);    // 1.72 m tall living fighter
    m->crouchShape = new CapsuleShape(0.32f, 0.26f);   // 1.16 m crouched
    for (int i = 0; i < 2; i++) {
        BodyCreationSettings p(m->standShape, RVec3(i ? 1.5f : -1.5f, 0.86f, 0), Quat::sIdentity(), EMotionType::Kinematic, Layer::Body);
        p.mUserData = TagBone(i, ProxyBone);
        m->proxy[i] = bi.CreateBody(p)->GetID();
        m->proxyIn[i] = false;
    }
    // rig measured on the real skeleton
    std::string rig = anatomyTxt.substr(0, anatomyTxt.find_last_of("/\\") + 1) + "rig.txt";
    FILE* f = nullptr;
    if (fopen_s(&f, rig.c_str(), "rb") == 0 && f) {
        char line[256], name[64], parent[64]; float x, y, z;
        while (fgets(line, sizeof line, f))
            if (line[0] != '#' && sscanf_s(line, "%63s %63s %f %f %f", name, (unsigned)sizeof name, parent, (unsigned)sizeof parent, &x, &y, &z) == 5)
                m->joints[name] = Vec3(x, y, z);
        fclose(f);
    }
    m->sys.OptimizeBroadPhase();
    return true;
}

void FightFx::RebuildFloor() {
    int key = (Stage::Override ? (int)*Stage::Override : 99) + 1000 * Stage::current;
    if (key == m->zoneKey) return;
    m->zoneKey = key;
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (BodyID id : m->floor) { bi.RemoveBody(id); bi.DestroyBody(id); }
    m->floor.clear();
    for (const ZoneSpan& z : Stage::Zones(-40.0f, 40.0f)) {
        const SurfacePhysics& sp = PhysicsOf(z.s);
        BodyCreationSettings fl(new BoxShape(Vec3((z.x1 - z.x0) * 0.5f, 1, 10)), RVec3((z.x0 + z.x1) * 0.5f, -1, 0), Quat::sIdentity(), EMotionType::Static, Layer::Static);
        fl.mFriction = sp.friction; fl.mRestitution = sp.restitution; fl.mUserData = TagFloor;
        BodyID id = bi.CreateAndAddBody(fl, EActivation::DontActivate);
        if (!id.IsInvalid()) m->floor.push_back(id);
    }
    water.Build(Stage::Zones(-9.0f, 9.0f));
    ground.Build(Stage::Zones(-40.0f, 40.0f));
    film.Build(ground);
}

bool FightFx::BrazierPose(int i, BonePose& out) const {
    if (!m || m->brazier[i].IsInvalid()) return false;
    RVec3 p; Quat q;
    m->sys.GetBodyInterface().GetPositionAndRotation(m->brazier[i], p, q);
    out.pos = { (float)p.GetX(), (float)p.GetY(), (float)p.GetZ() };
    out.rot[0] = q.GetX(); out.rot[1] = q.GetY(); out.rot[2] = q.GetZ(); out.rot[3] = q.GetW();
    return true;
}

bool FightFx::FootWorld(int p, int side, float& x, float& z, float& yaw) const {
    if (!RagdollActive(p)) return false;
    int b = side == 0 ? ShinL : ShinR;
    RVec3 pos; Quat q;
    m->sys.GetBodyInterface().GetPositionAndRotation(m->rag[p]->GetBodyID(b), pos, q);
    const PartDims& d = m->dims[p][b];
    float face = (float)m->createdFacing[p];
    Vec3 f = Vec3(pos) + q * Vec3(0.06f * face, -d.a - d.b + 0.02f, 0);   // the middle of the sole (as the skinned model draws it)
    Vec3 toe = q * Vec3(face, 0, 0);
    x = f.GetX(); z = f.GetZ(); yaw = std::atan2(toe.GetZ(), toe.GetX());
    return true;
}

bool FightFx::InnerIsPlusV(int p, float x, float z, float yaw) const {
    // the big toe is on the side of the foot toward the body's midline
    float cx = m->fx[p], cz = 0;
    if (RagdollActive(p)) { RVec3 pp = m->sys.GetBodyInterface().GetPosition(m->rag[p]->GetBodyID(Pelvis)); cx = (float)pp.GetX(); cz = (float)pp.GetZ(); }
    float vx = -std::sin(yaw), vz = std::cos(yaw);
    return (cx - x) * vx + (cz - z) * vz > 0;
}

void FightFx::StepCoat(int p, int side, float x, float z, float yaw, Surface surf) {
    FootCoat& c = feet[p][side];
    bool hard = surf == Surface::Stone || surf == Surface::Tile || surf == Surface::Wood || surf == Surface::Metal;
    // on a hard floor the sole prints what it carries: water, mud, sand, snow
    if (hard && c.type && c.amount > 0.05f && !(c.type == 1 && weather.wetness > 0.5f)) {
        Decal fp; fp.kind = Decal::Footprint; fp.coat = (uint8_t)c.type; fp.x = x; fp.z = z; fp.radius = 0.14f; fp.stretch = 2.6f;
        fp.angle = yaw; fp.opacity = std::min(1.0f, c.amount); fp.wetness = 1; fp.seed = (uint32_t)m->rng(); fp.surface = surf;
        decals.push_back(fp);
        c.amount *= c.type == 1 ? 0.72f : 0.6f;
    }
    // and picks up what this floor offers
    float puddle = ground.WaterAt(x, z), snowLayer = ground.SnowAt(x, z);
    if (surf == Surface::Mud) c = { 2, 1.0f };
    else if (snowLayer > 0.01f || surf == Surface::Snow) c = { 4, 0.7f };
    else if (puddle > 0.002f) c = { c.type == 2 ? 2 : 1, std::max(c.amount, 0.85f) };
    else if (surf == Surface::Sand) { if (c.type == 1 || weather.wetness > 0.4f) c = { 3, 1.0f }; else if (c.type == 0 || c.type == 3) c = { 3, 0.35f }; }
    else if (surf == Surface::Dirt && weather.wetness > 0.5f) c = { 2, 0.55f };
    else if (!hard) c.amount *= 0.75f;   // grass and gravel wipe the sole
}

void FightFx::GroundContact(float dt) {
    // bodies down on the ground press their shape into it, drag furrows as they slide, and pick the ground up on their skin
    static int frame = 0;
    bool stampNow = (++frame & 1) == 0;
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (int p = 0; p < 2; p++) {
        if (!m->rag[p] || !Limp(p)) continue;
        for (int b = 0; b < BoneCount; b++) {
            Vec3f a, c; float r;
            PartCapsule(p, b, a, c, r);
            if (std::min(a.y, c.y) - r > 0.03f) continue;
            Vec3 v = bi.GetLinearVelocity(m->rag[p]->GetBodyID(b));
            float load = kParts[b].mass * 9.81f * (1 + std::min(3.0f, std::fabs(v.GetY())) * 0.5f);
            if (stampNow) ground.StampCapsule(a.x, a.z, c.x, c.z, r, load);
            float cx = (a.x + c.x) * 0.5f, cz = (a.z + c.z) * 0.5f;
            if (stampNow && film.BloodAt(cx, cz) > 2e-5f) {   // lying in a pool: the skin takes it up, the body pushes it aside
                float got = film.Press(cx, cz, r + 0.02f, ground);
                damage[p].bloodCover[(int)kParts[b].region] = std::min(1.0f, damage[p].bloodCover[(int)kParts[b].region] + got * 3.0e5f);   // ~0.03 per ml taken up
            }
            Surface surf = Stage::SurfaceAt((int)(cx / M));
            int reg = (int)kParts[b].region;
            DamageModel& dm = damage[p];
            bool wet = weather.wetness > 0.4f || dm.bloodCover[reg] > 0.2f;
            if (surf == Surface::Mud || ground.WaterAt(cx, cz) > 0.003f) dm.mud[reg] = std::min(1.0f, dm.mud[reg] + dt * 0.5f);
            else if (surf == Surface::Sand) dm.sand[reg] = std::min(wet ? 1.0f : 0.4f, dm.sand[reg] + dt * (wet ? 0.3f : 0.06f));   // sand sticks to wet or bloody skin; dry it mostly falls off
            else if (surf == Surface::Dirt) dm.mud[reg] = std::min(1.0f, dm.mud[reg] + dt * (wet ? 0.3f : 0.08f));
            if (ground.SnowAt(cx, cz) > 0.01f || surf == Surface::Snow) dm.snow[reg] = std::min(1.0f, dm.snow[reg] + dt * 0.6f);
        }
    }
    // rain and water wash it off again; snow on the skin melts; what the feet carry dries or melts
    for (int p = 0; p < 2; p++) {
        DamageModel& dm = damage[p];
        float wash = weather.kind == 1 ? weather.precip * dt / 50.0f : 0.0f;
        bool wading = water.Over(m->fx[p]);
        for (int r = 0; r < 4; r++) {
            float w = wash + (wading && r == (int)HitRegion::Legs ? dt / 6.0f : 0.0f);
            dm.mud[r] = std::max(0.0f, dm.mud[r] - w);
            dm.sand[r] = std::max(0.0f, dm.sand[r] - w * 1.5f);
            dm.snow[r] = std::max(0.0f, dm.snow[r] - dt / 40.0f);
        }
        for (auto& c : feet[p]) {
            if (c.type == 1) c.amount = std::max(0.0f, c.amount - dt / 45.0f);
            if (c.type == 4) c.amount = std::max(0.0f, c.amount - dt / 30.0f);
            if (c.amount <= 0) c.type = 0;
        }
    }
    // the prints they leave on hard floors: wet prints evaporate (or vanish into a floor that is wet all over),
    // snow prints melt, mud dries paler and rain washes it and sand away
    bool raining = weather.kind == 1;
    for (Decal& d : decals) {
        if (!d.coat) continue;
        float life = d.coat == 1 ? (raining ? 4.0f : 70.0f) : d.coat == 4 ? (raining ? 20.0f : weather.cold > 0.5f ? 1200.0f : 150.0f)
                   : raining ? 150.0f : 0.0f;
        if (life > 0) d.opacity -= dt / life;
        if (d.coat == 2) d.wetness = std::max(0.0f, d.wetness - dt / 400.0f);
    }
    decals.erase(std::remove_if(decals.begin(), decals.end(), [](const Decal& d) { return d.coat && d.opacity <= 0.02f; }), decals.end());
}

bool FightFx::PartBind(int p, int b, Vec3f& centre, int& face) const {
    if (!RagdollActive(p)) return false;
    centre = F(m->restCentre[p][b]); face = m->createdFacing[p];
    return true;
}

bool FightFx::PartCapsule(int p, int b, Vec3f& a, Vec3f& c, float& r) const {
    if (!RagdollActive(p)) return false;
    RVec3 pos; Quat q;
    m->sys.GetBodyInterface().GetPositionAndRotation(m->rag[p]->GetBodyID(b), pos, q);
    const PartDims& d = m->dims[p][b];
    Vec3 axis(0, 1, 0); float hh;
    if (d.shape == 0) { r = std::max(d.a, d.b); hh = std::max(0.0f, d.c - r); axis = Vec3(0, 0, 1); }   // box -> capsule along its long (sideways) axis
    else if (d.shape == 1) { r = d.b; hh = d.a; }
    else { r = d.a; hh = 0; }
    Vec3 ax = q * axis * std::max(hh, 0.001f);
    a = F(Vec3(pos) - ax); c = F(Vec3(pos) + ax);
    return true;
}

// ---------------------------------------------------------------------------------- events
void FightFx::OnEvent(const SimEvent& e, const MatchState& s) {
    if (!m) return;
    // a decapitated fighter's body lies where it fell: the Sim's dummy carrying on (stepping, blocking) leaves no trace
    if (e.player >= 0 && e.player < 2 && m->decap[e.player] && e.type != EvType::Hit && e.type != EvType::KO) return;
    if ((e.type == EvType::Block || e.type == EvType::Hit) && m->decap[1 - e.player]) return;
    switch (e.type) {
    case EvType::Hit:
        HitDamage(1 - e.player, e, s);
        if (dismember && (AttackId)e.value == AttackId::Uppercut) Decapitate(1 - e.player, s);
        break;
    case EvType::KO: {
        const AttackData& d = Sim::Attack((AttackId)s.p[e.player].attack);
        float dir = (float)s.p[e.player].facing;
        float speed = d.heavy ? 3.4f : 2.3f;
        SpawnRagdoll(1 - e.player, s, { dir * speed, 1.3f, m->U(-0.3f, 0.3f) }, (HitRegion)e.region);
        break;
    }
    case EvType::BodyFall:
        SpawnDebris(e.x * M, (Surface)e.value, 1);
        if (water.Over(e.x * M)) { water.Drop(e.x * M, 0, 20.0f, 2.5f); water.SplashUp(e.x * M, 0, 2.6f, 45, 0.003f, m->rng); }
        break;
    case EvType::Jump: case EvType::Land:
        if (water.Over(e.x * M)) {   // pushing off / landing in ankle-deep water
            bool land = e.type == EvType::Land;
            for (float z : { 0.1f, -0.1f }) { water.Drop(e.x * M, z, land ? 3.0f : 1.5f, land ? 2.2f : 1.2f); water.SplashUp(e.x * M, z, land ? 2.0f : 1.4f, land ? 16 : 8, 0.0025f, m->rng); }
        } else {   // both feet drive in: a landing presses far deeper than a step
            for (int side = 0; side < 2; side++) {
                float x, z, yaw;
                if (!FootWorld(e.player, side, x, z, yaw)) continue;
                ground.StampFoot(x, z, yaw, InnerIsPlusV(e.player, x, z, yaw), 785.0f * 0.5f, e.type == EvType::Land ? 5.0f : 2.4f, ShoeOf(footwear[e.player]));
                StepCoat(e.player, side, x, z, yaw, Stage::SurfaceAt((int)(x / M)));
                {   // both feet driving into liquid: it squirts out from under them, a landing splashes
                    bool sp = false;
                    float pool = film.LiquidAt(x, z, ground), share = pool > 0 ? film.BloodAt(x, z) / pool : 0;
                    float got = film.Press(x, z, 0.08f, ground, &sp);
                    if (got > 2e-8f) m->bloodyFeet[e.player] = 7;
                    if (pool > 5e-5f && side == 0) splashEvents.push_back({ x, z, pool, share, sp || e.type == EvType::Land, true });
                    if ((sp || (e.type == EvType::Land && pool > 6e-4f)) && share > 0.3f) SpawnBlood(e.player, { x, 0.02f, z }, { 0, 1, 0 }, 10, 1.6f, 0.8f);
                }
            }
        }
        break;
    case EvType::Footstep: {
        int i = e.player; float x = e.x * M;
        int side = (m->footSide[i] ^= 1);
        float z = side ? -0.1f : 0.1f, yaw = s.p[i].facing > 0 ? 0.0f : 3.14159f;
        { float fx2, fz2, fy2; if (FootWorld(i, side, fx2, fz2, fy2)) { x = fx2; z = fz2; yaw = fy2; } }   // where the real foot came down
        if (water.Over(x)) {
            // a foot coming down into the stream: crater, ring wave and spray; the water rinses blood, mud and sand off the sole
            float speed = std::min(2.0f, 0.8f + std::fabs(m->fvx[i]) * 0.5f);
            water.Drop(x, z, 1.2f, speed);
            water.SplashUp(x, z, speed * 0.9f, 6 + (int)(speed * 5), 0.002f, m->rng);
            if (m->bloodyFeet[i] > 0) { water.AddBlood(x, z, 1.5e-6f * m->bloodyFeet[i]); m->bloodyFeet[i] = 0; }
            feet[i][side] = { 1, 1.0f };
            break;
        }
        // the foot presses into the ground (prints in sand, snow, mud, dirt, flattened grass) and swaps what it carries
        ground.StampFoot(x, z, yaw, InnerIsPlusV(i, x, z, yaw), 785.0f, 1.0f + std::min(1.0f, std::fabs(m->fvx[i]) * 0.4f), ShoeOf(footwear[i]));
        StepCoat(i, side, x, z, yaw, Stage::SurfaceAt((int)(x / M)));
        {   // stepping into liquid on the floor: blood clings to the sole, the rest squirts out from under it
            bool sp = false;
            float pool = film.LiquidAt(x, z, ground), share = pool > 0 ? film.BloodAt(x, z) / pool : 0;
            float got = film.Press(x, z, 0.075f, ground, &sp);
            if (got > 2e-8f) m->bloodyFeet[i] = 7;   // more than ~0.02 ml on the sole leaves prints
            if (pool > 5e-5f) splashEvents.push_back({ x, z, pool, share, sp, false });
            if (sp && share > 0.3f) SpawnBlood(i, { x, 0.02f, z }, { 0, 1, 0 }, 6, 1.1f, 0.7f);
        }
        if (m->bloodyFeet[i] == 0) {   // stepping into wet blood?
            for (const Decal& d : decals)
                if (!d.onWall && d.wetness > 0.5f && d.radius > 0.012f && std::fabs(d.x - x) < d.radius + 0.08f && std::fabs(d.z - z) < d.radius + 0.08f) { m->bloodyFeet[i] = 7; break; }
            for (const Droplet& d : droplets)   // or into a fresh puddle that is still spreading
                if (d.state == Droplet::Floor && d.spread > 0.01f && std::fabs(d.p.x - x) < d.spread + 0.08f && std::fabs(d.p.z - z) < d.spread + 0.08f) { m->bloodyFeet[i] = 7; break; }
        }
        if (m->bloodyFeet[i] > 0) {
            Decal fp; fp.kind = Decal::Footprint; fp.x = x; fp.z = z; fp.radius = 0.14f; fp.stretch = 2.6f;
            fp.angle = yaw; fp.opacity = m->bloodyFeet[i] / 7.0f; fp.wetness = 0.8f;
            fp.seed = (uint32_t)m->rng(); fp.surface = Stage::SurfaceAt(e.x);
            const SurfacePhysics& sp = PhysicsOf(fp.surface);
            fp.absorbed = std::min(1.0f, sp.absorbRate * 3);               // porous ground drinks the print
            fp.opacity *= 1 + (sp.stainOpacity - 1) * fp.absorbed;
            if (sp.catchOnTop > 0) fp.opacity *= 0.6f;                      // grass: only the blades get marked
            decals.push_back(fp);
            m->bloodyFeet[i]--;
        }
        break;
    }
    default: break;
    }
}

void FightFx::HitDamage(int victim, const SimEvent& e, const MatchState& s) {
    const Fighter& v = s.p[victim];
    const AttackData& d = Sim::Attack((AttackId)e.value);
    int r = std::clamp(e.region, 0, 3);
    HitRegion region = (HitRegion)r;
    DamageModel& dm = damage[victim];
    float dmg = (float)e.value2;
    dm.damageTaken[r] += dmg;
    dm.bruise[r] = std::min(1.0f, dm.bruise[r] + dmg / 450.0f);
    if (region == HitRegion::Head) dm.swelling[r] = std::min(1.0f, dm.swelling[r] + dmg / 700.0f);

    float lx = (e.x - v.x) * v.facing * M, ly = e.y * M;
    // bruises merge with nearby ones and get deeper
    Wound* near = nullptr;
    for (Wound& w : dm.wounds) if (w.type == Wound::Bruise && std::hypot(w.lx - lx, w.ly - ly) < 0.05f) { near = &w; break; }
    if (near) { near->severity = std::min(1.0f, near->severity + dmg / 300.0f); near->size = std::min(0.09f, near->size + 0.004f); }
    else dm.wounds.push_back({ Wound::Bruise, region, lx, ly, 0.025f + dmg / 6000.0f, std::min(1.0f, dmg / 300.0f), 0 });

    // ---- anatomy: trace the blow into the body and test every bone and organ it reaches ----
    AttackId atk = (AttackId)e.value;
    bool kick = atk == AttackId::FrontKick || atk == AttackId::BackKick || atk == AttackId::AirKick || atk == AttackId::LowKick || atk == AttackId::Sweep;
    float forceN = dmg * (kick ? 50.0f : 35.0f);   // jab ~1.4 kN, rear straight ~3.5 kN, roundhouse ~6 kN (measured strike forces)
    // the head snaps back on the neck and limbs swing away, so less of that force loads the bones
    forceN *= region == HitRegion::Head ? 0.75f : region == HitRegion::Body ? 1.0f : 0.6f;
    Fighter standing = v; standing.state = FState::Idle; standing.y = 0; standing.attack = AttackId::None;
    Hurtboxes now = Sim::HurtboxesOf(v), up = Sim::HurtboxesOf(standing);
    auto pick = [&](const Hurtboxes& h) -> const Box& { return region == HitRegion::Head ? h.head : region == HitRegion::Legs ? h.legs : h.body; };
    const Box& bn = pick(now); const Box& bu = pick(up);
    float t = std::clamp((float)(e.y - v.y - bn.y0) / std::max(1, bn.y1 - bn.y0), 0.0f, 1.0f);   // crouching/airborne -> standing body
    float ys = (bu.y0 + t * (bu.y1 - bu.y0)) * M;
    float zs = region == HitRegion::Head ? m->U(-0.025f, 0.025f)
             : region == HitRegion::Legs ? (m->U(0, 1) < 0.5f ? 0.1f : -0.1f)
             : region == HitRegion::Limb ? 0.23f
             : (d.heavy || kick) ? (m->U(0, 1) < 0.5f ? -0.08f : 0.08f) : m->U(-0.04f, 0.04f);   // hooks and kicks go to the sides
    float origin[3] = { 0.30f, ys, zs }, dirIn[3] = { -1, 0, 0 };
    if (!anatomy.parts.empty()) {
        for (const Injury& in : anatomy.Strike(dm.anatomy, origin, dirIn, forceN, kick ? 0.06f : 0.045f)) {
            dm.injuries.push_back(in);
            fresh.push_back({ victim, in });
            Tissue ts = anatomy.parts[in.part].tissue;
            if (in.type == Injury::Fracture) {
                if (ts == Tissue::NasalBone) { dm.bleeding[0] = std::min(1.0f, dm.bleeding[0] + 0.6f); dm.mouthBlood = std::min(1.0f, dm.mouthBlood + 0.5f); dm.swelling[0] = std::min(1.0f, dm.swelling[0] + 0.2f); }
                else if (ts == Tissue::Jaw || ts == Tissue::Maxilla || ts == Tissue::Cheekbone) { dm.mouthBlood = std::min(1.0f, dm.mouthBlood + 0.4f); dm.swelling[0] = std::min(1.0f, dm.swelling[0] + 0.25f); }
                else if (ts == Tissue::Rib) dm.mouthBlood = std::min(1.0f, dm.mouthBlood + 0.1f);
            } else if (in.type == Injury::Contusion && ts == Tissue::Lung) dm.mouthBlood = std::min(1.0f, dm.mouthBlood + 0.3f);
            else if (in.type == Injury::Laceration) dm.internalBleed = std::min(1.0f, dm.internalBleed + 0.4f);
            else if (in.type == Injury::Concussion) dm.concussion = std::min(1.0f, dm.concussion + in.severity * 0.5f);
            if (ts == Tissue::Eye) {
                const AnatomyPart& p = anatomy.parts[in.part];
                dm.wounds.push_back({ Wound::Swelling, HitRegion::Head, p.c[0], p.c[1] - 0.01f, 0.035f, in.severity, 0 });   // black eye
            }
        }
    }

    // the blow physically moves the struck part (head snaps back, torso folds); the muscles bring it back
    if (m->rag[victim] && m->powered[victim]) {
        int bone = region == HitRegion::Head ? Head
                 : region == HitRegion::Legs ? (ys > 0.47f ? ThighL : ShinL)
                 : region == HitRegion::Limb ? ForearmL
                 : (ys > 1.24f ? Chest : Abdomen);
        float dirX = (float)s.p[1 - victim].facing;
        Vec3 impulse = Vec3(dirX, 0.08f, 0) * (forceN * 0.006f);   // ~8 ms of contact
        RVec3 at(e.x * M, e.y * M, zs);
        m->sys.GetBodyInterface().AddImpulse(m->rag[victim]->GetBodyID(bone), impulse, at);
    }

    // skin splits where bone lies just under it (brows, cheekbones, nose, lips) - needs real force
    if (region == HitRegion::Head) {
        float chance = std::clamp((forceN - 1100.0f) / 2500.0f, 0.0f, 1.0f) * 0.6f + 0.03f + dm.damageTaken[r] / 2500.0f;
        if (m->U(0, 1) < chance) {
            bool isNew = true;
            for (Wound& w : dm.wounds) if (w.type == Wound::Cut && std::hypot(w.lx - lx, w.ly - ly) < 0.04f) { w.severity = std::min(1.0f, w.severity + 0.3f); isNew = false; }
            if (isNew) dm.wounds.push_back({ Wound::Cut, region, lx, ly, 0.012f + m->U(0, 0.02f), 0.5f, 0 });
            dm.bleeding[r] = std::min(1.0f, dm.bleeding[r] + 0.3f);
        }
    } else if (d.heavy && m->U(0, 1) < 0.08f) {
        dm.wounds.push_back({ Wound::Abrasion, region, lx, ly, 0.03f, 0.4f, 0 });
        dm.bleeding[r] = std::min(1.0f, dm.bleeding[r] + 0.1f);
    }

    // blood thrown off by the impact
    float dir = (float)s.p[1 - victim].facing;
    Vec3f at{ e.x * M, e.y * M, m->U(-0.05f, 0.05f) };
    int count = 0;
    if (dm.bleeding[r] > 0) count += (int)(dmg / 3.0f * (0.4f + dm.bleeding[r]));
    if (region == HitRegion::Head && d.heavy) count += 6 + (int)(dm.damageTaken[r] / 60.0f);   // split lip, nose
    count = std::min(count, 90);
    if (count > 0) SpawnBlood(victim, at, { dir, 0.35f, 0 }, std::min(400, (int)(count * goreScale)), 2.0f + dmg / 40.0f, 0.55f);
    // broken nose/jaw or a bruised lung: blood comes out of the mouth with the breath the blow forces out
    if (dm.mouthBlood > 0 && (region == HitRegion::Head || d.heavy)) {
        Vec3f mouth{ v.x * M + 0.10f * v.facing, v.y * M + (Sim::IsCrouched(v) ? 0.95f : 1.58f), 0 };
        SpawnBlood(victim, mouth, { dir * 0.8f, 0.25f, 0 }, std::min(300, (int)(dm.mouthBlood * 25 * goreScale)), 1.6f + dmg / 60.0f, 0.4f);
    }
}

std::vector<std::pair<int, Injury>> FightFx::TakeNewInjuries() { std::vector<std::pair<int, Injury>> out; out.swap(fresh); return out; }

void FightFx::SpawnBlood(int victim, Vec3f at, Vec3f dir, int count, float speed, float spread) {
    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z); if (len < 1e-4f) len = 1;
    for (int i = 0; i < count; i++) {
        Droplet d;
        d.p = at; d.owner = victim;
        float sp = speed * m->U(0.35f, 1.15f);
        d.v = { dir.x / len * sp + m->U(-spread, spread) * sp, dir.y / len * sp + m->U(-spread, spread) * sp, m->U(-spread, spread) * sp * 0.8f };
        // many fine droplets, a few large ones (a rough log-normal size spread)
        float u = m->U(0, 1);
        d.radius = 0.0006f + 0.0028f * u * u * u;
        droplets.push_back(d);
        dropletsSpawned++;
    }
}

// spawns drops totalling a real volume (m^3), each between rMin and rMax in radius (a jet or a pour, not a mist)
void FightFx::SpawnBloodVolume(int victim, Vec3f at, Vec3f dir, float volume, float speed, float spread, float rMin, float rMax) {
    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z); if (len < 1e-4f) len = 1;
    int guard = 0;
    while (volume > 0 && guard++ < 1500) {
        Droplet d; d.p = at; d.owner = victim;
        float sp = speed * m->U(0.75f, 1.05f);
        d.v = { dir.x / len * sp + m->U(-spread, spread) * sp, dir.y / len * sp + m->U(-spread, spread) * sp, m->U(-spread, spread) * sp * 0.8f };
        d.radius = m->U(rMin, rMax);
        bool last = d.Volume() >= volume;
        if (last) d.radius = std::cbrt(volume / 4.18879f);   // the last drop takes what is left and ends the loop: no rounding
        droplets.push_back(d); dropletsSpawned++;            // sliver left over to spawn thousands of invisible specks
        if (last) break;
        volume -= d.Volume();
        if (volume < 1e-10f) break;   // under 0.1 microlitre: nothing
    }
}

void FightFx::AddDecal(const Decal& n) {
    // spatter stains on the floor: at most two per 5 cm patch (any more would only overlap, and every one is drawn
    // and shaded; the blood itself is in the liquid film either way)
    if (!n.onWall && n.kind == Decal::Splat) {
        int key = (int)std::floor(n.x / 0.05f) * 4096 + (int)std::floor(n.z / 0.05f);
        int& c = m->decalCells[key];
        if (c >= 2) return;
        c++;
    }
    // merge into a fresh decal close by (blood pooling), searching only recent ones
    size_t from = decals.size() > 600 ? decals.size() - 600 : 0;
    for (size_t i = decals.size(); i-- > from;) {
        Decal& d = decals[i];
        if (d.onWall != n.onWall || d.kind == Decal::Footprint || d.wetness < 0.7f) continue;
        float dist = n.onWall ? std::hypot(d.x - n.x, d.y - n.y) : std::hypot(d.x - n.x, d.z - n.z);
        if (dist < d.radius * 0.6f) {
            d.radius = std::sqrt(d.radius * d.radius + n.radius * n.radius * 0.6f);
            if (d.radius > 0.05f && !d.onWall) d.kind = Decal::Pool;
            d.opacity = std::min(1.0f, d.opacity + 0.05f);
            return;
        }
    }
    decals.push_back(n);
}

// ---------------------------------------------------------------------------------- ragdoll
// Body parts are built between the rig's joints (measured on the real skeleton). Knees and elbows
// are hinges with their real ranges (they only bend one way); hips, shoulders, spine and neck are
// swing-twist joints. Each joint has a motor with a muscle-like strength limit, so a living
// fighter is a physical body that holds its stance - and gets knocked about by real impulses.
void FightFx::BuildRagdoll(int player, float bx, float by, int face, bool powered) {
    BodyInterface& bi = m->sys.GetBodyInterface();
    if (m->rag[player]) { m->rag[player]->RemoveFromPhysicsSystem(); m->rag[player] = nullptr; }
    auto W = [&](Vec3 l) { return RVec3(bx + l.GetX() * face, by + l.GetY(), l.GetZ()); };
    auto mid = [](Vec3 a, Vec3 b) { return (a + b) * 0.5f; };

    struct Def { const char* name; int parent; int shape; Vec3 half; Vec3 centre; Vec3 joint; int jointType; float a, b, c; float torque, k, damp; };
    // joint muscles: peak torque (N m), stiffness (N m/rad) and damping (N m s/rad), human-scale values;
    // stiffness is absolute because each joint carries everything beyond it (the waist holds the whole upper body)
    // jointType 0 swing-twist (a normal cone, b plane cone, c twist), 1 hinge (a min, b max angle, + = forward)
    Vec3 hipL = m->J("thigh_l"), kneeL = m->J("calf_l"), ankL = m->J("foot_l"), hipR = m->J("thigh_r"), kneeR = m->J("calf_r"), ankR = m->J("foot_r");
    Vec3 shL = m->J("upperarm_l"), elL = m->J("lowerarm_l"), wrL = m->J("hand_l"), shR = m->J("upperarm_r"), elR = m->J("lowerarm_r"), wrR = m->J("hand_r");
    Vec3 s1 = m->J("spine_01"), s2 = m->J("spine_02"), neck = m->J("neck_01"), head = m->J("head"), crown = m->J("head_end");
    auto seg = [](Vec3 a, Vec3 b, float r) { return std::max(0.02f, (a - b).Length() * 0.5f - r * 0.5f); };
    Vec3 handL = wrL + Vec3(0, -0.08f, 0), handR = wrR + Vec3(0, -0.08f, 0);   // forearm body includes the hand
    Vec3 toeL = ankL + Vec3(0, -0.03f, 0), toeR = ankR + Vec3(0, -0.03f, 0);
    const Def defs[BoneCount] = {
        { "pelvis",     -1, 0, Vec3(0.10f, 0.09f, 0.15f), m->J("pelvis") + Vec3(0, 0.02f, 0), Vec3::sZero(), 0, 0, 0, 0, 0, 0, 0 },
        { "abdomen",     0, 1, Vec3(seg(s1, s2, 0.12f), 0.12f, 0), mid(s1, s2), s1, 0, 0.35f, 0.35f, 0.30f, 300, 2500, 200 },
        { "chest",       1, 0, Vec3(0.11f, (neck - s2).Length() * 0.5f, 0.17f), mid(s2, neck), s2, 0, 0.30f, 0.30f, 0.30f, 260, 2000, 150 },
        { "head",        2, 2, Vec3(0.105f, 0, 0), mid(head, crown) + Vec3(0.02f, -0.01f, 0), head, 0, 0.60f, 0.50f, 0.80f, 60, 250, 15 },
        { "upperarm_l",  2, 1, Vec3(seg(shL, elL, 0.05f), 0.05f, 0), mid(shL, elL), shL, 0, 1.75f, 1.20f, 0.60f, 90, 400, 25 },
        { "forearm_l",   4, 1, Vec3(seg(elL, handL, 0.045f), 0.045f, 0), mid(elL, handL), elL, 1, -0.05f, 2.50f, 0, 70, 150, 8 },
        { "upperarm_r",  2, 1, Vec3(seg(shR, elR, 0.05f), 0.05f, 0), mid(shR, elR), shR, 0, 1.75f, 1.20f, 0.60f, 90, 400, 25 },
        { "forearm_r",   6, 1, Vec3(seg(elR, handR, 0.045f), 0.045f, 0), mid(elR, handR), elR, 1, -0.05f, 2.50f, 0, 70, 150, 8 },
        { "thigh_l",     0, 1, Vec3(seg(hipL, kneeL, 0.075f), 0.075f, 0), mid(hipL, kneeL), hipL, 0, 1.70f, 0.60f, 0.40f, 320, 2500, 180 },
        { "shin_l",      8, 1, Vec3(seg(kneeL, toeL, 0.055f), 0.055f, 0), mid(kneeL, toeL), kneeL, 1, -2.30f, 0.05f, 0, 300, 2000, 120 },
        { "thigh_r",     0, 1, Vec3(seg(hipR, kneeR, 0.075f), 0.075f, 0), mid(hipR, kneeR), hipR, 0, 1.70f, 0.60f, 0.40f, 320, 2500, 180 },
        { "shin_r",     10, 1, Vec3(seg(kneeR, toeR, 0.055f), 0.055f, 0), mid(kneeR, toeR), kneeR, 1, -2.30f, 0.05f, 0, 300, 2000, 120 },
    };

    Ref<Skeleton> sk = new Skeleton;
    for (const Def& d : defs) sk->AddJoint(d.name, d.parent);
    Ref<RagdollSettings> rs = new RagdollSettings;
    rs->mSkeleton = sk;
    rs->mParts.resize(BoneCount);
    for (int i = 0; i < BoneCount; i++) {
        const Def& d = defs[i];
        RagdollSettings::Part& part = rs->mParts[i];
        Shape* shape = d.shape == 0 ? (Shape*)new BoxShape(d.half) : d.shape == 1 ? (Shape*)new CapsuleShape(d.half.GetX(), d.half.GetY()) : (Shape*)new SphereShape(d.half.GetX());
        m->dims[player][i] = { d.shape, d.half.GetX(), d.half.GetY(), d.half.GetZ() };
        m->restCentre[player][i] = d.centre;
        {   // the part's direction in the rest pose, from its joint out along the segment (for motion capture retargeting)
            Vec3 dir = i == Pelvis ? Vec3(0, 1, 0) : (d.centre - d.joint);
            dir = dir.LengthSq() > 1e-8f ? dir.Normalized() : Vec3(0, -1, 0);
            m->rest[player].dir[i][0] = dir.GetX(); m->rest[player].dir[i][1] = dir.GetY(); m->rest[player].dir[i][2] = dir.GetZ();
        }
        part.SetShape(shape);
        part.mPosition = W(d.centre);
        part.mRotation = Quat::sIdentity();
        part.mMotionType = EMotionType::Dynamic;
        part.mObjectLayer = Layer::Body;
        part.mMotionQuality = EMotionQuality::LinearCast;   // no tunnelling through the floor at speed
        part.mFriction = 0.7f; part.mRestitution = 0.05f;
        part.mLinearDamping = 0.05f; part.mAngularDamping = 0.7f;
        part.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        part.mMassPropertiesOverride.mMass = kParts[i].mass;
        part.mUserData = TagBone(player, i);
        part.mAllowSleeping = !powered;   // a living body never "falls asleep" in a slumped pose
        if (i == Pelvis) {   // the pelvis is the anchor that follows the fight logic; dynamic again when knocked out
            part.mAllowDynamicOrKinematic = true;
            if (powered) part.mMotionType = EMotionType::Kinematic;
        }
        if (d.parent < 0) continue;
        Vec3 down = Vec3(0, (d.centre.GetY() > d.joint.GetY()) ? 1.0f : -1.0f, 0);
        if (d.jointType == 1) {
            HingeConstraintSettings* h = new HingeConstraintSettings;
            h->mPoint1 = h->mPoint2 = W(d.joint);
            h->mHingeAxis1 = h->mHingeAxis2 = Vec3(0, 0, (float)face);
            h->mNormalAxis1 = h->mNormalAxis2 = down;
            h->mLimitsMin = d.a; h->mLimitsMax = d.b;
            h->mMaxFrictionTorque = 1.0f;
            h->mMotorSettings = MotorSettings(ESpringMode::StiffnessAndDamping, d.k, d.damp, 0.0f, d.torque);
            part.mToParent = h;
        } else {
            SwingTwistConstraintSettings* c = new SwingTwistConstraintSettings;
            c->mPosition1 = c->mPosition2 = W(d.joint);
            c->mTwistAxis1 = c->mTwistAxis2 = down;
            c->mPlaneAxis1 = c->mPlaneAxis2 = Vec3((float)face, 0, 0);
            c->mNormalHalfConeAngle = d.a; c->mPlaneHalfConeAngle = d.b;
            c->mTwistMinAngle = -d.c; c->mTwistMaxAngle = d.c;
            c->mMaxFrictionTorque = 1.5f;
            c->mSwingMotorSettings = c->mTwistMotorSettings = MotorSettings(ESpringMode::StiffnessAndDamping, d.k, d.damp, 0.0f, d.torque);
            part.mToParent = c;
        }
    }
    rs->Stabilize();
    // a fighter's own parts don't collide with each other (guard hands rest against the face and chest);
    // they still collide with the floor, walls, debris and the other fighter
    Ref<GroupFilterTable> selfFilter = new GroupFilterTable(BoneCount);
    for (int a = 0; a < BoneCount; a++) for (int b = a + 1; b < BoneCount; b++) selfFilter->DisableCollision(a, b);
    for (int i = 0; i < BoneCount; i++) { rs->mParts[i].mCollisionGroup.SetGroupFilter(selfFilter); rs->mParts[i].mCollisionGroup.SetSubGroupID(i); }
    rs->CalculateBodyIndexToConstraintIndex();
    rs->CalculateConstraintIndexToBodyIdxPair();

    Ragdoll* r = rs->CreateRagdoll((CollisionGroup::GroupID)player, TagBone(player, 0), &m->sys);
    r->AddToPhysicsSystem(EActivation::Activate);
    m->rag[player] = r;
    m->rset[player] = rs;
    m->pose[player].SetSkeleton(sk);
    m->powered[player] = powered;
    m->limp[player] = !powered;
    m->createdFacing[player] = face;
    m->pelvisY[player] = by + m->J("pelvis").GetY() + 0.02f;
    m->pelvisYaw[player] = 0;
    if (m->proxyIn[player]) { bi.RemoveBody(m->proxy[player]); m->proxyIn[player] = false; }
}

void FightFx::SetLimp(int player, bool limp) {
    if (!m->rag[player] || m->limp[player] == limp) return;
    m->limp[player] = limp;
    BodyInterface& bi = m->sys.GetBodyInterface();
    BodyID pel = m->rag[player]->GetBodyID(Pelvis);
    if (!limp) {   // getting up: the pelvis becomes the anchor again, starting from where it lies
        bi.SetMotionType(pel, EMotionType::Kinematic, EActivation::Activate);
        m->pelvisY[player] = (float)bi.GetPosition(pel).GetY();
        return;   // DriveToPoseUsingMotors switches the motors back on
    }
    bi.SetMotionType(pel, EMotionType::Dynamic, EActivation::Activate);
    for (int c = 0; c < (int)m->rag[player]->GetConstraintCount(); c++) {
        TwoBodyConstraint* con = m->rag[player]->GetConstraint(c);
        if (con->GetSubType() == EConstraintSubType::SwingTwist) {
            auto* st = static_cast<SwingTwistConstraint*>(con);
            st->SetSwingMotorState(EMotorState::Off); st->SetTwistMotorState(EMotorState::Off);
        } else if (con->GetSubType() == EConstraintSubType::Hinge) static_cast<HingeConstraint*>(con)->SetMotorState(EMotorState::Off);
    }
}

// The stance the muscles try to hold, from what the fighter is doing in the Sim (joint pitch,
// radians, + = forward). The renderer's animation will replace these simple poses later.
void FightFx::DrivePose(int i, const Fighter& f, float dt) {
    float a[BoneCount] = {};
    bool crouch = Sim::IsCrouched(f);
    a[UpperArmL] = a[UpperArmR] = 0.6f; a[ForearmL] = a[ForearmR] = 1.9f;   // guard
    a[ThighL] = a[ThighR] = 0.08f; a[ShinL] = a[ShinR] = -0.15f;              // soft knees
    if (crouch) { a[ThighL] = a[ThighR] = 1.15f; a[ShinL] = a[ShinR] = -2.1f; a[Abdomen] = 0.4f; a[Chest] = 0.15f; }
    if (f.state == FState::Air || f.state == FState::JumpSquat) { a[ThighL] = a[ThighR] = 0.8f; a[ShinL] = a[ShinR] = -1.4f; }
    if (f.state == FState::Attack) {
        const AttackData& d = Sim::Attack(f.attack);
        float p = std::clamp((float)f.stateFrame / std::max(1, d.startup + d.active / 2), 0.0f, 1.0f);
        if (f.stateFrame > d.startup + d.active) p = std::max(0.0f, 1.0f - (float)(f.stateFrame - d.startup - d.active) / std::max(1, d.recovery));
        auto lerp = [&](float x, float y) { return x + (y - x) * p; };
        switch (f.attack) {
        case AttackId::FrontPunch: case AttackId::CrouchPunch: a[UpperArmL] = lerp(0.6f, 1.5f); a[ForearmL] = lerp(1.9f, 0.1f); break;
        case AttackId::BackPunch: case AttackId::Overhead: a[UpperArmR] = lerp(0.6f, 1.55f); a[ForearmR] = lerp(1.9f, 0.1f); a[Chest] = lerp(0, 0.15f); break;
        case AttackId::Uppercut: a[UpperArmR] = lerp(0.6f, 1.7f); a[ForearmR] = lerp(1.9f, 1.5f); a[Abdomen] = lerp(0.25f, -0.1f); break;
        case AttackId::FrontKick: a[ThighL] = lerp(0.08f, 1.45f); a[ShinL] = lerp(-0.15f, -0.2f); break;
        case AttackId::BackKick: a[ThighR] = lerp(0.08f, 1.55f); a[ShinR] = lerp(-0.15f, -0.1f); a[Abdomen] = lerp(0, -0.2f); break;
        case AttackId::LowKick: a[ThighL] = lerp(1.0f, 0.8f); a[ShinL] = lerp(-1.95f, -0.15f); break;
        case AttackId::Sweep: a[ThighR] = lerp(1.0f, 1.1f); a[ShinR] = lerp(-1.95f, -0.1f); break;
        case AttackId::AirKick: a[ThighL] = lerp(0.8f, 1.3f); a[ShinL] = lerp(-1.4f, -0.2f); break;
        default: break;
        }
    }
    int cf = m->createdFacing[i];
    Quat local[BoneCount];
    for (int b = 0; b < BoneCount; b++) {
        // + = forward for every part: limbs hang down from their joint, the spine and head rise from theirs
        bool rises = b == Abdomen || b == Chest || b == Head;
        local[b] = Quat::sRotation(Vec3(0, 0, (float)cf), rises ? -a[b] : a[b]);
    }

    // motion capture: in a guard without blocking, real recorded fighting-stance idles take over (blended in over a
    // quarter of a second, out faster when the fighter acts); in the motion browser a whole clip plays
    Quat pelvisTilt = Quat::sIdentity(); float lift = 0; bool browse = playClip[i] >= 0 && motion && playClip[i] < motion->Count();
    Vec3 browseAt = Vec3::sZero(); float browseYaw = 0;
    // which recorded set fits what the fighter is doing (a block always keeps the game's own guard)
    bool blocking = f.prevInput & BtnBlock;
    const std::vector<MotionLibrary::Segment>* set = nullptr; int setId = 0; float rate = 1;
    if (f.state == FState::Idle && !blocking && !crouch) { bool w = warmup[i] && !warmUp[i].empty(); set = w ? &warmUp[i] : &idleMoves[i]; setId = w ? 4 : 1; }
    else if (f.state == FState::Walk && !blocking) {
        bool fwdW = f.vx * f.facing > 0; set = fwdW ? &walkFwd[i] : &walkBack[i]; setId = fwdW ? 2 : 3;
        float simV = std::fabs((float)f.vx) * M * Sim::FPS;   // m/s
        if (set && m->seg[i] >= 0 && m->seg[i] < (int)set->size() && m->curSet[i] == setId && motion)
            rate = std::clamp(simV / std::max(0.2f, std::fabs(motion->SegmentSpeed((*set)[m->seg[i]]))), 0.6f, 2.5f);   // feet keep pace with the body
    }
    else if (f.state == FState::Crouch && !blocking) { set = &crouchIdle[i]; setId = 5; }
    if (set && set->empty()) { set = nullptr; setId = 0; }
    if (!browse && setId != m->curSet[i]) {   // a different kind of motion: start a new recording, blending in from the game's pose
        m->curSet[i] = setId; m->seg[i] = -1; m->mocapW[i] = std::min(m->mocapW[i], 0.4f);
    }
    float want = browse ? 1.0f : (motion && set) ? 1.0f : 0.0f;
    m->mocapW[i] += (want - m->mocapW[i]) * std::min(1.0f, dt * (want > m->mocapW[i] ? 5.0f : 9.0f));
    const std::vector<MotionLibrary::Segment>& idleMovesSet = set ? *set : idleMoves[i];
    if (motion && m->mocapW[i] > 0.002f && (browse || !idleMovesSet.empty())) {
        MotionLibrary::Frame fr;
        if (browse) {
            const auto& info = motion->Info(playClip[i]);
            if (m->lastClip[i] != playClip[i]) { m->lastClip[i] = playClip[i]; playTime[i] = 0; m->playX0[i] = f.x * M; }
            playTime[i] += dt;
            if (playTime[i] > info.seconds) playTime[i] = 0;   // loop
            fr = motion->Sample(playClip[i], playTime[i]);
            // root motion: the clip's own travel and turning, from where the fighter stood, kept on the stage
            // a mirrored fighter flips x only; the clip's heading grows as the actor turns right, which in fighter space
            // (x forward, z left) is a positive turn about +y
            float x = std::clamp(m->playX0[i] + fr.dx * cf, -6.5f, 6.5f), z = std::clamp(fr.dz, -2.0f, 2.0f);
            browseAt = Vec3(x, fr.rootY - 0.045f, z);
            browseYaw = fr.heading * (float)cf;
        } else {
            m->lastClip[i] = -1;
            const auto& segs = idleMovesSet;
            m->idleT[i] += dt * rate;
            if (m->seg[i] < 0 || m->seg[i] >= (int)segs.size() || m->idleT[i] > segs[m->seg[i]].length) {
                m->seg[i] = (int)(m->rng() % segs.size()); m->idleT[i] = 0;
                const auto& s = segs[m->seg[i]];
                float sum = 0; for (int k = 0; k < 8; k++) sum += motion->Sample(s.clip, s.start + s.length * k / 8).rootY;
                m->segMeanY[i] = sum / 8;
            }
            const auto& s = segs[m->seg[i]];
            fr = motion->Sample(s.clip, s.start + m->idleT[i]);
            lift = (fr.rootY - m->segMeanY[i]) * m->mocapW[i];   // the stance's bounce
        }
        Quatf q[BoneCount];
        MotionLibrary::Retarget(fr, m->rest[i], q);
        float w = m->mocapW[i];
        auto mirror = [&](const Quatf& r) { return cf < 0 ? Quat(r.x, -r.y, -r.z, r.w) : Quat(r.x, r.y, r.z, r.w); };   // a fighter built facing left is a mirror image
        for (int b = 1; b < BoneCount; b++) local[b] = local[b].SLERP(mirror(q[b]), w).Normalized();
        pelvisTilt = Quat::sIdentity().SLERP(mirror(q[Pelvis]), w).Normalized();
        {   // the hips never pitch or roll more than about 25 degrees in footwork: cap what a recording (or a stumble in it) asks
            float ang = 2 * std::acos(std::clamp(std::fabs(pelvisTilt.GetW()), 0.0f, 1.0f));
            if (ang > 0.44f) pelvisTilt = Quat::sIdentity().SLERP(pelvisTilt, 0.44f / ang).Normalized();
        }
    }
    for (int b = 0; b < BoneCount; b++) m->pose[i].GetJoint(b).mRotation = local[b];
    m->rag[i]->DriveToPoseUsingMotors(m->pose[i]);

    // the pelvis follows the Sim's position (that is where the fight logic says the fighter is)
    BodyInterface& bi = m->sys.GetBodyInterface();
    BodyID pel = m->rag[i]->GetBodyID(Pelvis);
    float targetY = f.y * M + (crouch ? 0.50f : m->J("pelvis").GetY()) + lift;
    m->pelvisY[i] += (targetY - m->pelvisY[i]) * std::min(1.0f, dt * 12.0f);
    float yaw = f.facing == cf ? 0.0f : 3.14159265f;   // turned around after a cross-up
    m->pelvisYaw[i] += (yaw - m->pelvisYaw[i]) * std::min(1.0f, dt * 10.0f);
    if (browse) { bi.MoveKinematic(pel, RVec3(browseAt.GetX(), browseAt.GetY(), browseAt.GetZ()), Quat::sRotation(Vec3(0, 1, 0), browseYaw) * pelvisTilt, dt); return; }
    bi.MoveKinematic(pel, RVec3(f.x * M, m->pelvisY[i], 0), Quat::sRotation(Vec3(0, 1, 0), m->pelvisYaw[i]) * pelvisTilt, dt);
}

void FightFx::SpawnRagdoll(int victim, const MatchState& s, Vec3f push, HitRegion region) {
    // knockout: the muscles let go
    const Fighter& f = s.p[victim];
    if (!m->rag[victim]) BuildRagdoll(victim, f.x * M, f.y * M, f.facing, false);
    SetLimp(victim, true);
    m->powered[victim] = false;
    BodyInterface& bi = m->sys.GetBodyInterface();
    Ragdoll* r = m->rag[victim];
    for (int i = 0; i < BoneCount; i++) bi.AddLinearVelocity(r->GetBodyID(i), Vec3(push.x, push.y, push.z));
    // the struck part takes the brunt (whiplash on head shots, folding on body shots)
    bi.AddImpulse(r->GetBodyID(BoneForRegion(region)), Vec3(push.x * 9, push.y * 2, 0));
}

// ---------------------------------------------------------------------------------- dismemberment (test)
// An uppercut through the jaw that tears the head off: the neck joint is cut, the head flies with the blow's momentum
// and now collides with its own body, the body loses all muscle tone at once and drops, and both cut ends bleed.
// The carotid and vertebral arteries spurt with each heartbeat (about 1.6 a second, slowing), at a pressure that
// falls as the body bleeds out over the next ten seconds or so; between beats the veins pour. For the first two
// seconds spinal reflexes twitch the limbs.
bool FightFx::Decapitated(int p) const { return m && m->decap[p]; }
int FightFx::BloodyFeet(int p) const { return m ? m->bloodyFeet[p] : 0; }

bool FightFx::NeckStumps(int p, Vec3f& bodyEnd, Vec3f& bodyDir, Vec3f& headEnd, Vec3f& headDir) const {
    if (!m || !m->rag[p]) return false;
    const BodyInterface& bi = m->sys.GetBodyInterface();
    RVec3 cp, hp; Quat cq, hq;
    bi.GetPositionAndRotation(m->rag[p]->GetBodyID(Chest), cp, cq);
    bi.GetPositionAndRotation(m->rag[p]->GetBodyID(Head), hp, hq);
    Vec3 up = cq * Vec3(0, 1, 0), hdown = hq * Vec3(0, -1, 0);
    Vec3 b = Vec3(cp) + up * (m->dims[p][Chest].b + 0.03f), h = Vec3(hp) + hdown * (m->dims[p][Head].a * 0.85f);
    bodyEnd = { b.GetX(), b.GetY(), b.GetZ() }; bodyDir = { up.GetX(), up.GetY(), up.GetZ() };
    headEnd = { h.GetX(), h.GetY(), h.GetZ() }; headDir = { hdown.GetX(), hdown.GetY(), hdown.GetZ() };
    return true;
}

void FightFx::Decapitate(int v, const MatchState& s) {
    const Fighter& f = s.p[v];
    if (!m->rag[v]) BuildRagdoll(v, f.x * M, f.y * M, f.facing, true);
    Ragdoll* r = m->rag[v];
    BodyInterface& bi = m->sys.GetBodyInterface();
    int ci = m->rset[v]->GetConstraintIndexForBodyIndex(Head);
    if (ci >= 0) r->GetConstraint(ci)->SetEnabled(false);   // the neck is cut through
    {   // the head now collides with its own body (it was filtered out while attached)
        BodyLockWrite lk(m->sys.GetBodyLockInterface(), r->GetBodyID(Head));
        if (lk.Succeeded()) lk.GetBody().SetCollisionGroup(CollisionGroup());
    }
    // no longer a fighter: the body and head become a corpse that a living fighter walks over and through
    for (int b = 0; b < BoneCount; b++) bi.SetObjectLayer(r->GetBodyID(b), Layer::Corpse);
    SetLimp(v, true);
    m->powered[v] = false;
    m->decap[v] = true; m->decapT[v] = 0; m->beatT[v] = 0.6f; m->oozeT[v] = 0; m->arrestT[v] = -1; m->headOoze[v] = 0; m->headLanded[v] = m->bodyLanded[v] = false;
    float dir = (float)s.p[1 - v].facing;   // the uppercut drives up and away from the attacker
    BodyID head = r->GetBodyID(Head);
    bi.SetLinearVelocity(head, Vec3(dir * m->U(1.0f, 1.8f), m->U(4.2f, 5.6f), m->U(-0.4f, 0.4f)));
    bi.SetAngularVelocity(head, Vec3(m->U(-5, 5), m->U(-3, 3), -dir * m->U(9, 15)));
    // the body takes the rest of the blow: the chest is shoved back and up, then everything goes slack
    bi.AddLinearVelocity(r->GetBodyID(Chest), Vec3(dir * 0.9f, 0.7f, 0));
    bi.AddLinearVelocity(r->GetBodyID(Abdomen), Vec3(dir * 0.4f, 0.2f, 0));
    Vec3f be, bd, he, hd;
    if (NeckStumps(v, be, bd, he, hd)) {
        // the burst as the neck tears: what was in the cut vessels and tissue, about 40 ml from the body, 15 from the head
        float big = goreScale > 2 ? 1.6f : 1.0f;   // more blood comes as bigger drops, not just more of them
        SpawnBloodVolume(v, be, { bd.x + dir * 0.4f, bd.y + 0.3f, bd.z }, 40e-6f * goreScale, 3.6f, 0.35f, 0.0012f * big, 0.004f * big);
        SpawnBloodVolume(v, he, { hd.x, hd.y, hd.z }, 15e-6f * goreScale, 1.4f, 0.5f, 0.001f * big, 0.003f * big);
        bloodLost[v] += 55;
        goreEvents.push_back({ 0, v, be.x, be.y, be.z, 1 });
    }
    damage[v].bloodCover[(int)HitRegion::Head] = std::min(1.0f, damage[v].bloodCover[(int)HitRegion::Head] + 0.5f);
    damage[v].bloodCover[(int)HitRegion::Body] = std::min(1.0f, damage[v].bloodCover[(int)HitRegion::Body] + 0.25f);
}

void FightFx::StepDecapitated(float dt) {
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (int v = 0; v < 2; v++) {
        if (!m->decap[v] || !m->rag[v]) continue;
        float t = (m->decapT[v] += dt);
        Vec3f be, bd, he, hd;
        if (!NeckStumps(v, be, bd, he, hd)) continue;
        // the circulation, with real human values. With the brainstem gone the heart beats on at its own pace (about 100
        // a minute), slowing as oxygen runs out; each beat pumps the 70 ml it has, less as the blood runs out (Frank-
        // Starling), about half of it out of the cut carotid and vertebral arteries as jets at the arterial pressure
        // (v = sqrt(2 P / rho): 5.5 m/s at 120 mmHg); the jugular veins pour steadily; the head drains what it held.
        float V0 = bloodVolumeMl[v], V = std::max(0.0f, V0 - bloodLost[v]);
        float fill = std::clamp((V / V0 - 0.55f) / 0.45f, 0.0f, 1.0f);
        float hr = 100.0f / 60.0f * std::exp(-t / 60.0f);
        // cardiac arrest: with about 40% of the blood gone (class IV haemorrhage) the pressure collapses and the starved
        // heart fibrillates and stops, in practice within about half a minute of a decapitation. After that only
        // gravity drains the cut vessels: a pour that dwindles to drips over about twenty seconds, then nothing.
        if (m->arrestT[v] < 0 && (bloodLost[v] / V0 > 0.4f || t > 35 || fill < 0.12f)) m->arrestT[v] = t;
        bool beating = m->arrestT[v] < 0;
        float since = beating ? 0 : t - m->arrestT[v];
        if (!beating && since > 25 && t > 30) { // the body has finished bleeding: only the head landing check below still matters
            fill = 0;
        }
        if (beating) {
            m->beatT[v] += dt * hr;
            if (m->beatT[v] >= 1) {
                m->beatT[v] -= 1;
                float sv = 70 * fill, out = 0.5f * sv;                       // ml
                float pmm = 30 + 90 * fill;                                  // systolic pressure, mmHg
                float jet = std::sqrt(2 * pmm * 133.3f / 1060.0f);           // m/s
                // a 5 mm jet breaks up into drops about twice its width (Rayleigh)
                // the beat is released over systole (~0.3 s) as one pressure pulse (see below), not all at once
                m->pulseT[v] = 0; m->pulseDur[v] = 0.28f + 0.06f * (1 - fill);
                m->pulseVol[v] = out * 1e-6f * goreScale; m->pulsePeak[v] = jet; m->pulseFill[v] = fill;
                bloodLost[v] += out;
                goreEvents.push_back({ 1, v, be.x, be.y, be.z, fill });
                damage[v].bloodCover[(int)HitRegion::Body] = std::min(1.0f, damage[v].bloodCover[(int)HitRegion::Body] + 0.01f);
            }
        }
        if (m->pulseT[v] >= 0) {
            // an arterial jet through one heartbeat: the pressure rises and falls over systole (a half sine), so the blood
            // leaves as one coherent stream whose speed follows sqrt(pressure) (v = sqrt(2P/rho)); the stream breaks up into
            // drops about twice its width (Rayleigh), and at the pressure peak the fastest edge of it atomizes into a fine mist
            float dur = m->pulseDur[v], x0 = m->pulseT[v] / dur, x1 = std::min(1.0f, (m->pulseT[v] + dt) / dur);
            float share = 0.5f * (std::cos(3.14159265f * x0) - std::cos(3.14159265f * x1));   // of the beat's volume, this step
            float xm = 0.5f * (x0 + x1), p = std::sin(3.14159265f * xm);
            float speed = 0.4f + m->pulsePeak[v] * std::sqrt(std::max(0.0f, p));
            float big = goreScale > 2 ? 1.5f : 1.0f, fl = m->pulseFill[v];
            SpawnBloodVolume(v, be, bd, m->pulseVol[v] * share, speed, 0.02f + 0.03f * (1 - fl), 0.0025f * big, 0.005f * big);
            if (p > 0.7f) SpawnBloodVolume(v, be, bd, std::min(0.04e-6f, m->pulseVol[v] * share * 0.03f), speed * 1.05f, 0.12f, 0.0006f, 0.0011f);   // a fine mist (a few dozen drops, not thousands)
            m->pulseT[v] += dt;
            if (m->pulseT[v] >= dur) m->pulseT[v] = -1;
        }
        {   // veins (about 6 ml/s at first), and the head draining its ~150 ml
            float venous = beating ? 6.0f * fill : (since < 25 ? 3.0f * std::exp(-since / 5.0f) : 0.0f);
            float head = t < 30 ? 10.0f * std::exp(-t / 6.0f) : 0.0f;
            m->oozeT[v] += dt * venous / 0.15f;     // in drops of 0.15 ml
            while (m->oozeT[v] >= 1) { m->oozeT[v] -= 1; SpawnBloodVolume(v, be, bd, 0.15e-6f * goreScale, 0.35f, 0.5f, 0.002f, 0.0035f * std::cbrt(goreScale)); droplets.back().age = 1; bloodLost[v] += 0.15f; }
            m->headOoze[v] += dt * head / 0.15f;
            while (m->headOoze[v] >= 1) { m->headOoze[v] -= 1; SpawnBloodVolume(v, he, hd, 0.15e-6f * goreScale, 0.25f, 0.5f, 0.002f, 0.0035f * std::cbrt(goreScale)); droplets.back().age = 1; }
        }
        damage[v].internalBleed = std::max(damage[v].internalBleed, std::min(1.0f, bloodLost[v] / V0 * 2.5f));   // pallor as it drains
        // spinal reflexes: the limbs twitch for the first couple of seconds, weaker each time
        if (t < 2.4f && m->U(0, 1) < dt * 9) {
            static const int limbs[] = { UpperArmL, ForearmL, UpperArmR, ForearmR, ThighL, ShinL, ThighR, ShinR };
            int b = limbs[m->rng() % 8];
            float k = (1 - t / 2.4f) * 0.9f;
            bi.AddAngularImpulse(m->rag[v]->GetBodyID(b), Vec3(m->U(-1, 1), m->U(-1, 1), m->U(-1, 1)) * k);
        }
        // the head hitting the ground
        RVec3 hp = bi.GetPosition(m->rag[v]->GetBodyID(Head));
        Vec3 hv = bi.GetLinearVelocity(m->rag[v]->GetBodyID(Head));
        {   // the body coming down
            RVec3 cp = bi.GetPosition(m->rag[v]->GetBodyID(Chest));
            if (!m->bodyLanded[v] && t > 0.15f && cp.GetY() < 0.24f) { m->bodyLanded[v] = true; goreEvents.push_back({ 3, v, (float)cp.GetX(), (float)cp.GetY(), (float)cp.GetZ(), 1 }); }
        }
        if (!m->headLanded[v] && t > 0.25f && hp.GetY() < m->dims[v][Head].a + 0.04f && hv.GetY() > -1.0f) {
            m->headLanded[v] = true;
            goreEvents.push_back({ 2, v, (float)hp.GetX(), (float)hp.GetY(), (float)hp.GetZ(), std::min(1.0f, -hv.GetY() * 0.3f + 0.5f) });
        }
    }
}

bool FightFx::RagdollActive(int p) const { return m && m->rag[p] != nullptr; }
FightFx::PartDims FightFx::PartShape(int p, int b) const { return m ? m->dims[p][b] : PartDims{}; }
bool FightFx::Limp(int p) const { return m && m->rag[p] != nullptr && m->limp[p]; }

void FightFx::RagdollPose(int p, BonePose out[BoneCount]) const {
    if (!RagdollActive(p)) return;
    const BodyInterface& bi = m->sys.GetBodyInterface();
    for (int i = 0; i < BoneCount; i++) {
        RVec3 pos; Quat q;
        bi.GetPositionAndRotation(m->rag[p]->GetBodyID(i), pos, q);
        out[i].pos = { (float)pos.GetX(), (float)pos.GetY(), (float)pos.GetZ() };
        out[i].rot[0] = q.GetX(); out[i].rot[1] = q.GetY(); out[i].rot[2] = q.GetZ(); out[i].rot[3] = q.GetW();
    }
}

// ---------------------------------------------------------------------------------- debris
void FightFx::SpawnDebris(float x, Surface surf, int /*scale*/) {
    int count; float minS, maxS; bool round = false, splinter = false;
    switch (surf) {
    case Surface::Gravel: count = 12; minS = 0.006f; maxS = 0.016f; break;
    case Surface::Stone:  count = 4;  minS = 0.004f; maxS = 0.010f; break;
    case Surface::Wood:   count = 5;  minS = 0.004f; maxS = 0.008f; splinter = true; break;
    case Surface::Snow:   count = 10; minS = 0.012f; maxS = 0.035f; round = true; break;
    case Surface::Mud:    count = 7;  minS = 0.010f; maxS = 0.025f; round = true; break;
    case Surface::Sand: case Surface::Dirt: count = 6; minS = 0.005f; maxS = 0.012f; round = true; break;
    default: return;   // grass, metal, tile, water: nothing loose to throw up
    }
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (int i = 0; i < count; i++) {
        float sz = m->U(minS, maxS);
        Shape* sh = round ? (Shape*)new SphereShape(sz)
                  : splinter ? (Shape*)new BoxShape(Vec3(sz * 6, sz * 0.5f, sz))
                  : (Shape*)new BoxShape(Vec3(sz, sz * m->U(0.5f, 1.0f), sz * m->U(0.6f, 1.0f)));
        BodyCreationSettings b(sh, RVec3(x + m->U(-0.35f, 0.35f), sz + 0.01f, m->U(-0.25f, 0.25f)),
                               Quat::sRotation(Vec3(0, 1, 0), m->U(0, 6.28f)), EMotionType::Dynamic, Layer::Debris);
        b.mFriction = round ? 0.9f : 0.6f; b.mRestitution = round ? 0.05f : 0.3f;
        b.mLinearVelocity = Vec3(m->U(-1.2f, 1.2f), m->U(0.8f, 2.6f), m->U(-0.8f, 0.8f));
        b.mAngularVelocity = Vec3(m->U(-20, 20), m->U(-20, 20), m->U(-20, 20));
        BodyID id = bi.CreateAndAddBody(b, EActivation::Activate);
        if (id.IsInvalid()) break;
        m->debris.push_back({ id, sz, surf });
    }
    while (m->debris.size() > 160) { bi.RemoveBody(m->debris.front().id); bi.DestroyBody(m->debris.front().id); m->debris.pop_front(); }
}

std::vector<FightFx::Debris> FightFx::DebrisPoses() const {
    std::vector<Debris> out;
    if (!m) return out;
    const BodyInterface& bi = m->sys.GetBodyInterface();
    for (auto& d : m->debris) {
        RVec3 p; Quat q; bi.GetPositionAndRotation(d.id, p, q);
        out.push_back({ { (float)p.GetX(), (float)p.GetY(), (float)p.GetZ() }, { q.GetX(), q.GetY(), q.GetZ(), q.GetW() }, d.size, d.s });
    }
    return out;
}

// ---------------------------------------------------------------------------------- step
void FightFx::Step(const MatchState& s, float dt) {
    if (!m) return;
    BodyInterface& bi = m->sys.GetBodyInterface();
    RebuildFloor();   // training "floor test" changes the material under the whole stage

    // living fighters are kinematic bodies that follow the Sim: debris bounces off their legs,
    // blood lands on them
    for (int i = 0; i < 2; i++) {
        const Fighter& f = s.p[i];
        m->fx[i] = f.x * M; m->fy[i] = f.y * M; m->facing[i] = f.facing; m->fvx[i] = (f.vx + f.pushVx) * M * Sim::FPS;
        if (activeRagdolls) {
            if (!m->rag[i]) BuildRagdoll(i, f.x * M, f.y * M, f.facing, true);
            if (m->powered[i]) {
                bool down = f.state == FState::KO || f.state == FState::Knockdown;
                SetLimp(i, down);
                if (!down) DrivePose(i, f, dt);
            }
            continue;
        }
        if (m->rag[i]) continue;
        bool crouch = Sim::IsCrouched(f);
        if (!m->proxyIn[i]) { bi.AddBody(m->proxy[i], EActivation::Activate); m->proxyIn[i] = true; }
        if (crouch != m->proxyCrouch[i]) { bi.SetShape(m->proxy[i], crouch ? m->crouchShape : m->standShape, false, EActivation::Activate); m->proxyCrouch[i] = crouch; }
        float cy = m->fy[i] + (crouch ? 0.58f : 0.86f);
        bi.MoveKinematic(m->proxy[i], RVec3(m->fx[i], cy, 0), Quat::sIdentity(), dt);
    }

    WaterForces(dt);
    m->sys.Update(dt, 2, m->temp.get(), m->jobs.get());

    StepBlood(dt);
    StepDecapitated(dt);   // the dismemberment test: heartbeat spurts, the veins pouring, reflex twitches
    StepEnvironment(dt);

    // open cuts keep bleeding: blood runs down the skin and drips onto the floor below
    for (int i = 0; i < 2; i++) {
        DamageModel& dm = damage[i];
        for (Wound& w : dm.wounds) w.age += dt;
        for (int r = 0; r < 4; r++) {
            if (dm.bleeding[r] <= 0) continue;
            dm.bloodCover[r] = std::min(1.0f, dm.bloodCover[r] + dm.bleeding[r] * dt * 0.015f);
            if (r == (int)HitRegion::Head) dm.bloodCover[(int)HitRegion::Body] = std::min(1.0f, dm.bloodCover[(int)HitRegion::Body] + dm.bleeding[r] * dt * 0.006f);
            dm.bleeding[r] = std::max(0.0f, dm.bleeding[r] - dt * 0.006f);   // clots over a minute or two
        }
        dm.mouthBlood = std::max(0.0f, dm.mouthBlood - dt * 0.004f);
        dm.internalBleed = std::max(0.0f, dm.internalBleed - dt * 0.001f);
        float rate = dm.bleeding[(int)HitRegion::Head] * 2.5f + dm.bleeding[(int)HitRegion::Body] * 1.0f + dm.mouthBlood * 1.5f;   // drips per second
        m->dripTimer[i] += rate * dt;
        while (m->dripTimer[i] >= 1) {
            m->dripTimer[i] -= 1;
            Vec3f from{ m->fx[i] + 0.12f * m->facing[i], m->fy[i] + (m->rag[i] ? 0.3f : 1.52f), m->U(-0.04f, 0.04f) };
            if (m->rag[i]) { BonePose pose[BoneCount]; RagdollPose(i, pose); from = pose[Head].pos; from.y -= 0.1f; }
            SpawnBlood(i, from, { 0, -1, 0 }, 1, 0.3f, 0.1f);
            droplets.back().radius = 0.0024f; bloodLost[i] += 0.058f;   // a drop falling from skin: about 0.06 ml (Tate's law)
            droplets.back().age = 1;   // a drip may land on its owner's own feet/body
        }
    }

    // stains age with the weather: they dry darker and matte; rain re-wets, dilutes and slowly washes
    // them (soaked-in blood lasts longest); falling snow settles over them
    for (Decal& d : decals) {
        if (d.coat) continue;   // prints of water, mud, sand and snow age in GroundContact
        if (weather.kind == 1) {
            d.wetness = std::max(d.wetness, 0.8f);
            float wash = dt / (d.onWall ? 500.0f : 200.0f * (1 + 3 * d.absorbed));
            d.diluted = std::min(1.0f, d.diluted + wash);
            d.opacity = std::max(0.25f, d.opacity - wash * 0.45f);
            if (!d.onWall && d.absorbed < 0.5f && d.kind != Decal::Footprint) d.radius = std::min(d.radius * (1 + wash * 0.12f), 0.5f);   // diluted blood runs wider
            continue;
        }
        if (weather.kind == 2 && !d.onWall) d.opacity = std::max(0.3f, d.opacity - dt / (d.surface == Surface::Snow ? 900.0f : 450.0f));
        if (d.wetness <= 0.2f) continue;
        float dry = d.onWall ? 150.0f : PhysicsOf(d.surface).drySeconds;
        d.wetness = std::max(0.2f, d.wetness - dt / dry * 0.8f);
    }
}

// ---------------------------------------------------------------------------------- water and weather
void FightFx::WaterForces(float dt) {
    buoyancyN = 0;
    if (water.spans.empty()) return;
    BodyInterface& bi = m->sys.GetBodyInterface();
    constexpr float Rho = 1000.0f, Cd = 1.1f, Pi = 3.14159265f;
    for (int p = 0; p < 2; p++) {
        if (!m->rag[p]) continue;
        for (int b = 0; b < BoneCount; b++) {
            Vec3f a, c; float r;
            PartCapsule(p, b, a, c, r);
            float cx = (a.x + c.x) * 0.5f, cz = (a.z + c.z) * 0.5f;
            float vsub = 0;
            BodyID id = m->rag[p]->GetBodyID(b);
            Vec3 v = bi.GetLinearVelocity(id);
            if (water.Over(cx)) {
                float lvl = water.Level(cx, cz);
                float bottom = std::min(a.y, c.y) - r, top = std::max(a.y, c.y) + r;
                float sub = std::clamp((lvl - bottom) / std::max(0.01f, top - bottom), 0.0f, 1.0f);
                float len = std::sqrt((a.x - c.x) * (a.x - c.x) + (a.y - c.y) * (a.y - c.y) + (a.z - c.z) * (a.z - c.z));
                const PartDims& d = m->dims[p][b];
                float vol = d.shape == 0 ? 8 * d.a * d.b * d.c : Pi * r * r * len + 4.18879f * r * r * r;
                vsub = vol * sub;
                if (sub > 0 && bi.GetMotionType(id) == EMotionType::Dynamic) {
                    // Archimedes: the weight of the displaced water; quadratic drag on the wetted part
                    float fb = Rho * 9.81f * vsub;
                    float area = 2 * r * (len + 2 * r);
                    Vec3 drag = -v * (0.5f * Rho * Cd * area * v.Length() * sub);
                    float maxF = kParts[b].mass * v.Length() / dt * 0.5f;   // never reverse the motion within one step
                    if (drag.Length() > maxF && drag.Length() > 0) drag = drag.Normalized() * maxF;
                    bi.AddForce(id, Vec3(0, fb, 0) + drag);
                    buoyancyN += fb;
                }
                if (sub > 0) water.Stir(cx, cz, r + 0.04f, v.GetX(), v.GetZ(), dt, sub);
                float prev = m->subVol[p][b];
                if (std::fabs(vsub - prev) > 1e-7f) water.Displace(cx, cz, r + len * 0.5f, vsub - prev);   // the surface rises as the body goes in
                if (prev <= 0 && vsub > 0 && v.GetY() < -0.8f) {   // smacks into the water
                    water.SplashUp(cx, cz, -v.GetY() * 0.8f, (int)(kParts[b].mass * 2), 0.003f, m->rng);
                    waterEntries++;
                }
                // open wounds under water bleed into it
                if (sub > 0.3f && damage[p].bleeding[(int)kParts[b].region] > 0)
                    water.AddBlood(cx, cz, damage[p].bleeding[(int)kParts[b].region] * 2e-7f * dt * 60);
            }
            m->subVol[p][b] = vsub;
        }
    }
}

void FightFx::StepEnvironment(float dt) {
    // living fighters wading: their feet push the water ahead of them and kick up spray when fast
    for (int i = 0; i < 2; i++) {
        if (Limp(i) || !water.Over(m->fx[i]) || m->fy[i] > 0.02f) continue;
        float v = m->fvx[i];
        if (std::fabs(v) < 0.15f) continue;
        for (float z : { 0.1f, -0.1f }) water.Stir(m->fx[i], z, 0.09f, v, 0, dt, 1.0f);
        if (std::fabs(v) > 1.2f && m->U(0, 1) < dt * 12) water.SplashUp(m->fx[i] + 0.1f * (v > 0 ? 1 : -1), m->U(-0.12f, 0.12f), std::fabs(v) * 0.7f, 3, 0.002f, m->rng);
    }
    water.Step(dt, m->rng);

    std::vector<WeatherSim::Body> bodies;
    for (int p = 0; p < 2; p++)
        for (int b = 0; b < BoneCount; b++) {
            Vec3f a, c; float r;
            if (!PartCapsule(p, b, a, c, r)) continue;
            bodies.push_back({ { a.x, a.y, a.z }, { c.x, c.y, c.z }, r, p });
        }
    weather.Step(dt, (m->fx[0] + m->fx[1]) * 0.5f, bodies, water, m->rng);
    GroundContact(dt);
    ground.Step(dt, weather);
    film.Step(dt, ground, weather.wind);
}

// ---------------------------------------------------------------------------------- blood physics
void FightFx::Settle(Droplet& d) {
    // blood that has stopped moving becomes a permanent stain
    d.alive = false;
    Decal dc;
    dc.seed = (uint32_t)m->rng();
    if (d.state == Droplet::Wall) {
        dc.onWall = true; dc.kind = Decal::Drip; dc.x = d.p.x; dc.y = d.p.y; dc.z = d.p.z;
        dc.radius = std::max(0.003f, d.radius * 2.2f); dc.stretch = 1.6f; dc.angle = -1.5708f;
        AddDecal(dc);
        return;
    }
    if (d.state != Droplet::Floor) return;
    dc.x = d.p.x; dc.z = d.p.z; dc.surface = Stage::SurfaceAt((int)(d.p.x / M));
    const SurfacePhysics& sp = PhysicsOf(dc.surface);
    if (sp.liquid) { water.AddBlood(d.p.x, d.p.z, d.Volume()); bloodInWater++; return; }
    float total = d.Volume() + d.absorbedVol;
    float soak = total > 0 ? d.absorbedVol / total : 0;
    if (sp.absorbRate > 0) soak = std::max(soak, std::min(1.0f, sp.absorbRate * 3));   // what's left soaks in after it stops
    // the wetted area stays (the contact line is pinned); soaked blood wicks sideways past it
    float film = std::max(d.spread, d.radius * 1.5f);
    dc.radius = film * (1 + (sp.wick - 1) * soak);
    dc.kind = dc.radius > 0.03f ? Decal::Pool : Decal::Splat;
    // shape: impact elongation (forensic rule: width / length = sin of the impact angle), wood grain wicking,
    // and smearing if it was still sliding
    dc.stretch = d.stretch; dc.angle = d.angle;
    if (sp.grain > 1 && soak > 0.05f) { float g = 1 + (sp.grain - 1) * soak; if (g > dc.stretch) { dc.stretch = g; dc.angle = 0; } }
    float slide = std::hypot(d.v.x, d.v.z);
    if (slide > 0.02f) { dc.stretch *= 1 + std::min(1.5f, slide * 4); dc.angle = std::atan2(d.v.z, d.v.x); }
    dc.opacity = (1 + (sp.stainOpacity - 1) * soak) * (1 - 0.55f * d.diluted);
    dc.absorbed = soak; dc.diluted = d.diluted;
    dc.wetness = 1 - 0.5f * soak;
    AddDecal(dc);
}

void FightFx::StepBlood(float dt) {
    BodyInterface& bi = m->sys.GetBodyInterface();
    const NarrowPhaseQuery& q = m->sys.GetNarrowPhaseQuery();
    std::vector<Droplet> born;

    // ragdoll part poses and velocities, read once per frame (each body read takes a lock)
    RVec3 rp[2][BoneCount]; Quat rq[2][BoneCount]; Vec3 rv[2][BoneCount];
    for (int i = 0; i < 2; i++) if (m->rag[i]) for (int b = 0; b < BoneCount; b++) {
        BodyID id = m->rag[i]->GetBodyID(b);
        bi.GetPositionAndRotation(id, rp[i][b], rq[i][b]);
        rv[i][b] = bi.GetLinearVelocity(id);
    }
    auto boneWorld = [&](int player, int bone, RVec3& pos, Quat& rot) {
        if (!m->rag[player]) return false;
        pos = rp[player][bone]; rot = rq[player][bone];
        return true;
    };

    for (Droplet& d : droplets) {
        if (!d.alive) continue;
        d.age += dt;
        switch (d.state) {
        case Droplet::Air: {
            float sp = std::sqrt(d.v.x * d.v.x + d.v.y * d.v.y + d.v.z * d.v.z);
            float drag = std::min(0.9f, (0.0006f / d.radius) * sp * dt);   // small drops slow quickly (terminal ~4 m/s at 1 mm)
            d.v.x -= d.v.x * drag; d.v.y -= d.v.y * drag; d.v.z -= d.v.z * drag;
            d.v.y -= 9.81f * dt;
            Vec3 step(d.v.x * dt, d.v.y * dt, d.v.z * dt);
            RRayCast ray{ RVec3(d.p.x, d.p.y, d.p.z), step };
            RayCastResult hit;
            struct Skip final : BodyFilter {
                uint64 own; bool skipOwn;
                bool ShouldCollideLocked(const Body& b) const override { uint64 t = b.GetUserData(); if (t / 100 != own) return true; return t % 100 != ProxyBone && !skipOwn; }
            } filter;
            filter.own = (uint64)d.owner + 1; filter.skipOwn = d.age < 0.12f;
            bool rayHit = q.CastRay(ray, hit, {}, {}, filter);
            uint64 tag = rayHit ? bi.GetUserData(hit.mBodyID) : 0;
            {   // the stream: the drop goes into the water, makes a ring, and the blood clouds out
                float ex = d.p.x + step.GetX(), ey = d.p.y + step.GetY(), ez = d.p.z + step.GetZ();
                if ((!rayHit || tag == TagFloor) && water.Over(ex) && ey <= water.Level(ex, ez)) {
                    water.AddBlood(ex, ez, d.Volume());
                    water.Drop(ex, ez, d.Volume() * BloodDensity, sp);
                    if (sp > 2.5f && d.radius > 0.0015f) water.SplashUp(ex, ez, sp * 0.3f, 2, d.radius * 0.5f, m->rng, true);
                    bloodInWater++; dropletLandings++;
                    if (bloodHits.size() < 512) bloodHits.push_back({ ex, ey, ez, d.Volume(), sp, Surface::Water, 0 });
                    d.alive = false;
                    break;
                }
            }
            if (!rayHit) {
                d.p.x += step.GetX(); d.p.y += step.GetY(); d.p.z += step.GetZ();
                if (d.p.y < -1 || d.age > 6) d.alive = false;
                break;
            }
            Vec3f at = F(Vec3(d.p.x, d.p.y, d.p.z) + step * hit.mFraction);
            dropletLandings++;
            // does it break up on impact (crown splash)? A higher Weber number (bigger, faster drop) splashes
            // first, and rough hard ground splashes at lower speed than smooth; soft ground never does
            Surface landSurf = tag == TagWall ? Surface::Stone : Stage::SurfaceAt((int)(at.x / M));
            const SurfacePhysics& lsp = PhysicsOf(landSurf);
            float vn = tag == TagFloor ? -d.v.y : tag == TagWall ? std::fabs(d.v.x) : sp;
            if (bloodHits.size() < 512) bloodHits.push_back({ at.x, at.y, at.z, d.Volume(), vn, landSurf, (uint8_t)(tag == TagFloor ? 0 : tag == TagWall ? 1 : 2) });   // heard by the game
            float threshold = (tag >= 100 ? 6.0f : lsp.splashSpeed) * std::sqrt(0.002f / std::max(0.0005f, 2 * d.radius));
            if (vn > threshold && d.radius > 0.0007f && tag != 0) {
                int n = 2 + (int)(m->rng() % 3);
                for (int k = 0; k < n; k++) {
                    Droplet s; s.owner = d.owner; s.p = at; s.p.y += 0.002f; s.age = 1;
                    s.radius = d.radius * 0.45f;
                    float a = m->U(0, 6.283f), up = m->U(0.15f, 0.35f) * sp;
                    s.v = { d.v.x * 0.25f + std::cos(a) * 0.3f * sp * 0.4f, tag == TagFloor ? up : d.v.y * 0.2f, std::sin(a) * 0.3f * sp * 0.4f };
                    if (tag == TagWall) s.v.x = -d.v.x * 0.15f;
                    born.push_back(s);
                }
                float lost = n * 0.091f;   // (0.45)^3 each
                d.radius *= std::cbrt(std::max(0.2f, 1 - lost));
                splashes++;
            }
            if (tag == TagFloor) {
                if (lsp.liquid) { water.AddBlood(at.x, at.z, d.Volume()); bloodInWater++; d.alive = false; break; }
                // impact angle sets the stain's elongation: length / width = 1 / sin(angle)
                float vt = std::hypot(d.v.x, d.v.z), vdown = std::max(0.01f, -d.v.y);
                float sinA = vdown / std::sqrt(vdown * vdown + vt * vt);
                d.stretch = std::min(5.0f, 1.0f / std::max(0.2f, sinA)); d.angle = std::atan2(d.v.z, d.v.x);
                // an iron grate lets most of it fall through; on gravel some runs down between the stones
                if (lsp.drain > 0) { d.radius *= std::cbrt(1 - lsp.drain); drained++; }
                // grass: blades hold some drops as beads that never reach the soil
                if (lsp.catchOnTop > 0 && m->U(0, 1) < lsp.catchOnTop) {
                    Decal b; b.kind = Decal::Beads; b.x = at.x; b.z = at.z; b.radius = std::max(0.008f, d.radius * 7);
                    b.opacity = 0.85f; b.seed = (uint32_t)m->rng(); b.surface = landSurf; b.wetness = 1;
                    AddDecal(b); caughtOnGrass++;
                    d.alive = false; break;
                }
                if (film.Inside(at.x, at.z)) {
                    // on the simulated floor the blood joins the liquid film (where it pools, flows into prints, soaks
                    // in, clots and dries); a lone drop also leaves its spatter stain, shaped by its impact angle
                    bool dry = film.BloodAt(at.x, at.z) < 3e-5f;   // a drop into an existing pool leaves no stain of its own
                    film.AddBlood(at.x, at.z, d.Volume(), sp, d.v.x, d.v.z);
                    if (d.Volume() < 2e-6f && d.radius > 0.0007f && dry) {   // mist leaves no visible stain of its own
                        Decal st; st.kind = Decal::Splat; st.x = at.x; st.z = at.z; st.surface = landSurf; st.seed = (uint32_t)m->rng();
                        float D = 2 * d.radius, we = 1060 * vn * vn * D / 0.056f;
                        st.radius = std::max(0.002f, D * std::max(1.0f, 0.5f * std::pow(std::max(we, 1.0f), 0.25f)) * 0.5f);
                        st.stretch = d.stretch; st.angle = d.angle; st.absorbed = std::min(1.0f, lsp.absorbRate * 3);
                        st.opacity = 1 + (lsp.stainOpacity - 1) * st.absorbed; st.wetness = 1;
                        AddDecal(st);
                    }
                    d.alive = false; break;
                }
                d.state = Droplet::Floor; d.p = at; d.p.y = 0;
                d.v = { d.v.x * 0.15f, 0, d.v.z * 0.15f };   // momentum along the ground smears it
                d.spread = d.radius * 1.3f; d.age = 0; d.absorbedVol = 0; d.diluted = 0;
            } else if (tag == TagWall) {
                d.state = Droplet::Wall; d.p = at; d.v = { 0, 0, 0 }; d.travelled = 0;
            } else if (tag >= 100) {
                int who = (int)(tag / 100) - 1, bone = (int)(tag % 100);
                if (who < 0 || who > 1) { d.alive = false; break; }
                d.state = Droplet::Body; d.bodyPlayer = who; d.travelled = 0; d.v = { 0, 0, 0 };
                if (bone == ProxyBone) { d.bone = -1; d.local = { (at.x - m->fx[who]) * m->facing[who], at.y - m->fy[who], at.z }; }
                else {
                    RVec3 bp; Quat br;
                    if (!boneWorld(who, bone, bp, br)) { d.alive = false; break; }
                    Vec3 l = br.Conjugated() * (Vec3((float)at.x, at.y, at.z) - Vec3(bp));
                    d.bone = bone; d.local = F(l);
                }
                bodyStains++;
            } else d.alive = false;   // under a pebble
            break;
        }
        case Droplet::Floor: {
            Surface surf = Stage::SurfaceAt((int)(d.p.x / M));
            const SurfacePhysics& fs = PhysicsOf(surf);
            if (fs.liquid || water.Over(d.p.x)) { water.AddBlood(d.p.x, d.p.z, d.Volume()); bloodInWater++; d.alive = false; break; }   // ran into the stream
            // spreads toward the material's equilibrium film (thin on wettable tile, beads up on metal), fast at
            // first; the contact line stays pinned, so the wetted area never shrinks as the film soaks in
            float aEq = std::sqrt(d.Volume() / (3.14159f * fs.filmMM * 0.001f));
            if (aEq > d.spread) d.spread += (aEq - d.spread) * std::min(1.0f, dt * 2.5f);
            float damp = std::exp(-dt * 10.0f);   // viscous friction against the ground
            d.v.x *= damp; d.v.z *= damp;
            d.p.x += d.v.x * dt; d.p.z += d.v.z * dt;
            if (fs.absorbRate > 0) {   // porous ground drinks it
                float v = d.Volume(), lost = v * (1 - std::exp(-fs.absorbRate * dt));
                d.absorbedVol += lost; d.radius = std::cbrt((v - lost) / 4.18879f);
            }
            if (weather.kind == 1) {   // rain falling into the film dilutes it and it spreads further
                float v = d.Volume(), add = v * 0.04f * dt;
                d.radius = std::cbrt((v + add) / 4.18879f); d.diluted = std::min(0.9f, d.diluted + 0.04f * dt);
            }
            bool soakedIn = fs.absorbRate > 0 && d.Volume() < 0.12f * (d.Volume() + d.absorbedVol);
            if ((d.age > 2.5f && std::hypot(d.v.x, d.v.z) < 0.003f) || soakedIn || d.age > 20) Settle(d);
            break;
        }
        case Droplet::Wall: {
            // runs down the wall; a bigger drop runs further, leaving a trail behind it
            float speed = std::min(0.06f, 0.015f + d.radius * 12.0f);
            d.p.y -= speed * dt; d.travelled += speed * dt;
            if (std::fmod(d.travelled, 0.012f) < speed * dt) {
                Decal t; t.onWall = true; t.kind = Decal::Drip; t.x = d.p.x; t.y = d.p.y; t.z = d.p.z;
                t.radius = d.radius * 0.8f; t.opacity = 0.8f; t.seed = (uint32_t)m->rng();
                decals.push_back(t);
                d.radius *= 0.985f;   // leaves some of itself behind
            }
            if (d.p.y <= 0.01f || d.radius < 0.0005f || d.travelled > 0.05f + d.radius * 60) Settle(d);
            break;
        }
        case Droplet::Body: {
            int who = d.bodyPlayer;
            Vec3f world;
            if (d.bone < 0) {
                if (m->rag[who]) { d.state = Droplet::Air; d.v = { 0, 0, 0 }; break; }   // the fighter went down: it falls off
                d.local.y -= 0.03f * dt;   // trickles down the skin
                world = { m->fx[who] + d.local.x * m->facing[who], m->fy[who] + d.local.y, d.local.z };
            } else {
                RVec3 bp; Quat br;
                if (!boneWorld(who, d.bone, bp, br)) { d.alive = false; break; }
                Vec3 w = Vec3(bp) + br * Vec3(d.local.x, d.local.y, d.local.z);
                w.SetY(w.GetY() - 0.03f * dt);   // runs downhill over the body
                Vec3 l = br.Conjugated() * (w - Vec3(bp));
                d.local = F(l); world = F(w);
            }
            d.travelled += 0.03f * dt;
            HitRegion r = world.y - m->fy[who] > 1.5f ? HitRegion::Head : world.y - m->fy[who] > 0.9f ? HitRegion::Body : HitRegion::Legs;
            damage[who].bloodCover[(int)r] = std::min(1.0f, damage[who].bloodCover[(int)r] + d.Volume() * 30.0f * dt);
            float runLength = 0.04f + d.radius * 40.0f;
            if (d.travelled > runLength || world.y < 0.05f) {   // gathers at the lowest point and drips off
                d.state = Droplet::Air; d.p = world; d.v = { 0, 0, 0 }; d.age = 1; d.radius *= 0.85f; drips++;
            }
            break;
        }
        }
    }

    // films that touch merge into one pool (volume adds up, it spreads further)
    std::vector<Droplet*> films;
    for (Droplet& d : droplets) if (d.alive && d.state == Droplet::Floor) films.push_back(&d);
    std::sort(films.begin(), films.end(), [](Droplet* a, Droplet* b) { return a->p.x < b->p.x; });
    for (size_t i = 0; i < films.size(); i++) {
        Droplet* a = films[i];
        if (!a->alive) continue;
        for (size_t j = i + 1; j < films.size() && films[j]->p.x - a->p.x < 0.25f; j++) {
            Droplet* b = films[j];
            if (!b->alive) continue;
            float dx = b->p.x - a->p.x, dz = b->p.z - a->p.z;
            if (dx * dx + dz * dz > (a->spread + b->spread) * (a->spread + b->spread) * 0.5f) continue;
            float va = a->Volume(), vb = b->Volume(), v = va + vb;
            a->p.x = (a->p.x * va + b->p.x * vb) / v; a->p.z = (a->p.z * va + b->p.z * vb) / v;
            a->v.x = (a->v.x * va + b->v.x * vb) / v; a->v.z = (a->v.z * va + b->v.z * vb) / v;
            a->radius = std::cbrt(v / 4.18879f);
            a->spread = std::max(a->spread, b->spread);
            a->age = std::min(a->age, b->age);
            b->alive = false;
        }
    }

    // feet and bodies moving through wet blood push it around, and splash it when fast
    for (Droplet* f : films) {
        if (!f->alive) continue;
        for (int i = 0; i < 2; i++) {
            if (m->rag[i]) {
                for (int b = 0; b < BoneCount; b++) {
                    RVec3 bp; Quat br; boneWorld(i, b, bp, br);
                    if (bp.GetY() > 0.18f) continue;
                    float dx = f->p.x - (float)bp.GetX(), dz = f->p.z - (float)bp.GetZ();
                    if (dx * dx + dz * dz > 0.15f * 0.15f) continue;
                    Vec3 bv = rv[i][b];
                    damage[i].bloodCover[(int)kParts[b].region] = std::min(1.0f, damage[i].bloodCover[(int)kParts[b].region] + 0.02f);   // lying in it
                    if (bv.Length() < 0.2f) continue;
                    f->v.x += bv.GetX() * 0.5f; f->v.z += bv.GetZ() * 0.5f; pushed++;
                    if (bv.Length() > 1.0f && f->radius > 0.0015f) {
                        Droplet s; s.owner = f->owner; s.p = { f->p.x, 0.01f, f->p.z }; s.age = 1; s.radius = f->radius * 0.4f;
                        s.v = { bv.GetX() * 0.6f + m->U(-0.3f, 0.3f), std::fabs(bv.GetY()) * 0.5f + m->U(0.5f, 1.2f), bv.GetZ() * 0.6f + m->U(-0.3f, 0.3f) };
                        born.push_back(s); f->radius *= 0.96f; splashes++;
                    }
                }
            } else if (std::fabs(m->fvx[i]) > 0.3f) {
                float dx = f->p.x - m->fx[i];
                if (std::fabs(dx) > 0.14f || std::fabs(f->p.z) > 0.2f || m->fy[i] > 0.02f) continue;
                f->v.x += m->fvx[i] * 0.4f; pushed++;
                if (std::fabs(m->fvx[i]) > 1.5f && f->radius > 0.0015f) {
                    Droplet s; s.owner = f->owner; s.p = { f->p.x, 0.01f, f->p.z }; s.age = 1; s.radius = f->radius * 0.4f;
                    s.v = { m->fvx[i] * 0.5f + m->U(-0.2f, 0.2f), m->U(0.6f, 1.3f), m->U(-0.3f, 0.3f) };
                    born.push_back(s); f->radius *= 0.96f; splashes++;
                }
            }
        }
    }

    for (auto& b : born) { droplets.push_back(b); dropletsSpawned++; }
    droplets.erase(std::remove_if(droplets.begin(), droplets.end(), [](const Droplet& d) { return !d.alive; }), droplets.end());
}

void FightFx::NewRound() {
    if (!m) return;
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (Droplet& d : droplets) if (d.alive && (d.state == Droplet::Floor || d.state == Droplet::Wall)) Settle(d);   // blood on the ground stays
    for (auto& r : m->rag) if (r) { r->RemoveFromPhysicsSystem(); r = nullptr; }
    for (auto& d : m->debris) { bi.RemoveBody(d.id); bi.DestroyBody(d.id); }
    m->debris.clear();
    droplets.clear();
    m->bloodyFeet[0] = m->bloodyFeet[1] = 0;
    // a new body, whole again: no cut neck, no bleeding out, no twitching; motion capture starts over
    for (int i = 0; i < 2; i++) {
        m->decap[i] = m->headLanded[i] = m->bodyLanded[i] = false;
        m->decapT[i] = m->beatT[i] = m->oozeT[i] = m->headOoze[i] = 0; m->arrestT[i] = -1; m->pulseT[i] = -1;
        m->seg[i] = -1; m->curSet[i] = 0; m->mocapW[i] = 0; m->lastClip[i] = -1;
        bloodLost[i] = 0;
    }
    goreEvents.clear();
    splashEvents.clear();
}

void FightFx::Reset() {
    NewRound();
    decals.clear(); m->decalCells.clear();
    damage[0].Reset(); damage[1].Reset();
    fresh.clear();
    dropletsSpawned = dropletLandings = bodyStains = splashes = drips = pushed = 0;
    bloodInWater = drained = caughtOnGrass = waterEntries = 0;
    water.Clear();   // the stream carries the blood away; weather (wet ground, snow cover) is left as it is
    ground.Clear();  // footprints and body marks raked over
    film.Clear();    // and the blood on it mopped up
    splashEvents.clear();
    for (auto& f : feet) for (auto& c : f) c = {};
    for (auto& s : m->subVol) for (float& v : s) v = 0;
    BodyInterface& bi = m->sys.GetBodyInterface();
    for (int i = 0; i < 2; i++)   // stand the braziers back up
        if (!m->brazier[i].IsInvalid()) {
            bi.SetPositionAndRotation(m->brazier[i], RVec3(i ? BrazierX : -BrazierX, 0.0005f, BrazierZ), Quat::sIdentity(), EActivation::DontActivate);
            bi.SetLinearAndAngularVelocity(m->brazier[i], Vec3::sZero(), Vec3::sZero());
        }
}

} // namespace ic
