// Iron Court - physical environment. See Environment.h.
#include "Environment.h"
#include <algorithm>
#include <cmath>

namespace ic {

namespace {
    constexpr float Pi = 3.14159265f;
    constexpr float RhoWater = 1000.0f;
    float U(std::mt19937& r, float a, float b) { return std::uniform_real_distribution<float>(a, b)(r); }
}

// --------------------------------------------------------------------------------- materials
// Friction/restitution: cloth and skin on each material. Blood behaviour follows forensic
// bloodstain studies: smooth non-porous surfaces (glazed tile, metal) give round stains with a
// thin, wide film and few spines; rough hard surfaces (stone, gravel) splash at lower speeds and
// give ragged edges with satellites; porous ground (sand, dirt, snow) drinks the blood and the
// stain wicks wider than the drop; blood in snow melts in and spreads pink at the edges.
const SurfacePhysics& PhysicsOf(Surface s) {
    //                                fric  rest  liquid absorb drain film wick splash irreg grain  dry  opac  catch poros puddle hard
    static const SurfacePhysics grass  { 0.45f, 0.05f, false, 0.12f, 0.00f, 1.4f, 1.00f, 99.f, 0.85f, 1.0f,  90, 0.60f, 0.35f, 0.5f, 0.1f, 0.15f };
    static const SurfacePhysics dirt   { 0.60f, 0.05f, false, 0.15f, 0.00f, 1.5f, 1.15f, 5.0f, 0.45f, 1.0f,  80, 0.75f, 0.00f, 0.8f, 0.5f, 0.35f };
    static const SurfacePhysics gravel { 0.55f, 0.10f, false, 0.30f, 0.25f, 1.5f, 1.00f, 1.8f, 0.80f, 1.0f, 100, 0.70f, 0.00f, 0.6f, 0.2f, 0.80f };
    static const SurfacePhysics water  { 0.35f, 0.00f, true,  0.00f, 0.00f, 1.0f, 1.00f, 99.f, 0.00f, 1.0f,   1, 0.00f, 0.00f, 0.0f, 0.0f, 0.00f };
    static const SurfacePhysics stone  { 0.65f, 0.25f, false, 0.015f,0.00f, 1.2f, 1.00f, 2.2f, 0.35f, 1.0f, 180, 0.95f, 0.00f, 0.35f,0.6f, 1.00f };
    static const SurfacePhysics metal  { 0.45f, 0.30f, false, 0.00f, 0.55f, 2.2f, 1.00f, 6.5f, 0.15f, 1.0f, 300, 1.00f, 0.00f, 0.0f, 0.2f, 1.00f };
    static const SurfacePhysics wood   { 0.55f, 0.20f, false, 0.05f, 0.00f, 1.4f, 1.10f, 3.6f, 0.30f, 2.2f, 150, 0.90f, 0.00f, 0.5f, 0.3f, 0.70f };
    static const SurfacePhysics sand   { 0.70f, 0.00f, false, 0.45f, 0.00f, 1.5f, 1.30f, 99.f, 0.30f, 1.0f,  60, 0.80f, 0.00f, 1.0f, 0.0f, 0.10f };
    static const SurfacePhysics snow   { 0.20f, 0.00f, false, 0.60f, 0.00f, 1.5f, 2.00f, 99.f, 0.50f, 1.0f, 900, 0.90f, 0.00f, 0.0f, 0.0f, 0.05f };
    static const SurfacePhysics mud    { 0.40f, 0.00f, false, 0.30f, 0.00f, 1.6f, 1.00f, 6.0f, 0.60f, 1.0f,  60, 0.35f, 0.00f, 0.0f, 0.8f, 0.05f };
    static const SurfacePhysics tile   { 0.40f, 0.30f, false, 0.00f, 0.00f, 0.8f, 1.00f, 7.0f, 0.05f, 1.0f, 240, 1.00f, 0.00f, 0.0f, 1.0f, 1.00f };
    switch (s) {
    case Surface::Grass: return grass;   case Surface::Dirt: return dirt;   case Surface::Gravel: return gravel;
    case Surface::Water: return water;   case Surface::Metal: return metal; case Surface::Wood: return wood;
    case Surface::Sand: return sand;     case Surface::Snow: return snow;   case Surface::Mud: return mud;
    case Surface::Tile: return tile;     default: return stone;
    }
}

float SegmentDistance(const float p0[3], const float p1[3], const float q0[3], const float q1[3], float* sOut) {
    float d1[3], d2[3], r[3];
    for (int k = 0; k < 3; k++) { d1[k] = p1[k] - p0[k]; d2[k] = q1[k] - q0[k]; r[k] = p0[k] - q0[k]; }
    auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
    float s = 0, t = 0;
    if (a <= 1e-12f && e <= 1e-12f) { s = t = 0; }
    else if (a <= 1e-12f) { s = 0; t = std::clamp(f / e, 0.0f, 1.0f); }
    else {
        float c = dot(d1, r);
        if (e <= 1e-12f) { t = 0; s = std::clamp(-c / a, 0.0f, 1.0f); }
        else {
            float b = dot(d1, d2), denom = a * e - b * b;
            s = denom > 1e-12f ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0) { t = 0; s = std::clamp(-c / a, 0.0f, 1.0f); }
            else if (t > 1) { t = 1; s = std::clamp((b - c) / a, 0.0f, 1.0f); }
        }
    }
    if (sOut) *sOut = s;
    float dx = r[0] + d1[0] * s - d2[0] * t, dy = r[1] + d1[1] * s - d2[1] * t, dz = r[2] + d1[2] * s - d2[2] * t;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// --------------------------------------------------------------------------------- water
void WaterSim::Build(const std::vector<ZoneSpan>& zones) {
    spans.clear();
    for (const ZoneSpan& z : zones) if (z.s == Surface::Water) spans.push_back(z);
    spray.clear();
    if (spans.empty()) { nx = nz = 0; eta.clear(); dye.clear(); bed.clear(); wet.clear(); u.clear(); w.clear(); return; }
    float lo = spans.front().x0, hi = spans.back().x1;
    lo = std::max(lo, -7.3f); hi = std::min(hi, 7.3f);   // inside the side walls
    x0 = lo;
    nx = std::max(2, (int)std::ceil((hi - lo) / Cell));
    nz = (int)std::ceil((Z1 - Z0) / Cell);
    eta.assign((size_t)nx * nz, 0); dye.assign(eta.size(), 0); bed.assign(eta.size(), 0); tmp.assign(eta.size(), 0);
    wet.assign(eta.size(), 0);
    for (int k = 0; k < nz; k++) for (int i = 0; i < nx; i++) wet[I(i, k)] = Over(x0 + (i + 0.5f) * Cell);
    u.assign((size_t)(nx + 1) * nz, 0); w.assign((size_t)nx * (nz + 1), 0);
}

void WaterSim::Clear() {
    std::fill(eta.begin(), eta.end(), 0.0f); std::fill(dye.begin(), dye.end(), 0.0f); std::fill(bed.begin(), bed.end(), 0.0f);
    std::fill(u.begin(), u.end(), 0.0f); std::fill(w.begin(), w.end(), 0.0f);
    spray.clear();
}

bool WaterSim::Over(float x) const {
    for (const ZoneSpan& z : spans) if (x >= z.x0 && x < z.x1) return true;
    return false;
}

bool WaterSim::Simulated(float x, float z) const {
    if (!nx) return false;
    int i = (int)std::floor((x - x0) / Cell), k = (int)std::floor((z - Z0) / Cell);
    return i >= 0 && i < nx && k >= 0 && k < nz && wet[I(i, k)];
}

float WaterSim::Sample(const std::vector<float>& f, float x, float z) const {
    float fx = (x - x0) / Cell - 0.5f, fz = (z - Z0) / Cell - 0.5f;
    int i = (int)std::floor(fx), k = (int)std::floor(fz);
    float tx = fx - i, tz = fz - k;
    auto at = [&](int a, int b) { if (a < 0 || a >= nx || b < 0 || b >= nz) return 0.0f; return f[I(a, b)]; };
    return (at(i, k) * (1 - tx) + at(i + 1, k) * tx) * (1 - tz) + (at(i, k + 1) * (1 - tx) + at(i + 1, k + 1) * tx) * tz;
}

float WaterSim::Level(float x, float z) const {
    if (!Over(x)) return 0;
    return Depth + (Simulated(x, z) ? Sample(eta, x, z) : 0.0f);
}

float WaterSim::BloodAt(float x, float z) const { return nx ? Sample(dye, x, z) : 0.0f; }

void WaterSim::Displace(float x, float z, float radius, float volume) {
    if (!Simulated(x, z) || volume == 0) return;
    // the displaced volume raises the surface around the body's footprint (the water is pushed out from
    // under it, so it is spread a little wider than the body); gravity turns it into waves
    radius = std::max(radius, 0.1f) + 0.15f;
    int r = (int)std::ceil(radius / Cell) + 1, ci = (int)((x - x0) / Cell), ck = (int)((z - Z0) / Cell);
    float wsum = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int k = std::max(0, ck - r); k <= std::min(nz - 1, ck + r); k++)
            for (int i = std::max(0, ci - r); i <= std::min(nx - 1, ci + r); i++) {
                if (!wet[I(i, k)]) continue;
                float dx = x0 + (i + 0.5f) * Cell - x, dz = Z0 + (k + 0.5f) * Cell - z;
                float g = std::exp(-(dx * dx + dz * dz) / (radius * radius));
                if (pass == 0) wsum += g;
                else if (wsum > 0) eta[I(i, k)] += volume * g / (wsum * Cell * Cell);
            }
}

