#include "Motion.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace ic {

namespace {
    struct V { float x = 0, y = 0, z = 0; };
    V operator+(V a, V b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    V operator-(V a, V b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    V operator*(V a, float s) { return { a.x * s, a.y * s, a.z * s }; }
    float Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    V Cross(V a, V b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    float Len(V a) { return std::sqrt(Dot(a, a)); }
    V Norm(V a, V fallback = { 0, 1, 0 }) { float l = Len(a); return l > 1e-6f ? a * (1 / l) : fallback; }
    struct M { float m[3][3]; };   // columns are the basis vectors
    M Basis(V d, V r) {            // e1 along d, e3 the part of r across d, e2 = e3 x e1
        V e1 = Norm(d), e3 = Norm(r - e1 * Dot(r, e1), { 0, 0, 1 }), e2 = Cross(e3, e1);
        return { { { e1.x, e2.x, e3.x }, { e1.y, e2.y, e3.y }, { e1.z, e2.z, e3.z } } };
    }
    M Mul(const M& a, const M& b) { M r{}; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) r.m[i][j] += a.m[i][k] * b.m[k][j]; return r; }
    M Tr(const M& a) { M r{}; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[i][j] = a.m[j][i]; return r; }
    Quatf ToQuat(const M& a) {
        const float (&m)[3][3] = a.m; Quatf q; float t = m[0][0] + m[1][1] + m[2][2];
        if (t > 0) { float s = std::sqrt(t + 1) * 2; q.w = 0.25f * s; q.x = (m[2][1] - m[1][2]) / s; q.y = (m[0][2] - m[2][0]) / s; q.z = (m[1][0] - m[0][1]) / s; }
        else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) { float s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2; q.w = (m[2][1] - m[1][2]) / s; q.x = 0.25f * s; q.y = (m[0][1] + m[1][0]) / s; q.z = (m[0][2] + m[2][0]) / s; }
        else if (m[1][1] > m[2][2]) { float s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2; q.w = (m[0][2] - m[2][0]) / s; q.x = (m[0][1] + m[1][0]) / s; q.y = 0.25f * s; q.z = (m[1][2] + m[2][1]) / s; }
        else { float s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2; q.w = (m[1][0] - m[0][1]) / s; q.x = (m[0][2] + m[2][0]) / s; q.y = (m[1][2] + m[2][1]) / s; q.z = 0.25f * s; }
        float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); q.x /= n; q.y /= n; q.z /= n; q.w /= n;
        return q;
    }
    std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
}

bool MotionLibrary::Load(const std::string& dir) {
    clips.clear(); data.clear();
    std::ifstream bin(dir + "/cmu.motion", std::ios::binary | std::ios::ate);
    if (!bin) return false;
    size_t n = (size_t)bin.tellg(); bin.seekg(0);
    data.resize(n); bin.read(data.data(), (std::streamsize)n);
    if (n < 20 || memcmp(data.data(), "ICMO", 4) != 0) { data.clear(); return false; }
    uint32_t count, joints; memcpy(&count, &data[8], 4); memcpy(&joints, &data[12], 4); memcpy(&fps, &data[16], 4);
    if (joints != Joints) { data.clear(); return false; }
    clips.resize(count);
    for (uint32_t i = 0; i < count; i++) { uint32_t off, fr; memcpy(&off, &data[20 + i * 8], 4); memcpy(&fr, &data[24 + i * 8], 4); clips[i].offset = off; clips[i].frames = (int)fr; clips[i].seconds = fr / fps; }
    std::ifstream idx(dir + "/index.tsv");
    std::string line; std::getline(idx, line);
    while (std::getline(idx, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> c; size_t a = 0;
        while (true) { size_t b = line.find('\t', a); c.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a)); if (b == std::string::npos) break; a = b + 1; }
        if (c.size() < 8) continue;
        int i = atoi(c[0].c_str()); if (i < 0 || i >= (int)count) continue;
        clips[i].subject = atoi(c[1].c_str()); clips[i].trial = atoi(c[2].c_str());
        clips[i].category = c[5]; clips[i].description = c[6]; clips[i].subjectDescription = c[7];
    }
    return true;
}

const char* MotionLibrary::FramePtr(int clip, int frame) const {
    const Clip& c = clips[clip];
    frame = std::clamp(frame, 0, c.frames - 1);
    return data.data() + c.offset + (size_t)frame * (16 + Joints * 6);
}

