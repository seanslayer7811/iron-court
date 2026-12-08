// Iron Court - physically based acoustics. See Acoustics.h.
#define NOMINMAX
#include "Acoustics.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>

namespace fs = std::filesystem;

namespace ic {

static constexpr float kPi = 3.14159265358979f;
static constexpr int kRate = 48000;

// ------------------------------------------------------------------------------------------ materials
// Octave-band absorption coefficients (125 Hz .. 8 kHz) from standard architectural/outdoor acoustics
// tables (Kuttruff, Everest, outdoor ground measurements), and typical scattering coefficients.
namespace Mat {
    const Material Open    { "open sky",        { 1, 1, 1, 1, 1, 1, 1 }, 0 };
    const Material Grass   { "grass",           { .11f, .26f, .60f, .69f, .92f, .99f, .99f }, .30f };
    const Material Dirt    { "packed earth",    { .15f, .25f, .40f, .55f, .60f, .60f, .60f }, .40f };
    const Material Gravel  { "loose gravel",    { .25f, .60f, .65f, .70f, .75f, .80f, .80f }, .60f };
    const Material Stone   { "cobblestone",     { .01f, .02f, .02f, .03f, .04f, .05f, .05f }, .20f };
    const Material Metal   { "steel plate",     { .01f, .01f, .01f, .01f, .02f, .02f, .02f }, .10f };
    const Material Wood    { "wooden planks",   { .15f, .11f, .10f, .07f, .06f, .07f, .07f }, .15f };
    const Material Sand    { "dry sand",        { .15f, .35f, .40f, .50f, .55f, .80f, .80f }, .40f };
    const Material Snow    { "fresh snow",      { .45f, .75f, .90f, .95f, .95f, .95f, .95f }, .50f };
    const Material Mud     { "wet mud",         { .02f, .03f, .04f, .05f, .05f, .05f, .05f }, .20f };
    const Material Tile    { "glazed tile",     { .01f, .01f, .01f, .01f, .02f, .02f, .02f }, .05f };
    const Material Water   { "water surface",   { .01f, .01f, .01f, .015f, .02f, .03f, .03f }, .05f };
    const Material Brick   { "brick",           { .03f, .03f, .03f, .04f, .05f, .07f, .07f }, .30f };
    const Material Rock    { "rough rock",      { .10f, .12f, .14f, .16f, .18f, .20f, .22f }, .60f };   // irregular, porous natural rock
    const Material Stock   { "machines, crates", { .20f, .22f, .25f, .25f, .25f, .25f, .25f }, .70f };
    const Material Foliage { "trees",           { .03f, .06f, .11f, .17f, .27f, .31f, .35f }, .90f };
    const Material Crowd   { "seated crowd",    { .60f, .74f, .88f, .96f, .93f, .85f, .80f }, .70f };
    const Material Facade  { "building facade", { .10f, .05f, .04f, .03f, .03f, .03f, .03f }, .20f };
    const Material Plaster { "roof",            { .14f, .10f, .06f, .05f, .04f, .03f, .03f }, .10f };
    const Material Fabric  { "market awnings",  { .05f, .12f, .35f, .45f, .38f, .36f, .36f }, .60f };
}

const Material& MaterialFor(Surface s) {
    switch (s) {
    case Surface::Grass: return Mat::Grass;   case Surface::Dirt: return Mat::Dirt;
    case Surface::Gravel: return Mat::Gravel; case Surface::Water: return Mat::Water;
    case Surface::Stone: return Mat::Stone;   case Surface::Metal: return Mat::Metal;
    case Surface::Wood: return Mat::Wood;     case Surface::Sand: return Mat::Sand;
    case Surface::Snow: return Mat::Snow;     case Surface::Mud: return Mat::Mud;
    case Surface::Tile: return Mat::Tile;     default: return Mat::Stone;
    }
}

// ------------------------------------------------------------------------------------------ air
float Air::SpeedOfSound() const { return 331.3f * std::sqrt(1.0f + tempC / 273.15f); }

float Air::AbsorptionDbPerM(float f) const {
    // ISO 9613-1:1993, atmospheric absorption of pure tones; pressure 1 atm.
    double T = tempC + 273.15, T0 = 293.15, T01 = 273.16, pr = 1.0;
    double C = -6.8346 * std::pow(T01 / T, 1.261) + 4.6151;
    double h = humidity * std::pow(10.0, C) / pr;   // molar concentration of water vapour, %
    double frO = pr * (24 + 4.04e4 * h * (0.02 + h) / (0.391 + h));
    double frN = pr * std::pow(T / T0, -0.5) * (9 + 280 * h * std::exp(-4.170 * (std::pow(T / T0, -1.0 / 3) - 1)));
    double ff = (double)f * f;
    double a = 8.686 * ff * (1.84e-11 / pr * std::sqrt(T / T0)
             + std::pow(T / T0, -2.5) * (0.01275 * std::exp(-2239.1 / T) / (frO + ff / frO) + 0.1068 * std::exp(-3352.0 / T) / (frN + ff / frN)));
    return (float)a;
}

float Air::CutoffForDistance(float metres) const {
    if (metres <= 0.5f) return 22000;
    float lo = 500, hi = 22000;
    if (AbsorptionDbPerM(hi) * metres < 3) return hi;
    for (int i = 0; i < 30; i++) { float mid = std::sqrt(lo * hi); if (AbsorptionDbPerM(mid) * metres < 3) lo = mid; else hi = mid; }
    return lo;
}

// ------------------------------------------------------------------------------------------ stages
const std::vector<AcousticSpace>& AllSpaces() {
    static std::vector<AcousticSpace> v = [] {
        std::vector<AcousticSpace> s;
        auto add = [&](const char* key) -> AcousticSpace& { s.emplace_back(); s.back().key = key; return s.back(); };
        { auto& a = add("courtyard"); a.width = 26; a.depth = 24; a.height = 7; a.floor = &Mat::Stone; a.left = a.right = a.back = &Mat::Brick; a.front = &Mat::Brick; a.clutter = 0.05f; a.air = { 14, 75 }; }
        { auto& a = add("storm");     a.width = 200; a.depth = 200; a.height = 60; a.floor = &Mat::Mud; a.back = &Mat::Foliage; a.air = { 12, 95 }; }
        { auto& a = add("forest");    a.width = 120; a.depth = 120; a.height = 25; a.floor = &Mat::Dirt; a.clutter = 0.55f; a.air = { 16, 70 }; }
        { auto& a = add("stream");    a.width = 16; a.depth = 80; a.height = 12; a.floor = &Mat::Gravel; a.left = a.right = &Mat::Rock; a.clutter = 0.2f; a.air = { 15, 85 }; }
        { auto& a = add("waterfall"); a.width = 20; a.depth = 30; a.height = 25; a.floor = &Mat::Stone; a.left = a.right = a.back = &Mat::Rock; a.air = { 14, 95 }; }
        { auto& a = add("beach");     a.width = 200; a.depth = 120; a.height = 60; a.floor = &Mat::Sand; a.back = &Mat::Rock; a.air = { 24, 75 }; }
        { auto& a = add("harbor");    a.width = 120; a.depth = 50; a.height = 40; a.floor = &Mat::Wood; a.back = &Mat::Facade; a.air = { 15, 85 }; }
        { auto& a = add("city");      a.width = 120; a.depth = 18; a.height = 22; a.floor = &Mat::Stone; a.back = a.front = &Mat::Facade; a.clutter = 0.05f; a.clutterMat = &Mat::Facade; a.air = { 18, 60 }; }
        { auto& a = add("arena");     a.width = 70; a.depth = 60; a.height = 28; a.floor = &Mat::Wood; a.ceiling = &Mat::Plaster; a.left = a.right = a.back = a.front = &Mat::Crowd; a.air = { 21, 45 }; }
        { auto& a = add("market");    a.width = 40; a.depth = 34; a.height = 14; a.floor = &Mat::Stone; a.left = a.right = a.back = a.front = &Mat::Facade; a.clutter = 0.35f; a.clutterMat = &Mat::Fabric; a.air = { 22, 55 }; }
        { auto& a = add("cave");      a.width = 16; a.depth = 22; a.height = 8; a.floor = &Mat::Stone; a.ceiling = a.left = a.right = a.back = a.front = &Mat::Rock; a.clutter = 0.2f; a.clutterMat = &Mat::Rock; a.air = { 10, 95 }; }
        { auto& a = add("desert");    a.width = 300; a.depth = 300; a.height = 80; a.floor = &Mat::Sand; a.air = { 40, 10 }; }
        { auto& a = add("swamp");     a.width = 100; a.depth = 100; a.height = 20; a.floor = &Mat::Mud; a.clutter = 0.45f; a.air = { 22, 95 }; }
        { auto& a = add("factory");   a.width = 40; a.depth = 30; a.height = 12; a.floor = &Mat::Stone; a.ceiling = &Mat::Plaster; a.left = a.right = a.back = a.front = &Mat::Brick; a.clutter = 0.3f; a.clutterMat = &Mat::Stock; a.air = { 24, 40 }; }
        { auto& a = add("snow");      a.width = 200; a.depth = 120; a.height = 80; a.floor = &Mat::Snow; a.back = &Mat::Rock; a.air = { -8, 80 }; }
        { auto& a = add("church");    a.width = 44; a.depth = 34; a.height = 25; a.floor = &Mat::Stone; a.left = a.right = &Mat::Facade; a.back = &Mat::Brick; a.air = { 16, 65 }; }
        // the three fighting stages
        { auto& a = add("beach_sunrise"); a.width = 200; a.depth = 160; a.height = 60; a.floor = &Mat::Sand; a.back = &Mat::Water; a.left = &Mat::Rock; a.air = { 17, 85 }; }
        { auto& a = add("temple");    a.width = 32; a.depth = 26; a.height = 14; a.floor = &Mat::Stone; a.back = &Mat::Wood; a.left = a.right = &Mat::Rock; a.clutter = 0.15f; a.clutterMat = &Mat::Foliage; a.air = { 19, 70 }; }
        { auto& a = add("clifftop");  a.width = 300; a.depth = 300; a.height = 150; a.floor = &Mat::Grass; a.left = &Mat::Rock; a.air = { 7, 55 }; }
        return s;
    }();
    return v;
}

const AcousticSpace& SpaceFor(const std::string& key) {
    for (auto& s : AllSpaces()) if (s.key == key) return s;
    return AllSpaces().front();
}

// ------------------------------------------------------------------------------------------ room simulation
namespace {
    struct V3 { float x, y, z; };
    V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
    float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    float Len(V3 a) { return std::sqrt(Dot(a, a)); }