void WaterSim::Stir(float x, float z, float radius, float vx, float vz, float dt, float strength) {
    if (!Simulated(x, z)) return;
    // the body drags the water near it toward its own velocity (a wake and a bow wave)
    int r = (int)std::ceil(radius / Cell) + 1, ci = (int)((x - x0) / Cell), ck = (int)((z - Z0) / Cell);
    float k1 = std::min(1.0f, dt * 6.0f * strength);
    for (int k = std::max(0, ck - r); k <= std::min(nz - 1, ck + r); k++)
        for (int i = std::max(1, ci - r); i <= std::min(nx - 1, ci + r); i++) {
            float dx = x0 + i * Cell - x, dz = Z0 + (k + 0.5f) * Cell - z;
            if (dx * dx + dz * dz > radius * radius) continue;
            float& f = u[(size_t)k * (nx + 1) + i]; f += (vx - f) * k1;
        }
    for (int k = std::max(1, ck - r); k <= std::min(nz - 1, ck + r); k++)
        for (int i = std::max(0, ci - r); i <= std::min(nx - 1, ci + r); i++) {
            float dx = x0 + (i + 0.5f) * Cell - x, dz = Z0 + k * Cell - z;
            if (dx * dx + dz * dz > radius * radius) continue;
            float& f = w[(size_t)k * nx + i]; f += (vz - f) * k1;
        }
}

void WaterSim::Drop(float x, float z, float mass, float speed) {
    drops++;
    if (!Simulated(x, z)) return;
    // the drop's momentum opens a crater and throws up a ring: a zero-volume dip-and-ring pulse.
    // Its capillary ripples are far smaller than a grid cell, so their energy is put in at grid scale.
    float amp = std::clamp(mass * speed / (RhoWater * Cell * Cell) * 0.6f, 0.0004f, 0.02f);
    float radius = std::clamp(0.02f + std::cbrt(mass) * 0.4f, 0.03f, 0.25f);
    int r = (int)std::ceil(3 * radius / Cell) + 1, ci = (int)((x - x0) / Cell), ck = (int)((z - Z0) / Cell);
    float sumWide = 0, sumNarrow = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int k = std::max(0, ck - r); k <= std::min(nz - 1, ck + r); k++)
            for (int i = std::max(0, ci - r); i <= std::min(nx - 1, ci + r); i++) {
                if (!wet[I(i, k)]) continue;
                float dx = x0 + (i + 0.5f) * Cell - x, dz = Z0 + (k + 0.5f) * Cell - z;
                float q = (dx * dx + dz * dz) / (radius * radius);
                float wide = std::exp(-q / 4), narrow = std::exp(-q);
                if (pass == 0) { sumWide += wide; sumNarrow += narrow; }
                else if (sumWide > 0) eta[I(i, k)] += amp * (wide * sumNarrow / sumWide - narrow);   // crater ringed by a crest, zero net volume
            }
}

void WaterSim::AddBlood(float x, float z, float volume) {
    if (!Simulated(x, z)) return;
    int i = std::clamp((int)((x - x0) / Cell), 0, nx - 1), k = std::clamp((int)((z - Z0) / Cell), 0, nz - 1);
    dye[I(i, k)] += volume / (Cell * Cell);
}

void WaterSim::SplashUp(float x, float z, float speed, int count, float dropR, std::mt19937& rng, bool blood) {
    if (count <= 0) return;
    splashes++;
    float lvl = Level(x, z);
    bool pink = blood || BloodAt(x, z) > 4e-6f;
    for (int n = 0; n < count && spray.size() < 1500; n++) {
        float a = U(rng, 0, 2 * Pi), out = U(rng, 0.25f, 0.7f) * speed, up = U(rng, 0.5f, 1.3f) * speed;
        spray.push_back({ x + std::cos(a) * 0.03f, lvl + 0.005f, z + std::sin(a) * 0.03f, std::cos(a) * out, up, std::sin(a) * out,
                          dropR * U(rng, 0.5f, 1.5f), 0, pink });
    }
}

