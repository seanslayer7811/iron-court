// Iron Court - physical effects layer, driven by the simulation's events.
//
// The fight itself (movement, frame data, hitboxes) stays in the deterministic integer Sim so it
// feels tight and works with rollback netcode. Everything that should *look* and *move* physically
// is simulated here with Jolt Physics (MIT, cross-platform deterministic build):
//   - full-body ragdolls on knockout (12 rigid bodies, anatomical joint limits, real masses)
//   - debris kicked up by body falls (gravel, stones, snow clumps, sand, wood splinters)
//   - blood droplets: ballistic with air drag, ray-cast against the floor, walls, and ragdolls
//   - persistent blood decals (pools, splats, drips, bloody footprints) that dry over time and stay
//     for the whole match, or until training is reset
//   - a damage model per fighter: bruises that darken, swelling, cuts that open and bleed, and
//     blood that runs down the skin
//
// Rollback note: feed this only with events from *confirmed* frames (or rewind it together with
// the Sim), so a re-simulation never spawns blood twice.
#pragma once
#include "Sim.h"
#include "Anatomy.h"
#include "Environment.h"
#include "Motion.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace ic {

struct Vec3f { float x = 0, y = 0, z = 0; };

struct Decal {
    enum Kind : uint8_t { Splat, Pool, Drip, Footprint, Smear, Beads };   // Beads: drops held on blades of grass
    Kind kind = Splat;
    bool onWall = false;     // false: floor (x, z); true: back/side wall (x, y)
    float x = 0, y = 0, z = 0;
    float radius = 0.02f;    // metres
    float angle = 0;         // radians, for elongated splats
    float stretch = 1;       // >1 = elongated along angle (droplet landed at a slant)
    float wetness = 1;       // 1 fresh and glossy -> 0.2 dried and dark
    float opacity = 1;
    uint32_t seed = 0;       // shape variation for the decal shader
    Surface surface = Surface::Stone;
    float absorbed = 0;      // share of the blood that soaked into the material (matte, wicked edge)
    float diluted = 0;       // rain mixed into it (pinker, thinner)
    uint8_t coat = 0;        // what a footprint is made of: 0 blood, 1 water, 2 mud, 3 sand, 4 snow
};

// One parcel of blood. It flies (ballistic, air drag), then lives on whatever it hit:
//  Floor - a spreading film (Tanner spreading toward ~1.5 mm thickness); touching films merge into
//          pools; porous ground soaks it up; moving feet and bodies push and splash it
//  Wall  - runs down the wall, leaving a trail
//  Body  - clings to the skin of the fighter or ragdoll part it hit, trickles down, drips off
struct Droplet {
    enum State : uint8_t { Air, Floor, Wall, Body };
    State state = Air;
    Vec3f p, v;
    float radius = 0.001f;     // equivalent sphere radius (volume = 4/3 pi r^3)
    float spread = 0;          // Floor: current film radius
    int owner = 0;             // whose blood
    int bodyPlayer = -1, bone = -1;   // Body: attached to this fighter / ragdoll part (-1 = living body)
    Vec3f local;               // Body: position in the part's frame
    float travelled = 0;       // Body/Wall: distance run so far
    float stretch = 1, angle = 0;   // Floor: stain elongation from the impact angle (length/width = 1/sin a)
    float absorbedVol = 0;     // Floor: volume that has soaked into the ground (m^3)
    float diluted = 0;         // Floor: share of rain water in the film
    float age = 0;
    bool alive = true;
    float Volume() const { return 4.18879f * radius * radius * radius; }
};

struct Wound {
    enum Type : uint8_t { Bruise, Cut, Swelling, Abrasion };
    Type type = Bruise;
    HitRegion region = HitRegion::Body;
    float lx = 0, ly = 0;    // position on the body in metres, fighter-local (x forward, y up from feet)
    float size = 0.03f;
    float severity = 0;      // 0..1
    float age = 0;           // seconds (bruises darken from red to purple over time)
};