MotionLibrary::Frame MotionLibrary::Sample(int clip, float t) const {
    Frame out;
    if (clip < 0 || clip >= (int)clips.size() || clips[clip].frames <= 0) return out;
    float ft = std::clamp(t * fps, 0.0f, (float)(clips[clip].frames - 1));
    int f0 = (int)ft; float u = ft - f0;
    const char* a = FramePtr(clip, f0); const char* b = FramePtr(clip, f0 + 1);
    float ra[4], rb[4]; memcpy(ra, a, 16); memcpy(rb, b, 16);
    out.rootY = ra[0] + (rb[0] - ra[0]) * u; out.heading = ra[1] + (rb[1] - ra[1]) * u;
    out.dx = ra[2] + (rb[2] - ra[2]) * u; out.dz = ra[3] + (rb[3] - ra[3]) * u;
    int16_t ja[Joints * 3], jb[Joints * 3]; memcpy(ja, a + 16, sizeof ja); memcpy(jb, b + 16, sizeof jb);
    for (int j = 0; j < Joints; j++) for (int k = 0; k < 3; k++) out.j[j][k] = (ja[j * 3 + k] + (jb[j * 3 + k] - ja[j * 3 + k]) * u) * 0.001f;
    return out;
}

void MotionLibrary::Retarget(const Frame& f, const Rest& rest, Quatf out[12]) {
    auto P = [&](int j) { return V{ f.j[j][0], f.j[j][1], f.j[j][2] }; };
    auto R0 = [&](int i) { return V{ rest.dir[i][0], rest.dir[i][1], rest.dir[i][2] }; };
    const V zAxis{ 0, 0, 1 };
    // torso frames
    V hipLeft = Norm(P(HipL) - P(HipR), zAxis), shLeft = Norm(P(ShoulderL) - P(ShoulderR), zAxis);
    M W[12];
    {   // pelvis: up from the hips to the lower back, left across the hips, forward = up x left
        V up = Norm(P(LowerBack) - P(Pelvis)); up = Norm(up - hipLeft * Dot(up, hipLeft));
        V fwd = Cross(up, hipLeft);
        W[0] = { { { fwd.x, up.x, hipLeft.x }, { fwd.y, up.y, hipLeft.y }, { fwd.z, up.z, hipLeft.z } } };
    }
    auto Part = [&](int i, V dir, V ref) { W[i] = Mul(Basis(dir, ref), Tr(Basis(R0(i), zAxis))); };
    Part(1, P(LowerBack) - P(Pelvis), Norm(hipLeft + shLeft, zAxis));
    Part(2, P(Neck) - P(LowerBack), shLeft);
    Part(3, P(HeadTop) - P(Neck), shLeft);
    // limbs: the hinge (elbow, knee) axis is the part's left axis; flexion turns the lower part forward (arms)
    // or back (legs) about it. Nearly straight, the hinge plane is undefined, so it leans on the torso's left.
    auto limb = [&](int upper, int lower, int a, int b, int c, bool leg, V torsoLeft) {
        V u = Norm(P(b) - P(a)), l = Norm(P(c) - P(b));
        V hinge = leg ? Cross(l, u) : Cross(u, l);
        V ref = Norm(hinge + torsoLeft * 0.15f, torsoLeft);
        Part(upper, u, ref); Part(lower, l, ref);
    };
    limb(4, 5, ShoulderL, ElbowL, WristL, false, shLeft);
    limb(6, 7, ShoulderR, ElbowR, WristR, false, shLeft);
    limb(8, 9, HipL, KneeL, AnkleL, true, hipLeft);
    limb(10, 11, HipR, KneeR, AnkleR, true, hipLeft);
    static const int parent[12] = { -1, 0, 1, 2, 2, 4, 2, 6, 0, 8, 0, 10 };
    out[0] = ToQuat(W[0]);
    for (int i = 1; i < 12; i++) out[i] = ToQuat(Mul(Tr(W[parent[i]]), W[i]));
}

std::vector<MotionLibrary::Segment> MotionLibrary::FindIdles(const std::vector<int>& list, float length, float guardDrop) const {
    std::vector<Segment> out;
    for (int c : list) {
        if (c < 0 || c >= (int)clips.size()) continue;
        const Clip& cl = clips[c];
        int win = (int)(length * fps), step = (int)(0.5f * fps);
        float lastEnd = -1;
        for (int s = 0; s + win < cl.frames; s += step) {
            if (s / fps < lastEnd) continue;
            float maxHand = 0, maxRoot = 0, minWrist = 9;
            bool ok = true;
            for (int k = s + 1; k < s + win && ok; k++) {
                Frame a = Sample(c, (k - 1) / fps), b = Sample(c, k / fps);
                for (int w : { WristL, WristR }) {
                    float d = std::sqrt((b.j[w][0] - a.j[w][0]) * (b.j[w][0] - a.j[w][0]) + (b.j[w][1] - a.j[w][1]) * (b.j[w][1] - a.j[w][1]) + (b.j[w][2] - a.j[w][2]) * (b.j[w][2] - a.j[w][2])) * fps;
                    maxHand = std::max(maxHand, d); minWrist = std::min(minWrist, b.j[w][1]);
                }
                maxRoot = std::max(maxRoot, std::hypot(b.dx - a.dx, b.dz - a.dz) * fps);
                // a real guard: both fists up near the chin, not reaching out
                for (int w : { WristL, WristR })
                    if (b.j[w][1] < b.j[Neck][1] - guardDrop || b.j[w][0] - b.j[Neck][0] > 0.42f) ok = false;
                // guard up, hands still, feet planted, nothing turning
                if (maxHand > 1.4f || maxRoot > 0.6f || minWrist < 1.1f || std::fabs(b.heading - a.heading) * fps > 1.2f) ok = false;
            }
            if (ok) { out.push_back({ c, s / fps, length }); lastEnd = (s + win) / fps; }
        }
    }
    return out;
}