void WaterSim::Step(float dt, std::mt19937& rng) {
    // spray: ballistic with air drag; drops falling back into the stream make their own ripples
    for (Spray& s : spray) {
        s.life += dt;
        float sp = std::sqrt(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);
        float drag = std::min(0.9f, 0.0006f / std::max(s.r, 0.0002f) * sp * dt);
        s.vx -= s.vx * drag; s.vy -= s.vy * drag; s.vz -= s.vz * drag;
        s.vy -= Gravity * dt;
        s.x += s.vx * dt; s.y += s.vy * dt; s.z += s.vz * dt;
        float lvl = Level(s.x, s.z);
        if (s.y <= lvl) {
            if (lvl > 0) Drop(s.x, s.z, 1000 * 4.19f * s.r * s.r * s.r, sp);
            s.life = 99;
        }
    }
    spray.erase(std::remove_if(spray.begin(), spray.end(), [](const Spray& s) { return s.life > 4; }), spray.end());
    if (!nx) return;

    const float H = Depth, g = Gravity, friction = 0.9f;   // bed friction (1/s) for 6 cm over stones
    const int sub = 2; const float h = dt / sub;
    const int sponge = 10;                                    // open stream ends absorb waves
    for (int s = 0; s < sub; s++) {
        for (int k = 0; k < nz; k++)
            for (int i = 1; i < nx; i++) {
                float& f = u[(size_t)k * (nx + 1) + i];
                if (!wet[I(i - 1, k)] || !wet[I(i, k)]) { f = 0; continue; }
                f = (f - g * h * (eta[I(i, k)] - eta[I(i - 1, k)]) / Cell) * (1 - friction * h);
            }
        for (int k = 1; k < nz; k++)
            for (int i = 0; i < nx; i++) {
                float& f = w[(size_t)k * nx + i];
                if (!wet[I(i, k - 1)] || !wet[I(i, k)]) { f = 0; continue; }
                f = (f - g * h * (eta[I(i, k)] - eta[I(i, k - 1)]) / Cell) * (1 - friction * h);
            }
        for (int k = 0; k < nz; k++)
            for (int i = 0; i < nx; i++) {
                if (!wet[I(i, k)]) { eta[I(i, k)] = 0; continue; }
                float div = (u[(size_t)k * (nx + 1) + i + 1] - u[(size_t)k * (nx + 1) + i]) + (w[(size_t)(k + 1) * nx + i] - w[(size_t)k * nx + i]);
                eta[I(i, k)] -= H * h * div / Cell;
                // the linear model only holds for waves smaller than the depth: steeper ones break
                eta[I(i, k)] = std::clamp(eta[I(i, k)], -0.8f * H, 0.8f * H);
                int edge = std::min(k, nz - 1 - k);
                if (edge < sponge) eta[I(i, k)] *= 1 - h * 6.0f * (1 - edge / (float)sponge);
            }
    }

    // blood: semi-Lagrangian advection by the wave currents plus the stream, then diffusion
    const float D = 0.004f;   // turbulent diffusivity of a small stream (m^2/s)
    for (int k = 0; k < nz; k++)
        for (int i = 0; i < nx; i++) {
            if (!wet[I(i, k)]) { tmp[I(i, k)] = 0; continue; }
            float uc = 0.5f * (u[(size_t)k * (nx + 1) + i] + u[(size_t)k * (nx + 1) + i + 1]);
            float wc = 0.5f * (w[(size_t)k * nx + i] + w[(size_t)(k + 1) * nx + i]) - Current;
            float x = x0 + (i + 0.5f) * Cell - uc * dt, z = Z0 + (k + 0.5f) * Cell - wc * dt;
            tmp[I(i, k)] = Sample(dye, x, z);   // upstream of the band the water is clean
        }
    float a = D * dt / (Cell * Cell);
    for (int k = 0; k < nz; k++)
        for (int i = 0; i < nx; i++) {
            if (!wet[I(i, k)]) { dye[I(i, k)] = 0; continue; }
            float c = tmp[I(i, k)];
            auto at = [&](int ii, int kk) { return (ii < 0 || ii >= nx || kk < 0 || kk >= nz || !wet[I(ii, kk)]) ? c : tmp[I(ii, kk)]; };
            float lap = at(i - 1, k) + at(i + 1, k) + at(i, k - 1) + at(i, k + 1) - 4 * c;
            float v = std::max(0.0f, c + a * lap);
            float settle = v * 0.012f * dt;   // blood is denser than water and clots: a little settles on the stones
            dye[I(i, k)] = v - settle;
            bed[I(i, k)] = (bed[I(i, k)] + settle) * (1 - 0.0015f * dt);   // and is slowly washed off again
        }
    (void)rng;
}

float WaterSim::TotalBlood() const {
    double s = 0; for (size_t i = 0; i < dye.size(); i++) s += dye[i] + bed[i];
    return (float)(s * Cell * Cell);
}
float WaterSim::TotalVolume() const { double s = 0; for (float e : eta) s += e; return (float)(s * Cell * Cell); }
float WaterSim::MaxWave() const { float m = 0; for (float e : eta) m = std::max(m, std::fabs(e)); return m; }

// --------------------------------------------------------------------------------- weather
const char* WeatherSim::SkyName(int s) {
    static const char* n[] = { "clear", "fair weather clouds", "overcast", "rain or snow", "thunderstorm", "fog" };
    return n[std::clamp(s, 0, (int)SkyCount - 1)];
}

void WeatherSim::Climate(float dt, std::mt19937& rng) {
    // a held sky, a forced background (storm or snow sounds), or the sky changing by itself
    if (forcedKind == 1) state = SkyStorm;
    else if (forcedKind == 2) state = SkyPrecip;
    else if (mode >= 0) state = mode;
    else if ((stateTimer -= dt) <= 0) {
        static const int next[SkyCount][3] = { { SkyFair, SkyFair, SkyFair }, { SkyClear, SkyOvercast, SkyOvercast }, { SkyFair, SkyPrecip, SkyFog },
                                               { SkyOvercast, SkyStorm, SkyOvercast }, { SkyPrecip, SkyPrecip, SkyPrecip }, { SkyOvercast, SkyFair, SkyFair } };
        state = next[state][rng() % 3];
        stateTimer = U(rng, 70, 160);
    }
    //                                   clear  fair  overcast precip storm  fog
    static const float cover[SkyCount] = { 0.04f, 0.27f, 0.88f, 0.95f, 1.0f, 0.6f };
    static const float dark[SkyCount]  = { 0.0f,  0.1f,  0.45f, 0.6f,  0.85f, 0.3f };
    static const float pre[SkyCount]   = { 0.0f,  0.0f,  0.0f,  0.6f,  1.0f, 0.0f };
    static const float fg[SkyCount]    = { 0.0f,  0.0f,  0.15f, 0.3f,  0.35f, 1.0f };
    float k = std::min(1.0f, dt / 35.0f);
    if (mode >= 0 && mode != appliedMode) k = 1;   // a sky picked in the menu is there at once
    appliedMode = mode;
    cloudCover += (cover[state] - cloudCover) * k;
    cloudDark += (dark[state] - cloudDark) * k;
    precip += (pre[state] * (cloudCover > 0.8f ? 1.0f : 0.0f) - precip) * (k >= 1 ? 1.0f : std::min(1.0f, dt / 20.0f));
    fog += (fg[state] - fog) * k;
    if (forcedKind) {   // a storm or snowfall background: it is already coming down hard when the round starts
        precip = 1.0f; cloudCover = std::max(cloudCover, 0.92f); cloudDark = std::max(cloudDark, forcedKind == 1 ? 0.7f : 0.45f);
    }
    kind = forcedKind ? forcedKind : precip > 0.05f ? (cold > 0.5f ? 2 : 1) : 0;
    // lightning in a mature thunderstorm: the flash now, the thunder when the sound has travelled
    lightningFlash = std::max(0.0f, lightningFlash - dt);
    if (state == SkyStorm && cloudDark > 0.7f && U(rng, 0, 1) < dt / 14.0f) {
        lightningFlash = 0.22f; strikes++; strikeDistance = U(rng, 500, 7000);
    }
}