    struct Biquad {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        float Run(float x) { float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
        static Biquad Make(int type, float f, float q) {   // 0 low pass, 1 band pass, 2 high pass (RBJ cookbook)
            Biquad b; float w = 2 * kPi * f / kRate, c = std::cos(w), s = std::sin(w), al = s / (2 * q), a0 = 1 + al;
            if (type == 0) { b.b0 = (1 - c) / 2; b.b1 = 1 - c; b.b2 = (1 - c) / 2; }
            else if (type == 2) { b.b0 = (1 + c) / 2; b.b1 = -(1 + c); b.b2 = (1 + c) / 2; }
            else { b.b0 = al; b.b1 = 0; b.b2 = -al; }
            b.a1 = -2 * c; b.a2 = 1 - al;
            b.b0 /= a0; b.b1 /= a0; b.b2 /= a0; b.a1 /= a0; b.a2 /= a0;
            return b;
        }
    };
}

RoomIR SimulateRoom(const AcousticSpace& sp, int rays, uint32_t seed) {
    RoomIR out;
    const float c = sp.air.SpeedOfSound();
    const float maxT = 3.5f, binSec = 0.001f;
    const int bins = (int)(maxT / binSec);
    std::vector<double> hist[AcBands];
    for (auto& h : hist) h.assign(bins, 0.0);
    float airAtt[AcBands];   // energy factor per metre
    for (int b = 0; b < AcBands; b++) airAtt[b] = std::pow(10.0f, -sp.air.AbsorptionDbPerM(AcBandHz[b]) / 10.0f);

    const float hw = sp.width / 2, hd = std::max(sp.depth / 2, 5.0f), H = sp.height;
    const V3 S{ 0, 1.2f, 0 }, R{ 0, 1.6f, -4.0f };
    const float rr = 0.5f;
    const Material* faces[6] = { sp.left, sp.right, sp.floor, sp.ceiling, sp.front, sp.back };   // -x +x -y +y -z +z
    const V3 normals[6] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
    const float clutterDensity = sp.clutter * 0.25f;   // scattering events per metre at clutter 1 (mean free path 4 m)

    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> U(0, 1);
    auto randSphere = [&]() { float z = 2 * U(rng) - 1, a = 2 * kPi * U(rng), r = std::sqrt(1 - z * z); return V3{ r * std::cos(a), z, r * std::sin(a) }; };
    auto randHemi = [&](V3 n) {   // cosine weighted
        V3 d = randSphere(); V3 v = n + d; float l = Len(v); return l < 1e-5f ? n : v * (1 / l);
    };
    auto deposit = [&](float t, const float* e, float scale) {
        int bin = (int)(t / binSec);
        if (bin < 0 || bin >= bins) return;
        for (int b = 0; b < AcBands; b++) hist[b][bin] += e[b] * scale;
    };

    for (int ray = 0; ray < rays; ray++) {
        V3 p = S, d = randSphere();
        float e[AcBands]; for (float& x : e) x = 1.0f / rays;
        float path = 0; bool specular = false; bool first = true;
        for (int bounce = 0; bounce < 400; bounce++) {
            // nearest wall
            float tWall = 1e9f; int face = -1;
            if (d.x < 0) { float t = (-hw - p.x) / d.x; if (t < tWall) { tWall = t; face = 0; } }
            if (d.x > 0) { float t = (hw - p.x) / d.x; if (t < tWall) { tWall = t; face = 1; } }
            if (d.y < 0) { float t = (0 - p.y) / d.y; if (t < tWall) { tWall = t; face = 2; } }
            if (d.y > 0) { float t = (H - p.y) / d.y; if (t < tWall) { tWall = t; face = 3; } }
            if (d.z < 0) { float t = (-hd - p.z) / d.z; if (t < tWall) { tWall = t; face = 4; } }
            if (d.z > 0) { float t = (hd - p.z) / d.z; if (t < tWall) { tWall = t; face = 5; } }
            tWall = std::max(tWall, 0.0f);
            float tEvent = tWall; bool clutterHit = false;
            if (clutterDensity > 0) { float tc = -std::log(std::max(1e-7f, U(rng))) / clutterDensity; if (tc < tEvent) { tEvent = tc; clutterHit = true; } }

            // specular paths through the listener (the direct path is added analytically)
            if (!first && specular) {
                V3 oc = R - p; float tc = Dot(oc, d), d2 = Dot(oc, oc) - tc * tc;
                if (tc > 0 && tc < tEvent && d2 < rr * rr) {
                    float att[AcBands]; for (int b = 0; b < AcBands; b++) att[b] = e[b] * std::pow(airAtt[b], tc);
                    deposit((path + tc) / c, att, 1);
                }
            }
            first = false;
            for (int b = 0; b < AcBands; b++) e[b] *= std::pow(airAtt[b], tEvent);
            path += tEvent; p = p + d * tEvent;
            if (path / c > maxT) break;

            const Material* m = clutterHit ? sp.clutterMat : faces[face];
            float emax = 0;
            for (int b = 0; b < AcBands; b++) { e[b] *= 1 - m->absorb[b]; emax = std::max(emax, e[b]); }
            if (emax < 1e-8f / rays) break;   // ~80 dB down (or flew out into the open)

            // diffuse rain: the scattered share reaching the listener straight from this point
            V3 toR = R - p; float dist = Len(toR);
            if (m->scatter > 0 && dist > rr) {
                float w;
                if (clutterHit) w = rr * rr / (4 * dist * dist);   // isotropic scatterer
                else { float cosT = Dot(normals[face], toR) / dist; w = cosT > 0 ? cosT * rr * rr / (dist * dist) : 0; }
                if (w > 0) {
                    float att[AcBands]; for (int b = 0; b < AcBands; b++) att[b] = e[b] * std::pow(airAtt[b], dist);
                    deposit((path + dist) / c, att, m->scatter * w);
                }
            }
            // new direction
            if (U(rng) < m->scatter) { d = clutterHit ? randSphere() : randHemi(normals[face]); specular = false; }
            else if (clutterHit) { specular = true; }   // forward scattering: keeps going
            else { V3 n = normals[face]; d = d - n * (2 * Dot(d, n)); specular = true; }
            p = p + d * 1e-4f;
        }
        out.raysTraced++;
    }

    // relative to the direct sound at the listener
    float dDirect = Len(R - S);
    double eDirect = rr * rr / (4.0 * dDirect * dDirect);
    for (auto& h : hist) for (double& x : h) x /= eDirect;
    // the first floor reflection is rendered per sound source in the mixer, so leave it out here
    float floorPath = std::sqrt(4.0f * 4.0f + (1.2f + 1.6f) * (1.2f + 1.6f));
    int skip = (int)((floorPath + 0.6f) / c / binSec);
    for (auto& h : hist) for (int i = 0; i < std::min(skip, bins); i++) h[i] = 0;

    // reverberation times (Schroeder integration, T30) and clarity C80
    for (int b = 0; b < AcBands; b++) {
        std::vector<double> sch(bins + 1, 0.0);
        for (int i = bins - 1; i >= 0; i--) sch[i] = sch[i + 1] + hist[b][i];
        double total = sch[0];
        if (total <= 1e-12) { out.rt60[b] = 0; continue; }
        int i5 = -1, i35 = -1;
        for (int i = 0; i < bins; i++) {
            double db = 10 * std::log10(std::max(1e-30, sch[i] / total));
            if (i5 < 0 && db <= -5) i5 = i;
            if (i35 < 0 && db <= -35) { i35 = i; break; }
        }
        out.rt60[b] = (i5 >= 0 && i35 > i5) ? (float)((i35 - i5) * binSec * 2.0) : (float)(bins * binSec);
    }
    {
        int direct = (int)(dDirect / c / binSec), b80 = direct + 80;
        double early = 1, late = 0;   // the direct sound counts as early
        for (int i = 0; i < bins; i++) (i < b80 ? early : late) += hist[3][i];
        out.earlyToLate = late > 0 ? (float)(10 * std::log10(early / late)) : 99.0f;
    }

    // synthesise the pressure response: band-filtered noise shaped by each band's energy envelope,
    // with independent noise per ear (natural stereo width). Starts at the direct sound's arrival.
    int start = (int)(dDirect / c * kRate);
    int lastBin = 0;
    for (int b = 0; b < AcBands; b++) for (int i = 0; i < bins; i++) if (hist[b][i] > 1e-9) lastBin = std::max(lastBin, i);
    int len = std::max(0, (int)((lastBin + 1) * binSec * kRate) - start + kRate / 50);
    out.l.assign(len, 0.0f); out.r.assign(len, 0.0f);
    if (len == 0) return out;
    const int perBin = (int)(binSec * kRate);
    for (int ear = 0; ear < 2; ear++) {
        std::vector<float>& ir = ear ? out.r : out.l;
        std::mt19937 nrng(seed * 7919 + ear * 104729 + 17);
        std::normal_distribution<float> N(0, 1);
        for (int b = 0; b < AcBands; b++) {
            Biquad f1, f2;
            if (b == 0) { f1 = Biquad::Make(0, 177, 0.7071f); f2 = f1; }
            else if (b == AcBands - 1) { f1 = Biquad::Make(2, 5657, 0.7071f); f2 = f1; }
            else { f1 = Biquad::Make(1, AcBandHz[b], 1.414f); f2 = Biquad::Make(1, AcBandHz[b], 1.414f); }
            for (int n = 0; n < len; n++) {
                float t = (float)(n + start) / perBin - 0.5f;   // bin-centred interpolation of the envelope
                int i0 = std::clamp((int)std::floor(t), 0, bins - 1), i1 = std::min(i0 + 1, bins - 1);
                float fr = std::clamp(t - i0, 0.0f, 1.0f);
                double energy = hist[b][i0] * (1 - fr) + hist[b][i1] * fr;
                float g = (float)std::sqrt(energy / perBin);
                // two passes of the band filter: steeper bands; x1.41 keeps band power (two Q=1.41 passes)
                ir[n] += f2.Run(f1.Run(N(nrng))) * g * (b == 0 || b == AcBands - 1 ? 1.0f : 1.41f);
            }
        }
    }
    return out;
}

// ------------------------------------------------------------------------------------------ HRTF
namespace {
    bool ReadWav16Stereo(const std::string& path, std::vector<float>& l, std::vector<float>& r, int& rate) {
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
        std::vector<unsigned char> b;
        unsigned char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
        fclose(f);
        if (b.size() < 44 || memcmp(b.data(), "RIFF", 4) || memcmp(b.data() + 8, "WAVE", 4)) return false;
        size_t pos = 12; int ch = 0, bits = 0; rate = 0;
        while (pos + 8 <= b.size()) {
            uint32_t sz = b[pos + 4] | b[pos + 5] << 8 | b[pos + 6] << 16 | (uint32_t)b[pos + 7] << 24;
            if (!memcmp(b.data() + pos, "fmt ", 4)) { ch = b[pos + 10] | b[pos + 11] << 8; rate = b[pos + 12] | b[pos + 13] << 8 | b[pos + 14] << 16; bits = b[pos + 22] | b[pos + 23] << 8; }
            else if (!memcmp(b.data() + pos, "data", 4)) {
                if (ch != 2 || bits != 16) return false;
                size_t frames = std::min<size_t>(sz, b.size() - pos - 8) / 4;
                l.resize(frames); r.resize(frames);
                for (size_t i = 0; i < frames; i++) {
                    const unsigned char* s = b.data() + pos + 8 + i * 4;
                    l[i] = (int16_t)(s[0] | s[1] << 8) / 32768.0f; r[i] = (int16_t)(s[2] | s[3] << 8) / 32768.0f;
                }
                return true;
            }
            pos += 8 + sz + (sz & 1);
        }
        return false;
    }