struct DamageModel {
    float bruise[4] = {}, swelling[4] = {}, bleeding[4] = {}, bloodCover[4] = {};   // per HitRegion, 0..1
    float damageTaken[4] = {};
    float mouthBlood = 0;      // broken nose/jaw, punctured lung: blood from the mouth and nose
    float internalBleed = 0;   // liver/spleen/kidney laceration (pale skin, slows down over the match)
    float concussion = 0;
    float mud[4] = {}, sand[4] = {}, snow[4] = {};   // per HitRegion: ground picked up by the skin (rain and water wash it off)
    std::vector<PartState> anatomy;          // per Anatomy part
    std::vector<Injury> injuries;            // everything that happened this match
    std::vector<Wound> wounds;
    void Reset() { *this = DamageModel{}; }
};

struct BonePose { Vec3f pos; float rot[4] = { 0, 0, 0, 1 }; };   // quaternion x y z w

class FightFx {
public:
    enum Bone { Pelvis, Abdomen, Chest, Head, UpperArmL, ForearmL, UpperArmR, ForearmR, ThighL, ShinL, ThighR, ShinR, BoneCount };

    FightFx();
    ~FightFx();
    bool Init(const std::string& anatomyTxt = "assets/anatomy/anatomy.txt");
    void OnEvent(const SimEvent& e, const MatchState& s);
    void Step(const MatchState& s, float dt);   // call at 60 Hz after the Sim step; Jolt runs two collision sub-steps per frame
    void NewRound();             // removes ragdolls and debris; decals and damage stay
    void Reset();                // new match or training reset: everything is cleaned up

    bool RagdollActive(int player) const;   // a physical body exists (always, with active ragdolls)
    bool Limp(int player) const;            // knocked out / knocked down: muscles off
    // shape of a body part for drawing: 0 box (half extents a b c), 1 capsule along y (half height a, radius b), 2 sphere (radius a)
    struct PartDims { int shape = 1; float a = 0.1f, b = 0.05f, c = 0; };
    PartDims PartShape(int player, int bone) const;
    bool activeRagdolls = true;             // living fighters are motor-driven ragdolls (false: simple capsules)
    void RagdollPose(int player, BonePose out[BoneCount]) const;

    DamageModel damage[2];
    std::vector<Decal> decals;
    std::vector<Droplet> droplets;
    struct Debris { Vec3f pos; float rot[4]; float size; Surface surface; };
    std::vector<Debris> DebrisPoses() const;

    // the environment: the stream, rain and snow, and two iron braziers that are physical bodies
    WaterSim water;
    WeatherSim weather;
    GroundSim ground;        // footprints, body marks, snow layer and puddles on the floor
    LiquidFilm film;         // blood and rain water flowing on the floor as a thin film
    // a foot coming down in liquid on the floor (for its sound): depth (m), the share of it that is blood, splashed
    struct SplashEvent { float x, z, depth, bloodShare; bool splash, landing; };
    int BloodyFeet(int player) const;   // steps left before a fighter's soles are clean of blood (0 = clean)
    std::vector<SplashEvent> splashEvents;
    std::vector<SplashEvent> TakeSplashEvents() { auto e = std::move(splashEvents); splashEvents.clear(); return e; }
    // how much blood each fighter has lost (ml), against what they have: about 70 ml/kg for a man, 65 for a woman
    float bloodLost[2] = {};
    float bloodVolumeMl[2] = { 4900, 3900 };   // Kaito 70 kg, Vex 60 kg
    // what each fighter's feet carry from one floor to the next (0 none, 1 water, 2 mud, 3 sand, 4 snow)
    struct FootCoat { int type = 0; float amount = 0; } feet[2][2];
    // what each fighter wears (Sfx::Footwear: 0 barefoot, 1 sneakers, 2 shoes, 3 boots, 4 heels, 5 slippers): the print it leaves
    int footwear[2] = {};
    // motion capture (CMU library): standing in a guard without blocking, each fighter plays real recorded fighting-stance
    // idles (weight shifting, bouncing, breathing), blended in and out of the game's own poses
    const MotionLibrary* motion = nullptr;
    std::vector<MotionLibrary::Segment> idleMoves[2];
    // more recorded motion: footwork forward and back with the guard up, crouching, and a warm-up (shadow boxing,
    // loosening up) before each round and for the winner after a knockout (warmup[p] set by the game)
    std::vector<MotionLibrary::Segment> walkFwd[2], walkBack[2], crouchIdle[2], warmUp[2];
    bool warmup[2] = {};
    // motion browser: this fighter acts out a whole clip (root motion included), -1 = off
    int playClip[2] = { -1, -1 };
    float playTime[2] = {};
    static int ShoeOf(int wear) { return wear == 0 ? 0 : wear == 3 ? 2 : wear == 4 ? 3 : 1; }
    // dismemberment test: an uppercut takes the head off (the neck joint is cut, arterial bleeding from both ends)
    bool dismember = false;
    // how much blood comes out, against real life: 1 realistic, 3 heavy, 7 extreme (Mortal Kombat). The body's own
    // clock (how long the heart pumps, when it stops) stays physiological; only the volume thrown out is scaled.
    float goreScale = 7;
    bool Decapitated(int player) const;
    struct GoreEvent { int kind; int player; float x, y, z; float strength = 1; };   // kind 0 neck cut, 1 arterial spurt (strength = pressure), 2 head lands, 3 body lands
    std::vector<GoreEvent> goreEvents;
    std::vector<GoreEvent> TakeGoreEvents() { auto g = std::move(goreEvents); goreEvents.clear(); return g; }
    bool FootWorld(int player, int side, float& x, float& z, float& yaw) const;   // side 0 left, 1 right
    void SetWeather(int kind) { weather.forcedKind = kind; weather.kind = kind; }   // a rain or snow background keeps it falling
    bool BrazierPose(int i, BonePose& out) const;   // i = 0 left, 1 right; position is the foot of the stand
    // capsule of a body part (world space), for ray tracing and weather: shape 0 box, 1 capsule, 2 sphere -> capsule
    bool PartCapsule(int player, int bone, Vec3f& a, Vec3f& b, float& r) const;
    // where a body part sits in the rest pose (fighter space: x forward, y up, z left) and which way the
    // fighter faced when its body was built (-1 = mirrored). The skinned models are bound to this pose.
    bool PartBind(int player, int bone, Vec3f& centre, int& face) const;