void WeatherSim::Step(float dt, float cx, const std::vector<Body>& bodies, WaterSim& water, std::mt19937& rng) {
    clock += dt;
    Climate(dt, rng);
    float windBase = 0.5f + 2.5f * cloudDark + 1.5f * (state == SkyStorm ? 1.0f : 0.0f);   // fronts and storms bring wind
    wind += (windBase - wind) * std::min(1.0f, dt / 20.0f);
    gust = (0.5f * std::sin(clock * 0.37f) + 0.3f * std::sin(clock * 1.13f + 2.0f)) * (0.6f + cloudDark);
    // the ground: rain soaks it over about a minute, then it dries slowly; snow builds up a cover
    if (kind == 1) wetness += (1 - wetness) * std::min(1.0f, dt / 45.0f * precip);
    else wetness -= wetness * std::min(1.0f, dt / 600.0f);
    if (kind == 2) snowCover += (0.7f - snowCover) * std::min(1.0f, dt / 150.0f * precip);
    else snowCover -= snowCover * std::min(1.0f, dt / 900.0f);
    for (int p = 0; p < 2; p++) {
        if (kind != 1) soaked[p] = std::max(0.0f, soaked[p] - dt / 900.0f);
        snowOn[p] = std::max(0.0f, snowOn[p] - dt / 30.0f);   // body heat melts it
    }

    // spawn over the visible stage
    if (kind) {
        spawnAcc += dt * (kind == 1 ? 1700.0f : 300.0f) * std::max(0.15f, precip);
        while (spawnAcc >= 1) {
            spawnAcc -= 1;
            Particle q{};
            q.x = cx + U(rng, -8.5f, 8.5f); q.y = U(rng, 5.0f, 7.0f); q.z = U(rng, -2.6f, 6.8f);
            if (kind == 1) { q.r = U(rng, 0.0007f, 0.0016f); q.vx = wind * (1 + gust) * 0.8f; q.vy = -(4.0f + q.r * 1800); q.vz = 0; }   // terminal speed rises with size
            else { q.r = U(rng, 0.002f, 0.005f); q.vx = wind; q.vy = -1.0f; q.vz = 0; }
            q.phase = U(rng, 0, 6.283f);
            drops.push_back(q);
        }
    }

    // fighters' bounding spheres, so most particles skip the capsule tests
    float bc[2][3] = {}, br[2] = {}; int bn[2] = {};
    for (const Body& b : bodies) for (int k = 0; k < 3; k++) { bc[b.who][k] += (b.a[k] + b.b[k]) * 0.5f; }
    for (const Body& b : bodies) bn[b.who]++;
    for (int p = 0; p < 2; p++) if (bn[p]) for (int k = 0; k < 3; k++) bc[p][k] /= bn[p];
    for (const Body& b : bodies) {
        for (const float* e : { b.a, b.b }) {
            float d = std::sqrt((e[0] - bc[b.who][0]) * (e[0] - bc[b.who][0]) + (e[1] - bc[b.who][1]) * (e[1] - bc[b.who][1]) + (e[2] - bc[b.who][2]) * (e[2] - bc[b.who][2]));
            br[b.who] = std::max(br[b.who], d + b.r);
        }
    }

    for (Particle& q : drops) {
        if (q.lying) { q.life += dt; continue; }
        if (kind == 2 || q.r > 0.0019f) {   // snowflakes ride the turbulent wind
            float tx = wind * (1 + gust) + 0.45f * std::sin(clock * 0.9f + q.phase) , tz = 0.3f * std::cos(clock * 0.7f + q.phase * 1.3f);
            q.vx += (tx - q.vx) * std::min(1.0f, dt * 2.5f); q.vz += (tz - q.vz) * std::min(1.0f, dt * 2.5f);
            q.vy += (-1.0f - q.vy) * std::min(1.0f, dt * 2.5f);
        } else q.vx += (wind * (1 + gust) * 0.8f - q.vx) * std::min(1.0f, dt * 1.5f);
        float p0[3] = { q.x, q.y, q.z }, p1[3] = { q.x + q.vx * dt, q.y + q.vy * dt, q.z + q.vz * dt };
        bool hit = false;
        // fighters
        for (int f = 0; f < 2 && !hit; f++) {
            if (!bn[f]) continue;
            float mx = (p0[0] + p1[0]) * 0.5f - bc[f][0], my = (p0[1] + p1[1]) * 0.5f - bc[f][1], mz = (p0[2] + p1[2]) * 0.5f - bc[f][2];
            if (mx * mx + my * my + mz * mz > (br[f] + 0.2f) * (br[f] + 0.2f)) continue;
            for (const Body& b : bodies) {
                if (b.who != f) continue;
                float s;
                if (SegmentDistance(p0, p1, b.a, b.b, &s) < b.r) {
                    hit = true; hitBodies++;
                    if (kind == 1) {
                        soaked[f] = std::min(1.0f, soaked[f] + 0.0009f);
                        if (std::uniform_real_distribution<float>(0, 1)(rng) < 0.3f)   // a fine spray off the shoulders and head
                            splash.push_back({ q.x + q.vx * dt * s, q.y + q.vy * dt * s, q.z, U(rng, -0.6f, 0.6f), U(rng, 0.3f, 1.0f), U(rng, -0.6f, 0.6f), 0.0005f, 0, false });
                    } else snowOn[f] = std::min(1.0f, snowOn[f] + 0.002f);
                    break;
                }
            }
        }
        if (hit) { q.life = 99; continue; }
        // ground or water
        float lvl = water.Over(p1[0]) ? water.Level(p1[0], p1[2]) : 0.0f;
        if (p1[1] <= lvl) {
            q.y = lvl; q.x = p1[0]; q.z = p1[2];
            float mass = 1000 * 4.19f * q.r * q.r * q.r;
            float speed = std::sqrt(q.vx * q.vx + q.vy * q.vy);
            if (lvl > 0) { hitWater++; if (kind == 1) water.Drop(q.x, q.z, mass, speed); q.life = 99; continue; }
            hitGround++;
            if (kind == 2) { q.lying = 1; q.life = 0; q.vx = q.vy = q.vz = 0; continue; }   // settles, melts into the cover
            const SurfacePhysics& sp = PhysicsOf(Stage::SurfaceAt((int)(q.x * 1000)));
            // a raindrop on hard, wet ground breaks into a crown of droplets; soft ground drinks it
            float chance = sp.hardness * (0.25f + 0.6f * wetness);
            if (std::uniform_real_distribution<float>(0, 1)(rng) < chance && splash.size() < 1200) {
                int n = 1 + (int)(rng() % 3);
                for (int k = 0; k < n; k++) {
                    float a = U(rng, 0, 6.283f), out = U(rng, 0.4f, 1.0f);
                    splash.push_back({ q.x, 0.004f, q.z, std::cos(a) * out + q.vx * 0.2f, U(rng, 0.6f, 1.6f), std::sin(a) * out, q.r * 0.35f, 0, false });
                }
            }
            q.life = 99;
            continue;
        }
        q.x = p1[0]; q.y = p1[1]; q.z = p1[2];
        if (q.y < -1 || q.x < cx - 12 || q.x > cx + 12) q.life = 99;
    }
    drops.erase(std::remove_if(drops.begin(), drops.end(), [](const Particle& q) { return q.lying ? q.life > 7 : q.life > 50; }), drops.end());

    for (Spray& s : splash) {
        s.life += dt;
        s.vy -= WaterSim::Gravity * dt;
        s.x += s.vx * dt; s.y += s.vy * dt; s.z += s.vz * dt;
        if (s.y <= 0) s.life = 99;
    }
    splash.erase(std::remove_if(splash.begin(), splash.end(), [](const Spray& s) { return s.life > 2; }), splash.end());
}

// --------------------------------------------------------------------------------- deformable ground
const GroundResponse& GroundOf(Surface s) {
    //                                  sink    exp   rim   repose seep     drain    flatten
    static const GroundResponse rigid  { 0,      0.5f, 0,    9,     0,       0.00002f, 0 };
    static const GroundResponse grass  { 0.004f, 0.5f, 0,    1.0f,  0,       0.000005f, 1 };   // drain = infiltration rate, m/s
    static const GroundResponse dirt   { 0.008f, 0.6f, 0.35f, 0.9f, 0,       0.000002f, 0 };   // compacted path ~7 mm/h
    static const GroundResponse gravel { 0.012f, 0.5f, 0.6f, 0.75f, 0,       0.0005f, 0 };
    static const GroundResponse sand   { 0.018f, 0.7f, 0.45f, 0.62f, 0,       0.00005f, 0 };   // dry sand slumps at ~32 degrees
    static const GroundResponse snow   { 0.07f,  0.5f, 0.05f, 1.2f, 0,       0.00002f, 0 };   // packs down rather than pushing aside
    static const GroundResponse mud    { 0.035f, 0.8f, 0.8f, 0.4f,  0.0006f, 0.0000001f, 0 };  // squeezes up round the foot, prints fill with water
    switch (s) {
    case Surface::Grass: return grass; case Surface::Dirt: return dirt; case Surface::Gravel: return gravel;
    case Surface::Sand: return sand;   case Surface::Snow: return snow; case Surface::Mud: return mud;
    default: return rigid;
    }
}

