// Iron Court - anatomical injury model. See Anatomy.h.
#define NOMINMAX
#include "Anatomy.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ic {

namespace {
    Tissue Classify(const std::string& n) {
        auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
        if (has("brain")) return Tissue::Brain;
        if (has("eyeball")) return Tissue::Eye;
        if (has("neurocranium") || has("frontal_bone")) return Tissue::Skull;
        if (has("nasal_bone")) return Tissue::NasalBone;
        if (has("zygomatic")) return Tissue::Cheekbone;
        if (has("maxilla")) return Tissue::Maxilla;
        if (has("mandible")) return Tissue::Jaw;
        if (has("rib")) return Tissue::Rib;
        if (has("sternum")) return Tissue::Sternum;
        if (has("clavicle")) return Tissue::Clavicle;
        if (has("vertebral")) return Tissue::Spine;
        if (has("hip_bone")) return Tissue::Pelvis;
        if (has("femur")) return Tissue::Femur;
        if (has("tibia")) return Tissue::Tibia;
        if (has("fibula")) return Tissue::Fibula;
        if (has("humerus")) return Tissue::Humerus;
        if (has("radius") || has("ulna")) return Tissue::Forearm;
        if (has("heart")) return Tissue::Heart;
        if (has("lung")) return Tissue::Lung;
        if (has("liver") || has("gallbladder")) return Tissue::Liver;
        if (has("spleen")) return Tissue::Spleen;
        if (has("kidney")) return Tissue::Kidney;
        if (has("stomach") || has("pancreas")) return Tissue::Stomach;
        if (has("intestine")) return Tissue::Intestine;
        if (has("bladder")) return Tissue::Bladder;
        if (has("aorta") || has("vena_cava")) return Tissue::Vessel;
        if (has("trachea") || has("esophagus")) return Tissue::Airway;
        if (has("diaphragm")) return Tissue::Diaphragm;
        if (has("skin")) return Tissue::Skin;
        return Tissue::Other;
    }

    // ray (origin o, unit dir d) against an oriented box grown by r: entry/exit distances
    bool RayBox(const AnatomyPart& p, const float o[3], const float d[3], float r, float& tIn, float& tOut) {
        tIn = -1e9f; tOut = 1e9f;
        for (int a = 0; a < 3; a++) {
            const float* ax = p.axis[a];
            float oc = (o[0] - p.c[0]) * ax[0] + (o[1] - p.c[1]) * ax[1] + (o[2] - p.c[2]) * ax[2];
            float dd = d[0] * ax[0] + d[1] * ax[1] + d[2] * ax[2];
            float h = p.half[a] + r;
            if (std::fabs(dd) < 1e-6f) { if (oc < -h || oc > h) return false; continue; }
            float t1 = (-h - oc) / dd, t2 = (h - oc) / dd;
            if (t1 > t2) std::swap(t1, t2);
            tIn = std::max(tIn, t1); tOut = std::min(tOut, t2);
            if (tIn > tOut) return false;
        }
        return tOut > 0;
    }
}

bool Anatomy::Load(const std::string& path) {
    parts.clear();
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char name[128], kind[32]; int region; float v[18]; float vol; int tris;
        int n = sscanf_s(line, "%127s %31s %d %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %d",
            name, (unsigned)sizeof name, kind, (unsigned)sizeof kind, &region,
            &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &vol, &tris);
        if (n < 20) continue;
        AnatomyPart p;
        p.name = name; p.bone = !strcmp(kind, "bone"); p.region = (HitRegion)std::clamp(region, 0, 3);
        p.tissue = Classify(p.name);
        for (int i = 0; i < 3; i++) p.c[i] = v[i];
        for (int a = 0; a < 3; a++) for (int i = 0; i < 3; i++) p.axis[a][i] = v[3 + a * 3 + i];
        for (int a = 0; a < 3; a++) p.half[a] = v[12 + a];
        p.volumeMl = vol;
        parts.push_back(p);
    }
    fclose(f);

    // the real shapes (simplified) for accurate hit tests
    std::string col = path.substr(0, path.find_last_of("/\\") + 1) + "collision.txt";
    if (fopen_s(&f, col.c_str(), "rb") == 0 && f) {
        AnatomyPart* cur = nullptr; int nv = 0, nt = 0;
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#') continue;
            if (!strncmp(line, "part ", 5)) {
                char name[128];
                if (sscanf_s(line + 5, "%127s %d %d", name, (unsigned)sizeof name, &nv, &nt) != 3) { cur = nullptr; continue; }
                int idx = Find(name);
                cur = idx >= 0 ? &parts[idx] : nullptr;
                if (cur) { cur->mv.clear(); cur->mt.clear(); cur->mv.reserve(nv * 3); cur->mt.reserve(nt * 3); }
                continue;
            }
            if (!cur) continue;
            if ((int)cur->mv.size() < nv * 3) { float x, y, z; if (sscanf_s(line, "%f %f %f", &x, &y, &z) == 3) { cur->mv.push_back(x); cur->mv.push_back(y); cur->mv.push_back(z); } }
            else { unsigned a, b, c; if (sscanf_s(line, "%u %u %u", &a, &b, &c) == 3) { cur->mt.push_back(a); cur->mt.push_back(b); cur->mt.push_back(c); } }
        }
        fclose(f);
    }
    return !parts.empty();
}

