// Iron Court - the physical environment around the fight: what each floor material does with
// bodies, blood and rain, the shallow stream (a real shallow-water wave simulation that carries
// blood away downstream), and rain and snow as falling particles that hit the ground, the water
// and the fighters.
//
// Pure C++ with no physics engine; FightFx couples it to the Jolt bodies (buoyancy, drag, waves
// from bodies moving through the water). Like FightFx it is presentation only: it never feeds
// back into the deterministic Sim, so rollback netcode is unaffected.
#pragma once
#include "Sim.h"
#include <cstdint>
#include <random>
#include <vector>

namespace ic {

struct SurfacePhysics {
    // contact (Jolt floor): Coulomb friction and restitution against skin and cloth
    float friction, restitution;
    // blood
    bool liquid;          // blood dissolves into it (water)
    float absorbRate;     // 1/s: share of a blood film that soaks in each second (porosity x permeability)
    float drain;          // share that runs away at once (through an iron grate, down between stones)
    float filmMM;         // equilibrium film thickness: thin = wets and spreads wide, thick = beads up
    float wick;           // a soaked stain grows past the film by capillary wicking (snow, sand)
    float splashSpeed;    // impact speed (m/s) at which a 2 mm drop throws satellite droplets
    float irregular;      // stain edge raggedness 0..1 (pores, cracks, blades of grass)
    float grain;          // wood: wicks further along the grain (along x)
    float drySeconds;
    float stainOpacity;   // how visible a fully soaked-in stain is
    float catchOnTop;     // grass: share of drops held on the blades instead of reaching the soil
    // rain
    float porosity;       // drinks rain: darkens, and dries slowly
    float puddles;        // collects standing water in its hollows
    float hardness;       // 0 soft (snow, sand, mud) .. 1 hard: rain and blood splash on hard ground
};
const SurfacePhysics& PhysicsOf(Surface s);

// a small free-flying drop of water or blood thrown up by a splash
struct Spray { float x, y, z, vx, vy, vz, r, life; bool blood; };

// Closest distance between segments p0-p1 and q0-q1; returns the parameter along p in *s.
float SegmentDistance(const float p0[3], const float p1[3], const float q0[3], const float q1[3], float* s = nullptr);

// The shallow stream. Linearised shallow-water equations on a staggered grid:
//   d(eta)/dt = -H (du/dx + dw/dz),   du/dt = -g d(eta)/dx - k u
// so waves run at the real speed sqrt(g H) (0.77 m/s at 6 cm deep). Blood in the water is a dye
// carried by the wave currents and the stream's flow, spreading by turbulent diffusion, and slowly
// settling onto the bed as it clots.
class WaterSim {
public:
    static constexpr float Depth = 0.06f;           // fighters stand on the stream bed, ankle deep
    static constexpr float Cell = 0.03f;
    static constexpr float Z0 = -1.5f, Z1 = 3.3f;    // simulated band around the fight line (world z)
    static constexpr float Current = 0.22f;          // the stream flows toward the camera (-z), m/s
    static constexpr float Gravity = 9.81f;

    void Build(const std::vector<ZoneSpan>& zones);
    void Clear();                                    // calm water, no blood
    bool Over(float x) const;                        // is the floor at x under water
    bool Simulated(float x, float z) const;
    float Level(float x, float z) const;             // height of the water surface (m)
    void Step(float dt, std::mt19937& rng);

    // physical inputs
    void Displace(float x, float z, float radius, float volume);    // m^3 entering (+) or leaving (-) the water
    void Stir(float x, float z, float radius, float vx, float vz, float dt, float strength);   // a body moving through
    void Drop(float x, float z, float mass, float speed);           // a falling drop: crater and ring wave
    void AddBlood(float x, float z, float volume);                  // m^3
    void SplashUp(float x, float z, float speed, int count, float dropR, std::mt19937& rng, bool blood = false);

    float TotalBlood() const;    // suspended + settled, m^3
    float TotalVolume() const;   // integral of eta (m^3); waves conserve it
    float MaxWave() const;
    float BloodAt(float x, float z) const;

    std::vector<Spray> spray;
    int nx = 0, nz = 0; float x0 = 0;
    std::vector<float> eta, dye, bed;     // per cell: surface offset (m), suspended blood (m^3/m^2), settled blood (m^3/m^2)
    std::vector<uint8_t> wet;             // the cell is water (not dry bank)
    std::vector<ZoneSpan> spans;
    int drops = 0, splashes = 0;

private:
    std::vector<float> u, w, tmp;         // face velocities (m/s): u at x faces ((nx+1) x nz), w at z faces (nx x (nz+1))
    int I(int i, int k) const { return k * nx + i; }
    float Sample(const std::vector<float>& f, float x, float z) const;
};

// Rain and snow as physical particles. Raindrops fall near their terminal speed (6.5 m/s for a
// 2 mm drop) with the wind, and hit the fighters, the ground and the water: hard ground throws
// small splashes, soft ground drinks them, the stream gets ring ripples. The ground gets wet over
// time, which the renderer shows as darker material and standing water in the hollows. Snow
// drifts down on turbulent wind (1 m/s), settles and slowly covers the floor.
class WeatherSim {
public:
    struct Particle { float x, y, z, vx, vy, vz, r, life, phase; uint8_t lying; };
    struct Body { float a[3], b[3], r; int who; };    // a capsule that catches precipitation