namespace {
    // a bare sole, left or right: heel, the outer edge of the arch, the ball, five toes (u toward the toes, v across)
    // shoe: 0 bare foot, 1 sneaker / shoe / slipper outsole, 2 boot (wider, deeper heel), 3 high heel (ball pad and heel tip)
    float SoleMask(float u, float v, bool left, int shoe = 0) {
        if (!left) v = -v;                       // the big toe is on the inside of each foot
        auto blob = [](float du, float dv, float ru, float rv) { float e = du * du / (ru * ru) + dv * dv / (rv * rv); return std::clamp((1.0f - e) * 3.5f, 0.0f, 1.0f); };
        if (shoe == 1 || shoe == 2) {            // a moulded outsole: heel, waist and forefoot in one smooth outline, no toes
            float w = shoe == 2 ? 1.12f : 1.0f;
            float m = blob(u + 0.085f, v + 0.002f, 0.05f, 0.036f * w);
            m = std::max(m, blob(u + 0.01f, v + 0.012f, 0.07f, 0.03f * w));
            m = std::max(m, blob(u - 0.06f, v - 0.004f, 0.06f, 0.047f * w));
            return m;
        }
        if (shoe == 3) return std::max(blob(u - 0.05f, v - 0.004f, 0.05f, 0.042f), blob(u + 0.11f, v, 0.009f, 0.009f));   // ball pad + heel tip

        float m = blob(u + 0.085f, v + 0.002f, 0.036f, 0.031f);                       // heel
        m = std::max(m, blob(u + 0.015f, v + 0.026f, 0.06f, 0.014f) * 0.85f);           // outer edge of the arch
        m = std::max(m, blob(u - 0.045f, v - 0.004f, 0.03f, 0.044f));                   // ball of the foot
        const float tu[5] = { 0.098f, 0.093f, 0.087f, 0.080f, 0.071f }, tv[5] = { 0.03f, 0.011f, -0.006f, -0.021f, -0.034f }, tr[5] = { 0.016f, 0.011f, 0.010f, 0.009f, 0.008f };
        for (int i = 0; i < 5; i++) m = std::max(m, blob(u - tu[i], v - tv[i], tr[i] * 1.1f, tr[i]));
        return m;
    }
}

void GroundSim::Build(const std::vector<ZoneSpan>& zones) {
    nx = (int)std::round((X1 - X0) / Cell); nz = (int)std::round((Z1 - Z0) / Cell);
    size_t n = (size_t)nx * nz;
    h.assign(n, 0); snow.assign(n, 0); water.assign(n, 0); flat.assign(n, 0); mat.assign(n, (uint8_t)Surface::Stone);
    for (int i = 0; i < nx; i++) {
        float x = X0 + (i + 0.5f) * Cell;
        Surface s = Surface::Stone;
        for (const ZoneSpan& z : zones) if (x >= z.x0 && x < z.x1) s = z.s;
        for (int k = 0; k < nz; k++) mat[(size_t)k * nx + i] = (uint8_t)s;
    }
    prints = bodyMarks = 0;
    Dirty(0, 0, nx - 1, nz - 1);
}

void GroundSim::Clear() {
    std::fill(h.begin(), h.end(), 0.0f); std::fill(water.begin(), water.end(), 0.0f); std::fill(flat.begin(), flat.end(), 0.0f);
    // the snow layer is weather, not damage: it stays (but prints in it are smoothed over)
    Dirty(0, 0, nx - 1, nz - 1);
}

void GroundSim::Dirty(int x0, int z0, int x1, int z1) {
    dirtyX0 = std::min(dirtyX0, std::max(0, x0)); dirtyZ0 = std::min(dirtyZ0, std::max(0, z0));
    dirtyX1 = std::max(dirtyX1, std::min(nx - 1, x1)); dirtyZ1 = std::max(dirtyZ1, std::min(nz - 1, z1));
}

void GroundSim::Press(int i, float target, float& displaced) {
    if (h[i] > target) { displaced += (h[i] - target) * Cell * Cell; h[i] = target; }
}

void GroundSim::StampFoot(float x, float z, float yaw, bool left, float load, float impact, int shoe) {
    if (!nx) return;
    // contact area, m^2: a bare sole, a shoe's outsole, a boot, a high heel (the weight on the ball pad and a 1 cm heel tip)
    const float areas[4] = { 0.012f, 0.016f, 0.019f, 0.006f };
    const float area = areas[std::clamp(shoe, 0, 3)];
    float p = load * impact / area;
    int ci = (int)((x - X0) / Cell), ck = (int)((z - Z0) / Cell), R = (int)(0.17f / Cell);
    float cu = std::cos(yaw), su = std::sin(yaw);
    float displaced = 0, ringSum = 0;
    std::vector<std::pair<int, float>> ring;
    for (int k = ck - R; k <= ck + R; k++) for (int i = ci - R; i <= ci + R; i++) {
        if (i < 0 || i >= nx || k < 0 || k >= nz) continue;
        int idx = k * nx + i;
        float dx = X0 + (i + 0.5f) * Cell - x, dz = Z0 + (k + 0.5f) * Cell - z;
        float u = dx * cu + dz * su, v = -dx * su + dz * cu;
        float m = SoleMask(u, v, left, shoe);
        const GroundResponse& g = GroundOf((Surface)mat[idx]);
        if (m > 0) {
            // snow on top packs down to a third under the sole; the ground below gives as its material does
            if (snow[idx] > 0) { snow[idx] -= snow[idx] * 0.7f * m; }
            if (g.flatten > 0) flat[idx] = std::max(flat[idx], m);
            if (g.sink > 0) {
                float depth = g.sink * std::pow(p / 50000.0f, g.exponent) * m;
                float d0 = displaced;
                Press(idx, -depth, displaced);
                displaced = d0 + (displaced - d0) * g.rim;   // only part of it is pushed aside, the rest compacts
            }
        } else {
            float ringM = SoleMask(u * 0.72f, v * 0.5f, left, shoe);   // just outside the sole: where the rim rises
            if (ringM > 0 && GroundOf((Surface)mat[idx]).rim > 0) { ring.push_back({ idx, ringM }); ringSum += ringM; }
        }
    }
    if (ringSum > 0 && displaced > 0)
        for (auto& [idx, w] : ring) h[idx] += displaced * w / (ringSum * Cell * Cell);
    prints++;
    Dirty(ci - R, ck - R, ci + R, ck + R);
}

void GroundSim::StampCapsule(float ax, float az, float bx, float bz, float r, float load) {
    if (!nx) return;
    float len = std::sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
    float area = std::max(0.01f, 2 * r * (len + r) * 0.6f);
    float p = load / area;
    int i0 = (int)((std::min(ax, bx) - r - X0) / Cell) - 1, i1 = (int)((std::max(ax, bx) + r - X0) / Cell) + 1;
    int k0 = (int)((std::min(az, bz) - r - Z0) / Cell) - 1, k1 = (int)((std::max(az, bz) + r - Z0) / Cell) + 1;
    float displaced = 0, ringSum = 0;
    std::vector<std::pair<int, float>> ring;
    for (int k = k0; k <= k1; k++) for (int i = i0; i <= i1; i++) {
        if (i < 0 || i >= nx || k < 0 || k >= nz) continue;
        int idx = k * nx + i;
        float px = X0 + (i + 0.5f) * Cell, pz = Z0 + (k + 0.5f) * Cell;
        float t = len > 1e-4f ? std::clamp(((px - ax) * (bx - ax) + (pz - az) * (bz - az)) / (len * len), 0.0f, 1.0f) : 0.0f;
        float qx = ax + (bx - ax) * t - px, qz = az + (bz - az) * t - pz, d = std::sqrt(qx * qx + qz * qz);
        const GroundResponse& g = GroundOf((Surface)mat[idx]);
        if (d < r * 0.85f) {
            float m = std::sqrt(1 - (d / r) * (d / r));   // a rounded trough, deepest under the middle
            if (snow[idx] > 0) snow[idx] -= snow[idx] * 0.6f * m;
            if (g.flatten > 0) flat[idx] = std::max(flat[idx], m);
            if (g.sink > 0) {
                float d0 = displaced;
                Press(idx, -g.sink * std::pow(p / 50000.0f, g.exponent) * m, displaced);
                displaced = d0 + (displaced - d0) * g.rim;
            }
        } else if (d < r * 1.35f && g.rim > 0) { float w = 1 - std::fabs(d - r * 1.1f) / (r * 0.25f); if (w > 0) { ring.push_back({ idx, w }); ringSum += w; } }
    }
    if (ringSum > 0 && displaced > 0)
        for (auto& [idx, w] : ring) h[idx] += displaced * w / (ringSum * Cell * Cell);
    bodyMarks++;
    Dirty(i0, k0, i1, k1);
}