    // stats for tests and the debug overlay
    int dropletsSpawned = 0, dropletLandings = 0, bodyStains = 0, splashes = 0, drips = 0, pushed = 0;
    int bloodInWater = 0, drained = 0, caughtOnGrass = 0, waterEntries = 0;
    float buoyancyN = 0;   // total buoyant force on the fighters last step
    Anatomy anatomy;
    // injuries since the last call (for crunch sounds and spoken training feedback)
    std::vector<std::pair<int, Injury>> TakeNewInjuries();
    // blood drops landing since the game last took them (for their sound): where 0 floor, 1 wall, 2 skin
    struct BloodHit { float x, y, z, volume, speed; Surface surface; uint8_t where; };
    std::vector<BloodHit> bloodHits;
    std::vector<BloodHit> TakeBloodHits() { auto h = std::move(bloodHits); bloodHits.clear(); return h; }

private:
    struct Impl;
    std::unique_ptr<Impl> m;
    void SpawnBlood(int victim, Vec3f at, Vec3f dir, int count, float speed, float spread);
    void SpawnBloodVolume(int victim, Vec3f at, Vec3f dir, float volume, float speed, float spread, float rMin, float rMax);
    void AddDecal(const Decal& d);
    void HitDamage(int victim, const SimEvent& e, const MatchState& s);
    void SpawnRagdoll(int victim, const MatchState& s, Vec3f push, HitRegion region);
    void Decapitate(int victim, const MatchState& s);
    void StepDecapitated(float dt);
    // the two cut ends of the neck in world space, each with the direction its blood jets out
    bool NeckStumps(int player, Vec3f& bodyEnd, Vec3f& bodyDir, Vec3f& headEnd, Vec3f& headDir) const;
    void SpawnDebris(float x, Surface surf, int count);
    void BuildRagdoll(int player, float x, float y, int facing, bool powered);
    void SetLimp(int player, bool limp);
    void DrivePose(int player, const Fighter& f, float dt);
    void StepBlood(float dt);
    void StepEnvironment(float dt);
    bool InnerIsPlusV(int p, float x, float z, float yaw) const;
    void StepCoat(int p, int side, float x, float z, float yaw, Surface s);
    void GroundContact(float dt);
    void WaterForces(float dt);
    void RebuildFloor();
    void Settle(Droplet& d);
    std::vector<std::pair<int, Injury>> fresh;
};

} // namespace ic