    int kind = 0;                 // 0 clear, 1 rain, 2 snow (what is falling now)
    float wetness = 0;            // 0 dry .. 1 soaked ground
    float snowCover = 0;          // 0 .. ~0.7 of the floor under settled snow
    float wind = 0.9f, gust = 0;  // m/s along +x
    float soaked[2] = {}, snowOn[2] = {};   // per fighter
    std::vector<Particle> drops;
    std::vector<Spray> splash;
    int hitGround = 0, hitBodies = 0, hitWater = 0;

    // the weather system: the sky moves through clear spells, fair-weather cumulus, overcast, rain or snow,
    // thunderstorms and fog, each easing into the next over a minute or two
    enum Sky { SkyClear, SkyFair, SkyOvercast, SkyPrecip, SkyStorm, SkyFog, SkyCount };
    int mode = -1;                // -1: changes by itself; otherwise held at a Sky state
    int forcedKind = 0;           // a background sound that is itself rain or snow keeps it falling
    int state = SkyFair;
    int appliedMode = -1;         // the held state already eased into
    float cold = 0;               // 0 warm .. 1 freezing (the cliff top): precipitation falls as snow
    float cloudCover = 0.3f, cloudDark = 0.1f, precip = 0, fog = 0;   // the eased values everything reads
    float stateTimer = 90;
    float lightningFlash = 0;     // seconds left of the current flash
    int strikes = 0;              // strike counter: a new value means thunder is on its way
    float strikeDistance = 2000;  // metres to the last strike (thunder arrives distance / 343 s later)
    static const char* SkyName(int s);
    void Climate(float dt, std::mt19937& rng);
    void CopySky(const WeatherSim& o) {   // carry the weather over (menu backdrop -> match)
        state = o.state; stateTimer = o.stateTimer; cloudCover = o.cloudCover; cloudDark = o.cloudDark; precip = o.precip; fog = o.fog;
        wetness = o.wetness; snowCover = o.snowCover; wind = o.wind; kind = o.kind;
    }

    void Step(float dt, float centreX, const std::vector<Body>& bodies, WaterSim& water, std::mt19937& rng);
    void Clear() { drops.clear(); splash.clear(); }

private:
    float clock = 0;
    float spawnAcc = 0;
};

// How a floor material gives under a load (Bekker-style sinkage, simplified to the depth reached under a
// standing person's foot, ~50 kPa), what happens to the displaced material, and what it does afterwards.
struct GroundResponse {
    float sink;      // m of sinkage at 50 kPa (0 = rigid)
    float exponent;  // depth grows as (pressure / 50 kPa)^exponent
    float rim;       // share of the displaced volume pushed up around the print (0 = compacted, like snow)
    float repose;    // steepest slope it holds (tan of the angle of repose; dry sand slumps)
    float seep;      // m/s of ground water rising into a print (mud, wet sand)
    float drain;     // m/s standing water soaks away
    float flatten;   // grass: blades flattened instead of a hole, springing back over minutes
};
const GroundResponse& GroundOf(Surface s);

// The deformable ground in front of the camera: a 2 cm height field over the fight area. Feet press prints
// with the shape of a bare sole, landings and falls press harder, bodies lying or sliding leave their shape
// and furrows; sand slumps to its angle of repose, mud fills with water, rain fills every print, fresh snow
// builds up into a real layer that feet press through and new snow slowly covers, grass springs back.
class GroundSim {
public:
    static constexpr float Cell = 0.02f;
    static constexpr float X0 = -11.0f, X1 = 11.0f, Z0 = -3.0f, Z1 = 5.0f;
    void Build(const std::vector<ZoneSpan>& zones);
    void Clear();
    // a bare foot: yaw = direction the toes point (radians, world x-z), load in newtons, impact >= 1
    void StampFoot(float x, float z, float yaw, bool left, float load, float impact, int shoe = 0);   // shoe: 0 bare, 1 shoe, 2 boot, 3 high heel
    // a body part resting on or sliding over the ground (capsule ends on the floor plane)
    void StampCapsule(float ax, float az, float bx, float bz, float r, float load);
    void Step(float dt, const WeatherSim& w);
    float DepthAt(float x, float z) const;          // ground height offset (m, negative = pressed in)
    float SnowAt(float x, float z) const;
    float WaterAt(float x, float z) const;          // water standing in a print (m)
    Surface SurfaceOfCell(int i) const { return (Surface)mat[i]; }