// nearest intersection of a ray with a part's mesh (either side of the triangles), or -1
static float RayMesh(const AnatomyPart& p, const float o[3], const float d[3]) {
    float best = 1e9f;
    const float* v = p.mv.data();
    for (size_t t = 0; t + 2 < p.mt.size(); t += 3) {
        const float* a = v + p.mt[t] * 3; const float* b = v + p.mt[t + 1] * 3; const float* c = v + p.mt[t + 2] * 3;
        float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        float pv[3] = { d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0] };
        float det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
        if (std::fabs(det) < 1e-12f) continue;
        float inv = 1 / det;
        float tv[3] = { o[0] - a[0], o[1] - a[1], o[2] - a[2] };
        float u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
        if (u < 0 || u > 1) continue;
        float qv[3] = { tv[1] * e1[2] - tv[2] * e1[1], tv[2] * e1[0] - tv[0] * e1[2], tv[0] * e1[1] - tv[1] * e1[0] };
        float w = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * inv;
        if (w < 0 || u + w > 1) continue;
        float tt = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
        if (tt > 0 && tt < best) best = tt;
    }
    return best < 1e9f ? best : -1;
}

int Anatomy::Find(const std::string& n) const {
    for (size_t i = 0; i < parts.size(); i++) if (parts[i].name == n) return (int)i;
    return -1;
}

// Typical adult tolerances for a focused blunt impact (N). Sources: Nahum & Melvin, Accidental Injury;
// Yoganandan (thorax, rib, sternum); Allsop (facial bones); Kroell (chest); Viano (abdominal organs).
float Anatomy::FractureForce(Tissue t) {
    switch (t) {
    case Tissue::NasalBone: return 650;
    case Tissue::Maxilla:   return 1800;
    case Tissue::Cheekbone: return 1500;
    case Tissue::Jaw:       return 2500;
    case Tissue::Skull:     return 4500;
    case Tissue::Clavicle:  return 2000;
    case Tissue::Rib:       return 2800;
    case Tissue::Sternum:   return 4500;
    case Tissue::Forearm:   return 3000;
    case Tissue::Fibula:    return 3000;
    case Tissue::Humerus:   return 4500;
    case Tissue::Tibia:     return 5000;
    case Tissue::Femur:     return 7500;
    case Tissue::Pelvis:    return 7000;
    case Tissue::Spine:     return 6000;
    default:                return 1e9f;
    }
}

float Anatomy::InjuryForce(Tissue t) {
    switch (t) {
    case Tissue::Eye:       return 400;    // periorbital contusion ("black eye")
    case Tissue::Stomach:   return 1500;   // solar plexus: winded
    case Tissue::Liver:     return 2200;   // liver shot
    case Tissue::Spleen:    return 2500;
    case Tissue::Kidney:    return 2800;
    case Tissue::Intestine: return 3000;
    case Tissue::Bladder:   return 2500;
    case Tissue::Lung:      return 3000;   // pulmonary contusion
    case Tissue::Heart:     return 3800;   // cardiac contusion
    case Tissue::Diaphragm: return 3500;
    case Tissue::Airway:    return 2000;
    default:                return 1e9f;
    }
}

const char* Anatomy::TissueName(Tissue t) {
    static const char* n[] = { "brain", "eye", "skull", "nose", "cheekbone", "upper jaw", "jaw", "rib", "sternum", "collarbone",
        "spine", "pelvis", "thigh bone", "shin bone", "fibula", "upper arm bone", "forearm", "heart", "lung", "liver", "spleen",
        "kidney", "stomach", "intestine", "bladder", "blood vessel", "windpipe", "diaphragm", "skin", "tissue" };
    return n[(int)t];
}

std::string Injury::Describe(const Anatomy& a) const {
    std::string part = a.parts[this->part].name;
    for (char& ch : part) if (ch == '_') ch = ' ';
    switch (type) {
    case Fracture: return "fractured " + part;
    case Laceration: return "lacerated " + part;
    case Rupture: return "ruptured " + part;
    case Concussion: return "concussion";
    case Commotio: return "heart shock";
    default: return "bruised " + part;
    }
}