void GroundSim::Step(float dt, const WeatherSim& w) {
    if (!nx) return;
    slumpTimer += dt;
    if (slumpTimer < 0.25f) return;   // the ground changes slowly: four updates a second
    float step = slumpTimer; slumpTimer = 0;
    // loose ground slumps back to its angle of repose (only where something has disturbed it)
    {
        for (int k = 1; k < nz - 1; k++)
            for (int i = 1; i < nx - 1; i++) {
                int idx = k * nx + i;
                if (h[idx] == 0 && h[idx + 1] == 0 && h[idx - 1] == 0 && h[idx + nx] == 0 && h[idx - nx] == 0) continue;
                const GroundResponse& g = GroundOf((Surface)mat[idx]);
                if (g.sink <= 0) continue;
                for (int nb : { idx + 1, idx - 1, idx + nx, idx - nx }) {
                    float diff = (h[idx] - h[nb]) - g.repose * Cell;
                    if (diff > 0) { float m = diff * 0.25f; h[idx] -= m; h[nb] += m; Dirty(i - 1, k - 1, i + 1, k + 1); }
                }
            }
    }
    // weather on the ground: snowfall builds a layer, rain and warmth melt it, rain fills prints, water soaks away,
    // mud oozes water into its prints, grass springs back
    float snowRate = w.kind == 2 ? 0.00003f * w.precip : 0.0f;          // up to ~11 cm an hour in heavy snow
    float melt = w.kind == 1 ? 0.00003f : (w.cold < 0.5f ? 0.00001f : 0.0f);
    float rain = w.kind == 1 ? 0.000008f * w.precip : 0.0f;              // ~29 mm an hour in heavy rain
    if (snowRate > 0) snowLying = true;
    bool any = snowRate > 0 || (melt > 0 && snowLying) || rain > 0;
    float snowLeft = 0;
    for (size_t idx = 0; idx < h.size(); idx++) {
        Surface s = (Surface)mat[idx];
        if (s == Surface::Water) continue;
        const GroundResponse& g = GroundOf(s);
        float s0 = snow[idx], w0 = water[idx], f0 = flat[idx];
        if (snowRate > 0) snow[idx] = std::min(0.15f, snow[idx] + snowRate * step);
        if (melt > 0 && snow[idx] > 0) snow[idx] = std::max(0.0f, snow[idx] - melt * step);
        snowLeft = std::max(snowLeft, snow[idx]);
        float hole = std::max(0.0f, -h[idx]);
        if (rain > 0 || g.seep > 0 || water[idx] > 0) {
            water[idx] += rain * step + (hole > 0.004f ? g.seep * step : 0.0f);
            water[idx] = std::max(0.0f, std::min(water[idx] - g.drain * step, hole + 0.001f));
        }
        if (flat[idx] > 0) flat[idx] = std::max(0.0f, flat[idx] - step / 150.0f);
        if ((s0 != snow[idx] || w0 != water[idx] || f0 != flat[idx]) && !any) {
            int i = (int)(idx % nx), k = (int)(idx / nx); Dirty(i, k, i, k);
        }
    }
    if (any) Dirty(0, 0, nx - 1, nz - 1);
    snowLying = snowLeft > 0;
}

float GroundSim::DepthAt(float x, float z) const {
    int i = (int)((x - X0) / Cell), k = (int)((z - Z0) / Cell);
    return (i < 0 || i >= nx || k < 0 || k >= nz) ? 0.0f : h[(size_t)k * nx + i];
}
float GroundSim::SnowAt(float x, float z) const {
    int i = (int)((x - X0) / Cell), k = (int)((z - Z0) / Cell);
    return (i < 0 || i >= nx || k < 0 || k >= nz) ? 0.0f : snow[(size_t)k * nx + i];
}
float GroundSim::WaterAt(float x, float z) const {
    int i = (int)((x - X0) / Cell), k = (int)((z - Z0) / Cell);
    return (i < 0 || i >= nx || k < 0 || k >= nz) ? 0.0f : water[(size_t)k * nx + i];
}

// ------------------------------------------------------------------------------------------ liquid film
namespace {
    const float RhoB = 1060.0f, RhoW = 1000.0f, SigmaB = 0.056f, SigmaW = 0.072f, MuW = 1.0e-3f, G = 9.81f;
    const float MuB = 5.0e-3f;   // whole blood (Hct 45%), cooled on the floor, moderate shear
    // per surface: contact angle (degrees) of blood and of water, and how fast blood soaks in (m/s)
    struct Wetting { float thetaB, thetaW, soakB; };
    const Wetting& WettingOf(Surface s) {
        static const Wetting t[(int)Surface::Count] = {
            { 50, 60, 2e-6f },     // grass: waxy blades; the soil drinks slowly
            { 40, 30, 8e-7f },     // dirt (packed)
            { 30, 25, 1e-4f },     // gravel: runs down between the stones
            { 0, 0, 0 },           // water (the stream: blood dissolves into it)
            { 35, 30, 3e-8f },     // stone: rough, wets well, barely porous
            { 75, 70, 4e-3f },     // metal: the iron grate: rusty, beads up, falls through the holes
            { 60, 70, 5e-8f },     // wood: oiled deck
            { 40, 35, 4e-5f },     // sand: dry sand pulls it in by capillary suction (blood ~1/5 the rate of water)
            { 45, 40, 1e-5f },     // snow: melts into it, spreads pink through the crystals
            { 30, 20, 3e-8f },     // mud: already saturated
            { 50, 45, 0 },         // tile: glazed
        };
        return t[std::clamp((int)s, 0, (int)Surface::Count - 1)];
    }
    float HeqB(Surface s) { float lc = std::sqrt(SigmaB / (RhoB * G)); return 2 * lc * std::sin(WettingOf(s).thetaB * 0.5f * 3.14159265f / 180); }
    float HeqW(Surface s) { float lc = std::sqrt(SigmaW / (RhoW * G)); return 2 * lc * std::sin(WettingOf(s).thetaW * 0.5f * 3.14159265f / 180); }
    // blood clots: about 4 minutes after it leaves the body it gels and stops running (Lee-White clotting time 5-15 min)
    float MuBlood(float age) { float t = age / 240.0f; return MuB * (1 + 200 * t * t * t * t); }
}

float LiquidFilm::EquilibriumBlood(Surface s) { return HeqB(s); }

void LiquidFilm::Build(const GroundSim& g) {
    nx = g.nx; nz = g.nz;
    size_t n = (size_t)nx * nz;
    blood.assign(n, 0); stain.assign(n, 0); age.assign(n, 0); crust.assign(n, 0); dB.assign(n, 0); dW.assign(n, 0);
    // no real floor is flat to a fraction of a millimetre: a gentle, random unevenness (a few centimetres across) that only
    // the liquid feels, so pools grow irregular lobes and runs instead of perfect circles
    relief.assign(n, 0); ux.assign(n, 0); uz.assign(n, 0);
    auto hash = [](int x, int z) { uint32_t h = (uint32_t)x * 374761393u + (uint32_t)z * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return ((h ^ (h >> 16)) & 0xffff) / 65535.0f; };
    auto noise = [&](float x, float z) {
        int xi = (int)std::floor(x), zi = (int)std::floor(z); float fx = x - xi, fz = z - zi;
        fx = fx * fx * (3 - 2 * fx); fz = fz * fz * (3 - 2 * fz);
        float a = hash(xi, zi), b = hash(xi + 1, zi), c = hash(xi, zi + 1), d = hash(xi + 1, zi + 1);
        return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
    };
    for (int k = 0; k < nz; k++) for (int i = 0; i < nx; i++) {
        Surface s = (Surface)g.mat[(size_t)k * nx + i];
        float amp = s == Surface::Tile ? 0.00025f : s == Surface::Metal ? 0.0003f : s == Surface::Wood ? 0.0004f : s == Surface::Stone ? 0.0006f : 0.001f;
        float v = noise(i / 3.0f, k / 3.0f) * 0.6f + noise(i / 9.0f + 50, k / 9.0f + 50) * 0.4f;   // 6 cm and 18 cm undulations
        relief[(size_t)k * nx + i] = (v - 0.5f) * 2 * amp;
    }
    bx0 = bz0 = 1 << 30; bx1 = bz1 = -1;
    dirtyX0 = dirtyZ0 = 0; dirtyX1 = nx - 1; dirtyZ1 = nz - 1;
}