    int nx = 0, nz = 0;
    std::vector<float> h, snow, water, flat;        // per cell
    std::vector<uint8_t> mat;
    mutable int dirtyX0 = 1 << 30, dirtyX1 = -1, dirtyZ0 = 1 << 30, dirtyZ1 = -1;   // rows/columns changed since the renderer's last upload
    int prints = 0, bodyMarks = 0;
    void ClearDirty() const { dirtyX0 = dirtyZ0 = 1 << 30; dirtyX1 = dirtyZ1 = -1; }

private:
    friend class LiquidFilm;
    float slumpTimer = 0;
    bool snowLying = false;
    void Press(int i, float target, float& displaced);
    void Dirty(int x0, int z0, int x1, int z1);
};

// Liquids on the floor: blood and rain water as one thin film on the ground's 2 cm grid, flowing as lubrication
// theory says a thin viscous film does: the flux per unit width is q = (rho g h^3 / 3 mu) * slope of the free surface,
// so it runs downhill and into footprints and hollows, fast when thick, barely at all when thin.
//  - A puddle stops spreading when it is as thin as surface tension lets it be: h = 2 l_c sin(theta / 2), with the
//    capillary length l_c = sqrt(sigma / rho g) (2.3 mm for blood) and the contact angle of the floor (wetting
//    stone ~35 deg -> 1.4 mm, polished tile ~50 deg -> 2.0 mm, oily wood ~60 deg, rusty iron ~75 deg -> 2.8 mm).
//  - The contact line is pinned: once wetted, an edge doesn't pull back (a film thins to ~1/4 of that, no further).
//  - Real blood: density 1060 kg/m3, surface tension 0.056 N/m, viscosity ~5 mPa s (whole blood, haematocrit 45%,
//    cooling on the floor) rising steeply as it clots after ~4 minutes; water 1000, 0.072, 1 mPa s. Mixed with rain
//    it is thinner and runs further (viscosity mixed logarithmically).
//  - Porous ground drinks it at its infiltration rate (water at the ground's drainage rate, blood at 30% of it: the
//    red cells clog the pores and stay at the surface as a stain); the iron grate lets it fall through.
//  - Thin films dry: water evaporates (~0.1 mm per hour in still air, faster in wind); blood is 80% water and
//    leaves a dark crust of solids.
//  - A drop landing spreads over its impact disc (diameter ~ D (We)^(1/4) / 2, stretched by 1/sin of its angle).
class LiquidFilm {
public:
    void Build(const GroundSim& g);
    void Clear();
    // a volume of blood (m^3) arriving at (x, z): a drop of diameter d at speed v (m/s), moving along (vx, vz)
    void AddBlood(float x, float z, float volume, float speed = 0, float vx = 0, float vz = 0);
    void Step(float dt, GroundSim& g, float wind);
    float BloodAt(float x, float z) const;     // film thickness of blood (m)
    float LiquidAt(float x, float z, const GroundSim& g) const;   // blood + water (m)
    // a foot or body part pressing into the film: picks up what clings to it, pushes the rest out of the way;
    // returns the blood volume picked up (m^3) and sets *splash when it was deep enough to splash
    float Press(float x, float z, float radius, GroundSim& g, bool* splash = nullptr);
    bool Inside(float x, float z) const;

    int nx = 0, nz = 0;
    std::vector<float> blood, stain, age, crust;   // per cell: film (m), soaked-in blood (m), blood age (s), dried solids (m)
    mutable int dirtyX0 = 1 << 30, dirtyX1 = -1, dirtyZ0 = 1 << 30, dirtyZ1 = -1;
    void ClearDirty() const { dirtyX0 = dirtyZ0 = 1 << 30; dirtyX1 = dirtyZ1 = -1; }
    // totals for tests and the report (m^3, m^2)
    double bloodVolume = 0, soakedVolume = 0, wetArea = 0;
    float maxBlood = 0;
    static float EquilibriumBlood(Surface s);   // the thickness a blood puddle stops spreading at (m)

private:
    std::vector<float> dB, dW;   // flux accumulators
    std::vector<float> relief;   // the floor's fine unevenness (m), felt only by the liquid
    std::vector<float> ux, uz;   // depth-averaged velocity on each cell's +x and +z face (m/s)
    const std::vector<float>* gw = nullptr;   // the ground's standing water (set by Step)
    float slowTimer = 0;
    int bx0 = 1 << 30, bx1 = -1, bz0 = 1 << 30, bz1 = -1;   // where there is blood
    void Touch(int i, int k) { bx0 = std::min(bx0, i); bx1 = std::max(bx1, i); bz0 = std::min(bz0, k); bz1 = std::max(bz1, k); dirtyX0 = std::min(dirtyX0, i); dirtyX1 = std::max(dirtyX1, i); dirtyZ0 = std::min(dirtyZ0, k); dirtyZ1 = std::max(dirtyZ1, k); }
};

} // namespace ic