std::vector<Injury> Anatomy::Strike(std::vector<PartState>& st, const float o[3], const float d[3], float F, float radius, float headMass) const {
    std::vector<Injury> out;
    if (st.size() != parts.size()) st.assign(parts.size(), {});
    struct Hit { int i; float tIn, tOut; float coverage; };
    std::vector<Hit> hits;
    // the striking surface (fist, shin) as a bundle of 7 parallel rays across its width
    float u[3], w[3];
    { float ax[3] = { std::fabs(d[1]) < 0.9f ? 0.0f : 1.0f, std::fabs(d[1]) < 0.9f ? 1.0f : 0.0f, 0 };
      u[0] = d[1] * ax[2] - d[2] * ax[1]; u[1] = d[2] * ax[0] - d[0] * ax[2]; u[2] = d[0] * ax[1] - d[1] * ax[0];
      float l = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]); for (float& x : u) x /= l;
      w[0] = d[1] * u[2] - d[2] * u[1]; w[1] = d[2] * u[0] - d[0] * u[2]; w[2] = d[0] * u[1] - d[1] * u[0]; }
    float rays[7][3];
    for (int k = 0; k < 7; k++) {
        float a = k == 0 ? 0 : (k - 1) * 1.0472f, r = k == 0 ? 0 : radius * 0.6f;
        for (int j = 0; j < 3; j++) rays[k][j] = o[j] + (u[j] * std::cos(a) + w[j] * std::sin(a)) * r;
    }
    for (size_t i = 0; i < parts.size(); i++) {
        const AnatomyPart& p = parts[i];
        if (p.tissue == Tissue::Skin || p.tissue == Tissue::Other) continue;
        float tIn, tOut;
        if (!RayBox(p, o, d, radius, tIn, tOut)) continue;     // cheap cull with the box
        if (p.mt.empty()) { hits.push_back({ (int)i, std::max(0.0f, tIn), tOut, 1.0f }); continue; }
        int got = 0; float first = 1e9f;
        for (auto& ro : rays) { float t = RayMesh(p, ro, d); if (t >= 0) { got++; first = std::min(first, t); } }
        if (got) hits.push_back({ (int)i, first, tOut, got / 7.0f });
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.tIn < b.tIn; });

    // force carried inward: soft tissue spreads the load with depth, bones shield what is behind them
    float shield = 1.0f;
    bool headHit = false;
    // the skin lies a little in front of the first thing the strike reaches (thin over the face,
    // thicker muscle and fat over the trunk and legs); depth is measured from there
    float surface = 0;
    if (!hits.empty()) {
        HitRegion r0 = parts[hits[0].i].region;
        float soft = r0 == HitRegion::Head ? 0.008f : r0 == HitRegion::Body ? 0.025f : 0.03f;
        surface = hits[0].tIn - soft;
    }
    for (const Hit& h : hits) {
        const AnatomyPart& p = parts[h.i];
        PartState& s = st[h.i];
        float depth = std::max(0.0f, h.tIn - surface);
        // whatever the fist meets first (nose, cheekbone, a rib) takes the load concentrated;
        // deeper structures only partly under the fist share it
        float share = depth < 0.015f ? 1.0f : 0.4f + 0.6f * h.coverage;
        float atPart = F * shield * std::exp(-depth / 0.09f) * share;
        if (atPart < 50) continue;
        if (p.region == HitRegion::Head) headHit = true;
        float sev = 0;
        if (p.bone) {
            float tol = FractureForce(p.tissue) * (1.0f - 0.3f * std::min(1.0f, s.damage));   // repeated blows weaken (micro-cracks)
            s.damage += atPart / tol * 0.2f;
            if (!s.fractured && atPart >= tol) {
                s.fractured = true; sev = std::min(1.0f, atPart / tol - 0.5f);
                out.push_back({ Injury::Fracture, h.i, atPart, sev });
            }
            shield *= s.fractured ? 0.85f : 0.55f;   // an intact bone takes much of the blow
        } else if (p.tissue == Tissue::Brain) {
            // concussion follows head acceleration, not force on the brain itself (~50 % risk near 85 g)
            float g = F / headMass / 9.81f;
            float risk = 1.0f / (1.0f + std::exp(-(g - 85.0f) / 12.0f));
            s.damage += risk * 0.5f;
            if (risk > 0.5f) out.push_back({ Injury::Concussion, h.i, atPart, std::min(1.0f, risk) });
        } else {
            float tol = InjuryForce(p.tissue);
            if (atPart >= tol * 0.5f) {
                sev = std::min(1.0f, atPart / tol);
                s.damage += sev * 0.4f;
                bool solid = p.tissue == Tissue::Liver || p.tissue == Tissue::Spleen || p.tissue == Tissue::Kidney;
                if (solid && atPart >= tol * 1.4f && !s.lacerated) { s.lacerated = true; out.push_back({ Injury::Laceration, h.i, atPart, sev }); }
                else if (p.tissue == Tissue::Heart && atPart >= tol) out.push_back({ Injury::Commotio, h.i, atPart, sev });
                else if (atPart >= tol) out.push_back({ Injury::Contusion, h.i, atPart, sev });
            }
            shield *= 0.9f;
        }
    }
    (void)headHit;
    return out;
}

} // namespace ic