void LiquidFilm::Clear() {
    std::fill(blood.begin(), blood.end(), 0.0f); std::fill(stain.begin(), stain.end(), 0.0f);
    std::fill(age.begin(), age.end(), 0.0f); std::fill(crust.begin(), crust.end(), 0.0f);
    std::fill(ux.begin(), ux.end(), 0.0f); std::fill(uz.begin(), uz.end(), 0.0f);
    bx0 = bz0 = 1 << 30; bx1 = bz1 = -1;
    dirtyX0 = dirtyZ0 = 0; dirtyX1 = nx - 1; dirtyZ1 = nz - 1;
    bloodVolume = soakedVolume = wetArea = 0; maxBlood = 0;
}

bool LiquidFilm::Inside(float x, float z) const {
    return nx > 0 && x > GroundSim::X0 + 0.05f && x < GroundSim::X1 - 0.05f && z > GroundSim::Z0 + 0.05f && z < GroundSim::Z1 - 0.05f;
}

void LiquidFilm::AddBlood(float x, float z, float volume, float speed, float vx, float vz) {
    if (!nx || volume <= 0) return;
    const float C = GroundSim::Cell;
    // the drop flattens on impact to about D * We^(1/4) / 2 across, stretched along its path by 1 / sin(angle)
    float D = std::cbrt(6 * volume / 3.14159265f);
    float we = RhoB * speed * speed * D / SigmaB;
    float spread = D * std::max(1.0f, 0.5f * std::pow(std::max(we, 1.0f), 0.25f));
    float vh = std::hypot(vx, vz), vy = std::sqrt(std::max(0.0f, speed * speed - vh * vh));
    float stretch = speed > 0.01f ? std::clamp(speed / std::max(vy, 0.2f * speed), 1.0f, 5.0f) : 1.0f;
    float ra = std::max(spread * 0.5f * stretch, C * 0.5f), rb = std::max(spread * 0.5f, C * 0.5f);
    float ux = vh > 1e-4f ? vx / vh : 1, uz = vh > 1e-4f ? vz / vh : 0;
    int ci = (int)((x - GroundSim::X0) / C), ck = (int)((z - GroundSim::Z0) / C), R = (int)std::ceil(ra / C) + 1;
    std::vector<std::pair<int, float>> cells; float wsum = 0;
    for (int k = ck - R; k <= ck + R; k++) for (int i = ci - R; i <= ci + R; i++) {
        if (i < 0 || i >= nx || k < 0 || k >= nz) continue;
        float dx = GroundSim::X0 + (i + 0.5f) * C - x, dz = GroundSim::Z0 + (k + 0.5f) * C - z;
        float a = dx * ux + dz * uz, b = -dx * uz + dz * ux;
        float e = a * a / (ra * ra) + b * b / (rb * rb);
        if (e > 1.6f) continue;
        float w = std::max(0.05f, 1.6f - e);
        cells.push_back({ k * nx + i, w }); wsum += w;
    }
    if (cells.empty()) {
        if (ci < 0 || ci >= nx || ck < 0 || ck >= nz) return;
        cells.push_back({ ck * nx + ci, 1 }); wsum = 1;
    }
    for (auto& [idx, w] : cells) {
        float add = volume * w / wsum / (C * C);
        float b0 = blood[idx];
        {   // the drop's sideways momentum passes partly into the film it lands in (it splashes on, then drag slows it)
            float H = b0 + add + (gw ? (*gw)[idx] : 0.0f);
            float k = 0.4f * add / std::max(H, 5e-5f);
            if (idx < (int)this->ux.size()) { this->ux[idx] = std::clamp(this->ux[idx] + k * vx, -2.0f, 2.0f); this->uz[idx] = std::clamp(this->uz[idx] + k * vz, -2.0f, 2.0f); }
        }
        age[idx] = b0 + add > 0 ? age[idx] * b0 / (b0 + add) : 0;   // fresh blood mixes in
        blood[idx] = b0 + add;
        Touch(idx % nx, idx / nx);
    }
}

float LiquidFilm::BloodAt(float x, float z) const {
    int i = (int)((x - GroundSim::X0) / GroundSim::Cell), k = (int)((z - GroundSim::Z0) / GroundSim::Cell);
    return (i < 0 || i >= nx || k < 0 || k >= nz) ? 0.0f : blood[(size_t)k * nx + i];
}

float LiquidFilm::LiquidAt(float x, float z, const GroundSim& g) const {
    int i = (int)((x - GroundSim::X0) / GroundSim::Cell), k = (int)((z - GroundSim::Z0) / GroundSim::Cell);
    if (i < 0 || i >= nx || k < 0 || k >= nz) return 0.0f;
    size_t s = (size_t)k * nx + i;
    return blood[s] + (s < g.water.size() ? g.water[s] : 0.0f);
}

float LiquidFilm::Press(float x, float z, float radius, GroundSim& g, bool* splash) {
    if (splash) *splash = false;
    if (!nx) return 0;
    const float C = GroundSim::Cell;
    int ci = (int)((x - GroundSim::X0) / C), ck = (int)((z - GroundSim::Z0) / C), R = (int)std::ceil(radius / C);
    float picked = 0, pushedB = 0, pushedW = 0, deepest = 0;
    std::vector<int> ring;
    for (int k = ck - R - 1; k <= ck + R + 1; k++) for (int i = ci - R - 1; i <= ci + R + 1; i++) {
        if (i < 0 || i >= nx || k < 0 || k >= nz) continue;
        float dx = (i - ci) * C, dz = (k - ck) * C, d = std::sqrt(dx * dx + dz * dz);
        int idx = k * nx + i;
        if (d > radius + C) continue;
        if (d > radius) { ring.push_back(idx); continue; }
        float H = blood[idx] + g.water[idx];
        deepest = std::max(deepest, H);
        // what clings to the sole or skin: a film of about 30 microns
        float take = std::min(blood[idx], 3e-5f);
        blood[idx] -= take; picked += take * C * C;
        // the rest is squeezed out from under it to the sides
        if (H > 6e-4f) {
            float pb = blood[idx] * 0.6f, pw = g.water[idx] * 0.6f;
            blood[idx] -= pb; g.water[idx] -= pw; pushedB += pb; pushedW += pw;
            if (pw > 0) g.Dirty(i, k, i, k);
        }
        Touch(i, k);
    }
    if (!ring.empty()) for (int idx : ring) {
        blood[idx] += pushedB / ring.size(); Touch(idx % nx, idx / nx);
        if (pushedW > 0) { g.water[idx] += pushedW / ring.size(); g.Dirty(idx % nx, idx / nx, idx % nx, idx / nx); }
    }
    if (splash) *splash = deepest > 1.2e-3f;
    return picked;
}