std::vector<MotionLibrary::Segment> MotionLibrary::FindSegments(const std::vector<int>& list, const Filter& fl) const {
    std::vector<Segment> out;
    for (int c : list) {
        if (c < 0 || c >= (int)clips.size()) continue;
        const Clip& cl = clips[c];
        int win = (int)(fl.length * fps), step = (int)(0.25f * fps);
        float lastEnd = -1;
        for (int s = 0; s + win < cl.frames; s += step) {
            if (s / fps < lastEnd) continue;
            bool ok = true;
            Frame first = Sample(c, s / fps), prev = first, last = first;
            for (int k = s + 1; k < s + win && ok; k++) {
                Frame b = Sample(c, k / fps);
                for (int w : { WristL, WristR }) {
                    float d = std::sqrt((b.j[w][0] - prev.j[w][0]) * (b.j[w][0] - prev.j[w][0]) + (b.j[w][1] - prev.j[w][1]) * (b.j[w][1] - prev.j[w][1]) + (b.j[w][2] - prev.j[w][2]) * (b.j[w][2] - prev.j[w][2])) * fps;
                    if (d > fl.maxHand) ok = false;
                    if (fl.guard && (b.j[w][1] < b.j[Neck][1] - fl.guardDrop || b.j[w][0] - b.j[Neck][0] > 0.42f)) ok = false;
                }
                if (b.rootY < fl.minPelvis || b.rootY > fl.maxPelvis) ok = false;
                if (fl.maxLean < 90) {   // torso lean: pelvis to neck, against upright
                    float lx = b.j[Neck][0] - b.j[Pelvis][0], ly = b.j[Neck][1] - b.j[Pelvis][1], lz = b.j[Neck][2] - b.j[Pelvis][2];
                    float lean = std::acos(std::clamp(ly / std::max(1e-4f, std::sqrt(lx * lx + ly * ly + lz * lz)), -1.0f, 1.0f)) * 57.3f;
                    if (lean > fl.maxLean) ok = false;
                }
                if (std::fabs(b.heading - prev.heading) * fps > fl.maxTurn) ok = false;
                prev = b; last = b;
            }
            if (!ok) continue;
            // travel over the window, in the actor's own facing at the start (dx, dz are in the clip's frame-0 heading)
            float h0 = first.heading, ddx = last.dx - first.dx, ddz = last.dz - first.dz;
            // the heading grows as the actor turns right (toward -left), so forward at h0 is cos h0 * F0 - sin h0 * L0
            float fwd = (ddx * std::cos(h0) - ddz * std::sin(h0)) / fl.length, side = (ddx * std::sin(h0) + ddz * std::cos(h0)) / fl.length;
            float speed = std::fabs(fwd);
            if (speed < fl.minSpeed || std::hypot(fwd, side) > fl.maxSpeed + 0.2f || speed > fl.maxSpeed) continue;
            if (fl.dir != 0 && fwd * fl.dir <= 0) continue;
            if (fl.dir != 0 && std::fabs(side) > speed) continue;   // mostly straight forward or back, not sideways
            out.push_back({ c, s / fps, fl.length }); lastEnd = (s + win) / fps;
        }
    }
    return out;
}

float MotionLibrary::SegmentSpeed(const Segment& s) const {
    Frame a = Sample(s.clip, s.start), b = Sample(s.clip, s.start + s.length);
    float h0 = a.heading, ddx = b.dx - a.dx, ddz = b.dz - a.dz;
    return (ddx * std::cos(h0) - ddz * std::sin(h0)) / std::max(0.1f, s.length);
}

std::vector<int> MotionLibrary::Find(const std::string& word) const {
    std::vector<int> out; std::string w = Lower(word);
    for (int i = 0; i < (int)clips.size(); i++)
        if (clips[i].category == w || Lower(clips[i].description).find(w) != std::string::npos) out.push_back(i);
    return out;
}

} // namespace ic