    // windowed-sinc resampling for short impulse responses
    std::vector<float> ResampleIR(const std::vector<float>& x, int from, int to, int taps) {
        std::vector<float> y(taps, 0.0f);
        double ratio = (double)from / to;
        for (int n = 0; n < taps; n++) {
            double t = n * ratio, acc = 0;
            for (int k = (int)t - 16; k <= (int)t + 16; k++) {
                if (k < 0 || k >= (int)x.size()) continue;
                double u = t - k, s = u == 0 ? 1 : std::sin(kPi * u) / (kPi * u), w = 0.5 + 0.5 * std::cos(kPi * u / 17);
                acc += x[k] * s * w;
            }
            y[n] = (float)acc;
        }
        return y;
    }
}

bool Hrtf::Load(const std::string& dir) {
    rings.clear(); count = 0; loaded = false;
    if (!fs::exists(dir)) return false;
    bool swap = false; bool checked = false;
    for (auto& sub : fs::directory_iterator(dir)) {
        if (!sub.is_directory()) continue;
        std::string name = sub.path().filename().string();   // elev-10
        if (name.rfind("elev", 0) != 0) continue;
        Ring ring; ring.el = (float)std::atof(name.c_str() + 4);
        for (auto& e : fs::directory_iterator(sub.path())) {
            std::string fn = e.path().filename().string();   // H-10e035a.wav
            size_t ep = fn.find('e');
            if (fn.empty() || fn[0] != 'H' || ep == std::string::npos) continue;
            std::vector<float> l, r; int rate = 0;
            if (!ReadWav16Stereo(e.path().string(), l, r, rate)) continue;
            Entry en; en.az = (float)std::atof(fn.c_str() + ep + 1);
            en.l = ResampleIR(l, rate, kRate, Taps);
            en.r = ResampleIR(r, rate, kRate, Taps);
            ring.e.push_back(std::move(en));
            count++;
        }
        std::sort(ring.e.begin(), ring.e.end(), [](const Entry& a, const Entry& b) { return a.az < b.az; });
        if (!ring.e.empty()) rings.push_back(std::move(ring));
    }
    std::sort(rings.begin(), rings.end(), [](const Ring& a, const Ring& b) { return a.el < b.el; });
    // the files cover one side; find which channel is the near ear at azimuth 90
    for (auto& ring : rings) if (ring.el == 0) for (auto& en : ring.e) if (en.az == 90) {
        double el2 = 0, er2 = 0; for (int i = 0; i < Taps; i++) { el2 += en.l[i] * en.l[i]; er2 += en.r[i] * en.r[i]; }
        swap = el2 > er2; checked = true;
    }
    if (swap) for (auto& ring : rings) for (auto& en : ring.e) std::swap(en.l, en.r);
    loaded = checked && count > 0;
    return loaded;
}

void Hrtf::Get(float az, float el, float* outL, float* outR) const {
    if (rings.empty()) { std::fill(outL, outL + Taps, 0.0f); std::fill(outR, outR + Taps, 0.0f); outL[0] = outR[0] = 0.7f; return; }
    while (az > 180) az -= 360;
    while (az < -180) az += 360;
    bool left = az < 0; float a = std::fabs(az);
    el = std::clamp(el, rings.front().el, rings.back().el);
    // pick the two elevation rings around el, and the two azimuths around a in each; bilinear blend
    size_t r1 = 0; while (r1 + 1 < rings.size() && rings[r1 + 1].el <= el) r1++;
    size_t r2 = std::min(r1 + 1, rings.size() - 1);
    float fe = (r2 == r1) ? 0 : std::clamp((el - rings[r1].el) / (rings[r2].el - rings[r1].el), 0.0f, 1.0f);
    std::fill(outL, outL + Taps, 0.0f); std::fill(outR, outR + Taps, 0.0f);
    for (int k = 0; k < 2; k++) {
        const Ring& ring = rings[k ? r2 : r1];
        float wr = k ? fe : 1 - fe;
        if (wr <= 0) continue;
        const auto& e = ring.e;
        size_t i1 = 0; while (i1 + 1 < e.size() && e[i1 + 1].az <= a) i1++;
        size_t i2 = std::min(i1 + 1, e.size() - 1);
        float fa = (i2 == i1) ? 0 : std::clamp((a - e[i1].az) / (e[i2].az - e[i1].az), 0.0f, 1.0f);
        for (int j = 0; j < 2; j++) {
            const Entry& en = e[j ? i2 : i1];
            float w = wr * (j ? fa : 1 - fa);
            if (w <= 0) continue;
            const std::vector<float>& nearEar = left ? en.r : en.l;   // mirror for the left side
            const std::vector<float>& farEar = left ? en.l : en.r;
            for (int t = 0; t < Taps; t++) { outL[t] += nearEar[t] * w; outR[t] += farEar[t] * w; }
        }
    }
}

// ------------------------------------------------------------------------------------------ FFT + convolution
void FFT(std::complex<float>* a, int n, bool inverse) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2 * 3.14159265358979323846 / len * (inverse ? 1 : -1);
        std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<double> w(1, 0);
            for (int j = 0; j < len / 2; j++) {
                std::complex<float> wf((float)w.real(), (float)w.imag());
                std::complex<float> u = a[i + j], v = a[i + j + len / 2] * wf;
                a[i + j] = u + v; a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

void Convolver::SetIR(const std::vector<float>& ir) {
    const int N = Block * 2, bins = N / 2 + 1;
    size_t P = (ir.size() + Block - 1) / Block;
    parts.assign(P, std::vector<C>(bins));
    std::vector<C> tmp(N);
    for (size_t p = 0; p < P; p++) {
        std::fill(tmp.begin(), tmp.end(), C(0, 0));
        for (int i = 0; i < Block && p * Block + i < ir.size(); i++) tmp[i] = C(ir[p * Block + i], 0);
        FFT(tmp.data(), N, false);
        std::copy(tmp.begin(), tmp.begin() + bins, parts[p].begin());
    }
    fdl.assign(std::max<size_t>(P, 1), std::vector<C>(bins, C(0, 0)));
    fdlHead = 0;
    inBlock.assign(Block, 0); prevBlock.assign(Block, 0); outBlock.assign(Block, 0);
    fill = 0; outPos = 0;
    work.assign(N, C(0, 0)); acc.assign(bins, C(0, 0));
}

void Convolver::Process(const float* in, float* out, int n) {
    const int N = Block * 2, bins = N / 2 + 1;
    for (int i = 0; i < n; i++) {
        out[i] = parts.empty() ? 0.0f : outBlock[outPos];
        inBlock[fill] = in[i];
        outPos++; fill++;
        if (fill < Block) continue;
        fill = 0; outPos = 0;
        if (parts.empty()) continue;
        for (int k = 0; k < Block; k++) { work[k] = C(prevBlock[k], 0); work[Block + k] = C(inBlock[k], 0); }
        FFT(work.data(), N, false);
        fdlHead = (fdlHead + 1) % fdl.size();
        std::copy(work.begin(), work.begin() + bins, fdl[fdlHead].begin());
        std::fill(acc.begin(), acc.end(), C(0, 0));
        size_t P = parts.size();
        for (size_t p = 0; p < P; p++) {
            const std::vector<C>& X = fdl[(fdlHead + fdl.size() - p) % fdl.size()];
            const std::vector<C>& Hp = parts[p];
            for (int k = 0; k < bins; k++) acc[k] += X[k] * Hp[k];
        }
        for (int k = 0; k < bins; k++) work[k] = acc[k];
        for (int k = bins; k < N; k++) work[k] = std::conj(acc[N - k]);   // real signal: Hermitian spectrum
        FFT(work.data(), N, true);
        for (int k = 0; k < Block; k++) outBlock[k] = work[Block + k].real() / N;
        std::swap(prevBlock, inBlock);
    }
}

} // namespace ic