void LiquidFilm::Step(float dt, GroundSim& g, float wind) {
    if (!nx || g.nx != nx) return;
    gw = &g.water;
    const float C = GroundSim::Cell;
    // the region to update: where the blood is, and wherever standing water is deep enough to move
    int x0 = bx0, x1 = bx1, z0 = bz0, z1 = bz1;
    for (int k = 0; k < nz; k++) {
        const float* w = &g.water[(size_t)k * nx];
        for (int i = 0; i < nx; i++) if (w[i] > 8e-4f) { x0 = std::min(x0, i); x1 = std::max(x1, i); z0 = std::min(z0, k); z1 = std::max(z1, k); }
    }
    if (x1 < x0) { bloodVolume = 0; wetArea = 0; maxBlood = 0; return; }
    x0 = std::max(0, x0 - 2); x1 = std::min(nx - 1, x1 + 2); z0 = std::max(0, z0 - 2); z1 = std::min(nz - 1, z1 + 2);

    // flow: the shallow-water equations for a thin viscous layer, on a staggered grid (a velocity on every cell face).
    // Each face accelerates down the slope of the liquid's surface (g d(eta)/dx) and is held back by the viscous drag of
    // a thin film on the floor, 3 mu u / (rho h^2) (Poiseuille flow in a film), solved implicitly. A thin film settles at
    // once into the slow creep of lubrication theory; a deep, fast one keeps its momentum, so a gush that hits the floor
    // runs on and fans out. A dry edge stays pinned until the film behind it is thicker than surface tension can hold.
    const int subs = 3; float h = dt / subs;
    auto stepFaces = [&](std::vector<float>& u, int step, bool alongX) {
        for (int k = z0; k <= (alongX ? z1 : z1 - 1); k++) for (int i = x0; i <= (alongX ? x1 - 1 : x1); i++) {
            int a = k * nx + i, b = a + step;
            float Ha = blood[a] + g.water[a], Hb = blood[b] + g.water[b];
            if (Ha < 2e-5f && Hb < 2e-5f) { u[a] = 0; continue; }
            Surface sa = (Surface)g.mat[a], sb = (Surface)g.mat[b];
            if (sa == Surface::Water || sb == Surface::Water) { u[a] = 0; continue; }   // the stream has its own simulation
            float ea = g.h[a] + relief[a] + Ha, eb = g.h[b] + relief[b] + Hb;
            float Hf = 0.5f * (Ha + Hb), fb = Hf > 0 ? 0.5f * (blood[a] + blood[b]) / Hf : 0;
            float mu = std::exp(fb * std::log(MuBlood(0.5f * (age[a] + age[b]))) + (1 - fb) * std::log(MuW));
            float rho = RhoW + (RhoB - RhoW) * fb;
            float hd = std::max(Hf, 5e-5f);
            float v = u[a] - h * G * (eb - ea) / C;
            v /= 1 + h * 3 * mu / (rho * hd * hd);
            u[a] = std::clamp(v, -2.0f, 2.0f);
        }
    };
    auto moveFaces = [&](std::vector<float>& u, int step, bool alongX) {
        for (int k = z0; k <= (alongX ? z1 : z1 - 1); k++) for (int i = x0; i <= (alongX ? x1 - 1 : x1); i++) {
            int a = k * nx + i, b = a + step;
            float vel = u[a];
            if (vel == 0) continue;
            int up = vel > 0 ? a : b, dn = vel > 0 ? b : a;
            float Hu = blood[up] + g.water[up], Hd = blood[dn] + g.water[dn];
            if (Hu < 2e-5f) { u[a] = 0; continue; }
            Surface s = (Surface)g.mat[up];
            float fb = blood[up] / Hu;
            float heq = fb * HeqB(s) + (1 - fb) * HeqW(s);
            float hold = Hd > 2e-5f ? 0.25f * heq : heq;   // a wet neighbour takes it freely; a dry edge is pinned below h_eq
            float mob = Hu - hold;
            if (mob <= 0) { u[a] = 0; continue; }
            float vol = std::min(std::fabs(vel) * mob * C * h, 0.24f * mob * C * C);
            float vb = vol * fb, vw = vol - vb;
            dB[up] -= vb; dB[dn] += vb; dW[up] -= vw; dW[dn] += vw;
        }
    };
    for (int sub = 0; sub < subs; sub++) {
        for (int k = z0; k <= z1; k++) { std::fill(&dB[(size_t)k * nx + x0], &dB[(size_t)k * nx + x1] + 1, 0.0f); std::fill(&dW[(size_t)k * nx + x0], &dW[(size_t)k * nx + x1] + 1, 0.0f); }
        stepFaces(ux, 1, true); stepFaces(uz, nx, false);
        moveFaces(ux, 1, true); moveFaces(uz, nx, false);
        for (int k = z0; k <= z1; k++) for (int i = x0; i <= x1; i++) {
            int a = k * nx + i;
            if (dB[a] == 0 && dW[a] == 0) continue;
            float b0 = blood[a], add = dB[a] / (C * C);
            if (add > 0 && b0 + add > 0) age[a] = age[a] * b0 / (b0 + add);   // blood arriving from upstream: ages blend
            blood[a] = std::max(0.0f, b0 + add);
            if (std::fabs(add) > 2e-7f) Touch(i, k);   // visibly changed (a settled pool still trickles by fractions of a micron)
            else { bx0 = std::min(bx0, i); bx1 = std::max(bx1, i); bz0 = std::min(bz0, k); bz1 = std::max(bz1, k); }
            if (dW[a] != 0) { g.water[a] = std::max(0.0f, g.water[a] + dW[a] / (C * C)); g.Dirty(i, k, i, k); }   // the ground texture only when its water changed
        }
    }
    // soaking in, drying, clotting; and the totals
    float evap = 3e-8f * (1 + 0.5f * wind);   // m/s of water lost to the air
    double vol = 0, area = 0; float mx = 0;
    int nbx0 = 1 << 30, nbx1 = -1, nbz0 = 1 << 30, nbz1 = -1;
    for (int k = std::max(0, bz0); k <= std::min(nz - 1, bz1); k++) for (int i = std::max(0, bx0); i <= std::min(nx - 1, bx1); i++) {
        int a = k * nx + i;
        if (blood[a] <= 0) continue;
        Surface s = (Surface)g.mat[a];
        float soak = std::min(blood[a], WettingOf(s).soakB * dt);
        blood[a] -= soak; stain[a] += soak; soakedVolume += soak * C * C;
        float dry = std::min(blood[a], evap * dt / 0.8f);   // 80% of blood is water; the solids stay as a crust
        blood[a] -= dry; crust[a] += dry * 0.2f;
        age[a] += dt;
        if (blood[a] < 1e-7f) { blood[a] = 0; continue; }
        vol += blood[a] * C * C; mx = std::max(mx, blood[a]);
        if (blood[a] > 4e-5f) area += C * C;
        nbx0 = std::min(nbx0, i); nbx1 = std::max(nbx1, i); nbz0 = std::min(nbz0, k); nbz1 = std::max(nbz1, k);
    }
    // the blood region also covers cells blood flowed into this step
    for (int k = z0; k <= z1; k++) for (int i = x0; i <= x1; i++) if (blood[k * nx + i] > 0) { nbx0 = std::min(nbx0, i); nbx1 = std::max(nbx1, i); nbz0 = std::min(nbz0, k); nbz1 = std::max(nbz1, k); }
    bx0 = nbx0; bx1 = nbx1; bz0 = nbz0; bz1 = nbz1;
    // the whole bloodied area changes slowly (ageing, clotting, soaking in, drying): upload it twice a second; where blood
    // actually moved is marked as it moves. (Re-uploading megabytes every frame stalls the graphics card.)
    slowTimer += dt;
    if (slowTimer > 0.5f && bx1 >= bx0) { slowTimer = 0; dirtyX0 = std::min(dirtyX0, bx0); dirtyX1 = std::max(dirtyX1, bx1); dirtyZ0 = std::min(dirtyZ0, bz0); dirtyZ1 = std::max(dirtyZ1, bz1); }
    bloodVolume = vol; wetArea = area; maxBlood = mx;
}

} // namespace ic
