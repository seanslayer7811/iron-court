// cmu2motion: converts CMU Graphics Lab mocap (ASF/AMC) trials into the Iron Court
// joint-position motion library (game/assets/motion/cmu.motion, format "ICMO" v1).
//
// Usage: cmu2motion <manifest.tsv> <out.motion> <out_clips.tsv> [<out_subjects.tsv>]
//   manifest.tsv: header line, then rows  subject \t trial \t fps \t asfPath \t amcPath
//   Clips are written in manifest order (clip index = manifest row index of successful rows).
//
// Conventions (see README.txt next to the output):
//   CMU world: y up, right-handed; the skeleton's left side ("l*" bones) is the actor's left.
//   Per frame: L = horizontal unit vector hip_r -> hip_l (actor's left), F = L x up (actor's forward).
//   Joint output = ((p - pelvisGround) . F, p.y, (p - pelvisGround) . L) * scale, in mm.
//   heading_t = unwrapped atan2(F_t . L_0, F_t . F_0)  (positive = turned toward the actor's left).
//   dx,dz = (pelvis_t - pelvis_0) projected on F_0 / L_0, times scale.
//   scale = (1.75 * 0.936) / (bind-pose head_top.y - min(bind toe_l.y, toe_r.y)) per subject (1.75 m stature).
//
// Build: cl /nologo /std:c++17 /O2 /EHsc /MT cmu2motion.cpp
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static const double kPi = 3.14159265358979323846;
static const int kJoints = 21;
static const double kStature = 1.75;          // target standing height (floor to crown), metres
// CMU's 'head' bone ends at roughly eye level, not at the crown. Anthropometric eye height is
// ~0.936 x stature, so the bind-pose head_top joint is placed at 0.936 * 1.75 = 1.638 m above the floor.
static const double kHeadTopFrac = 0.936;
static const double kTargetHeight = kStature * kHeadTopFrac;

struct V3 { double x = 0, y = 0, z = 0; };
static V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
static double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static double len(V3 a) { return std::sqrt(dot(a, a)); }

struct M3 {
    double m[3][3];
    static M3 I() { M3 r{}; r.m[0][0] = r.m[1][1] = r.m[2][2] = 1; return r; }
};
static M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}
static V3 mul(const M3& a, V3 v) {
    return {a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z,
            a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
            a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}
static M3 transpose(const M3& a) {
    M3 r{};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[j][i];
    return r;
}
// Rotation about a principal axis (0=x,1=y,2=z), angle in radians, column-vector convention.
static M3 rot(int axis, double a) {
    M3 r = M3::I();
    double c = std::cos(a), s = std::sin(a);
    int i = (axis + 1) % 3, j = (axis + 2) % 3;
    r.m[i][i] = c; r.m[i][j] = -s; r.m[j][i] = s; r.m[j][j] = c;
    return r;
}
// Euler rotation where axes[0] is applied first: R = R(axes[n-1]) * ... * R(axes[0]).
static M3 euler(const int* axes, const double* angRad, int n) {
    M3 r = M3::I();
    for (int k = 0; k < n; ++k) r = mul(rot(axes[k], angRad[k]), r);
    return r;
}

static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

static bool readFile(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.resize((size_t)n);
    size_t got = n > 0 ? fread(&out[0], 1, (size_t)n, f) : 0;
    fclose(f);
    out.resize(got);
    return true;
}
static std::vector<std::string> splitWs(const std::string& s) {
    std::vector<std::string> t; size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) ++i;
        size_t j = i;
        while (j < s.size() && !isspace((unsigned char)s[j])) ++j;
        if (j > i) t.push_back(s.substr(i, j - i));
        i = j;
    }
    return t;
}
static std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> l; size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find('\n', i);
        if (j == std::string::npos) j = s.size();
        std::string line = s.substr(i, j - i);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        l.push_back(line);
        i = j + 1;
    }
    return l;
}
static int axisIndex(char c) { c = (char)tolower((unsigned char)c); return c == 'x' ? 0 : c == 'y' ? 1 : 2; }

// ---------------------------------------------------------------- ASF
struct Bone {
    std::string name;
    V3 dir; double length = 0;
    M3 C = M3::I(), Cinv = M3::I();
    int dofAxis[3]; int dofCount = 0;  // rotation dofs in listed order
    int parent = -1;                    // -1 = root
};
struct Skeleton {
    double angleScale = kPi / 180.0;
    // root
    int rootOrder[6] = {0, 1, 2, 0, 0, 0}; // [0..2] = root 'axis' order
    int rootRotAxes[3]; int rootRotIdx[3]; int rootTransIdx[3];
    M3 rootC = M3::I(), rootCinv = M3::I();
    V3 rootPos;
    std::vector<Bone> bones;            // topologically sorted (parent before child)
    std::map<std::string, int> byName;
    int jointBone[kJoints];             // bone index whose END gives the joint (-1 = root)
    double scale = 1, bindHeight = 0;
};

static bool parseAsf(const std::string& path, Skeleton& sk, std::string& err) {
    std::string txt;
    if (!readFile(path, txt)) { err = "cannot read " + path; return false; }
    auto lines = splitLines(txt);
    std::string section;
    std::vector<Bone> raw;
    Bone cur; bool inBone = false; bool inLimits = false;
    std::vector<std::pair<std::string, std::vector<std::string>>> hier;
    int rootN = 0;
    for (auto& line : lines) {
        auto t = splitWs(line);
        if (t.empty() || t[0][0] == '#') continue;
        if (t[0][0] == ':') {
            section = lower(t[0]);
            if (section == ":units" || section == ":root" || section == ":bonedata" || section == ":hierarchy") {}
            if (section == ":units" && t.size() > 1) {}
            continue;
        }
        if (section == ":units") {
            if (lower(t[0]) == "angle" && t.size() > 1) sk.angleScale = lower(t[1]) == "deg" ? kPi / 180.0 : 1.0;
        } else if (section == ":root") {
            std::string k = lower(t[0]);
            if (k == "order") {
                rootN = 0;
                int rIdx = 0, tIdx = 0;
                for (size_t i = 1; i < t.size() && rootN < 6; ++i, ++rootN) {
                    std::string o = lower(t[i]);
                    int ax = axisIndex(o[1]);
                    if (o[0] == 't') { sk.rootTransIdx[ax] = rootN; ++tIdx; }
                    else { sk.rootRotAxes[rIdx] = ax; sk.rootRotIdx[rIdx] = rootN; ++rIdx; }
                }
                if (rIdx != 3 || tIdx != 3) { err = "unexpected root order"; return false; }
            } else if (k == "axis") {
                sk.rootC = M3::I(); // set after orientation
                // store axis order in rootOrder[0..2] temporarily
                for (int i = 0; i < 3; ++i) sk.rootOrder[i] = axisIndex(t[1][i]);
            } else if (k == "position" && t.size() >= 4) {
                sk.rootPos = {atof(t[1].c_str()), atof(t[2].c_str()), atof(t[3].c_str())};
            } else if (k == "orientation" && t.size() >= 4) {
                double a[3] = {atof(t[1].c_str()), atof(t[2].c_str()), atof(t[3].c_str())};
                // orientation given as x y z angles; order from 'axis'
                double ang[3]; int ax[3];
                for (int i = 0; i < 3; ++i) { ax[i] = sk.rootOrder[i]; ang[i] = a[ax[i]] * sk.angleScale; }
                sk.rootC = euler(ax, ang, 3);
                sk.rootCinv = transpose(sk.rootC);
            }
        } else if (section == ":bonedata") {
            std::string k = lower(t[0]);
            if (k == "begin") { cur = Bone(); inBone = true; inLimits = false; }
            else if (k == "end") { if (inBone) raw.push_back(cur); inBone = false; }
            else if (!inBone) {}
            else if (k == "name" && t.size() > 1) { cur.name = t[1]; inLimits = false; }
            else if (k == "direction" && t.size() >= 4) { cur.dir = {atof(t[1].c_str()), atof(t[2].c_str()), atof(t[3].c_str())}; inLimits = false; }
            else if (k == "length" && t.size() >= 2) { cur.length = atof(t[1].c_str()); inLimits = false; }
            else if (k == "axis" && t.size() >= 5) {
                double a[3] = {atof(t[1].c_str()), atof(t[2].c_str()), atof(t[3].c_str())};
                int ax[3]; double ang[3];
                for (int i = 0; i < 3; ++i) { ax[i] = axisIndex(t[4][i]); ang[i] = a[ax[i]] * sk.angleScale; }
                cur.C = euler(ax, ang, 3); cur.Cinv = transpose(cur.C);
                inLimits = false;
            } else if (k == "dof") {
                cur.dofCount = 0;
                for (size_t i = 1; i < t.size(); ++i) {
                    std::string d = lower(t[i]);
                    if (d.size() == 2 && d[0] == 'r' && cur.dofCount < 3) cur.dofAxis[cur.dofCount++] = axisIndex(d[1]);
                    else if (d.size() == 2 && d[0] == 't') { err = "translation dofs on bone unsupported"; return false; }
                    else if (d == "l") { err = "length dof unsupported"; return false; }
                }
            } else if (k == "limits") { inLimits = true; }
            (void)inLimits;
        } else if (section == ":hierarchy") {
            std::string k = lower(t[0]);
            if (k == "begin" || k == "end") continue;
            std::vector<std::string> ch(t.begin() + 1, t.end());
            hier.push_back({t[0], ch});
        }
    }
    // Build parent links and topological order.
    std::map<std::string, int> rawIdx;
    for (size_t i = 0; i < raw.size(); ++i) rawIdx[raw[i].name] = (int)i;
    std::map<std::string, std::string> parentOf;
    std::map<std::string, std::vector<std::string>> kids;
    for (auto& h : hier) for (auto& c : h.second) { parentOf[c] = h.first; kids[h.first].push_back(c); }
    std::vector<std::string> stack = {"root"};
    std::vector<std::string> order;
    while (!stack.empty()) {
        std::string n = stack.back(); stack.pop_back();
        if (n != "root") order.push_back(n);
        auto it = kids.find(n);
        if (it != kids.end()) for (auto r = it->second.rbegin(); r != it->second.rend(); ++r) stack.push_back(*r);
    }
    for (auto& n : order) {
        auto it = rawIdx.find(n);
        if (it == rawIdx.end()) { err = "hierarchy bone missing in bonedata: " + n; return false; }
        Bone b = raw[it->second];
        std::string p = parentOf[n];
        b.parent = p == "root" ? -1 : sk.byName.at(p);
        sk.byName[n] = (int)sk.bones.size();
        sk.bones.push_back(b);
    }
    const char* jb[kJoints] = {nullptr, "lhipjoint", "lfemur", "ltibia", "ltoes", "rhipjoint", "rfemur", "rtibia", "rtoes",
                               "lowerback", "thorax", "lowerneck", "head", "lclavicle", "lhumerus", "lradius", "lhand",
                               "rclavicle", "rhumerus", "rradius", "rhand"};
    const char* fb[kJoints] = {nullptr, nullptr, nullptr, nullptr, "lfoot", nullptr, nullptr, nullptr, "rfoot",
                               nullptr, "upperback", nullptr, "upperneck", nullptr, nullptr, nullptr, "lwrist",
                               nullptr, nullptr, nullptr, "rwrist"};
    for (int j = 0; j < kJoints; ++j) {
        sk.jointBone[j] = -1;
        if (!jb[j]) continue;
        auto it = sk.byName.find(jb[j]);
        if (it == sk.byName.end() && fb[j]) it = sk.byName.find(fb[j]);
        if (it == sk.byName.end()) { err = std::string("missing bone ") + jb[j]; return false; }
        sk.jointBone[j] = it->second;
    }
    return true;
}

// Forward kinematics: rootVals[6] in root :order units (translation in ASF length units, rotation in ASF angle units),
// boneVals[b][k] for each bone's dofs (listed order). Writes bone end positions.
static void fk(const Skeleton& sk, const double* rootVals, const std::vector<std::array<double, 3>>& boneVals,
               std::vector<V3>& ends, V3& rootP, std::vector<M3>& W) {
    rootP = sk.rootPos + V3{rootVals[sk.rootTransIdx[0]], rootVals[sk.rootTransIdx[1]], rootVals[sk.rootTransIdx[2]]};
    double ang[3];
    for (int k = 0; k < 3; ++k) ang[k] = rootVals[sk.rootRotIdx[k]] * sk.angleScale;
    M3 Wr = mul(mul(sk.rootC, euler(sk.rootRotAxes, ang, 3)), sk.rootCinv);
    size_t nb = sk.bones.size();
    ends.resize(nb); W.resize(nb);
    for (size_t b = 0; b < nb; ++b) {
        const Bone& bo = sk.bones[b];
        const M3& Wp = bo.parent < 0 ? Wr : W[bo.parent];
        V3 start = bo.parent < 0 ? rootP : ends[bo.parent];
        double a[3];
        for (int k = 0; k < bo.dofCount; ++k) a[k] = boneVals[b][k] * sk.angleScale;
        M3 M = euler(bo.dofAxis, a, bo.dofCount);
        W[b] = mul(mul(mul(Wp, bo.C), M), bo.Cinv);
        ends[b] = start + mul(W[b], bo.dir * bo.length);
    }
}

static void jointsFrom(const Skeleton& sk, const std::vector<V3>& ends, V3 rootP, V3* out) {
    for (int j = 0; j < kJoints; ++j) out[j] = sk.jointBone[j] < 0 ? rootP : ends[sk.jointBone[j]];
}

static bool bindPose(Skeleton& sk) {
    double rv[6] = {0, 0, 0, 0, 0, 0};
    std::vector<std::array<double, 3>> bv(sk.bones.size(), {0, 0, 0});
    std::vector<V3> ends; std::vector<M3> W; V3 rp;
    fk(sk, rv, bv, ends, rp, W);
    V3 J[kJoints]; jointsFrom(sk, ends, rp, J);
    double floorY = std::min(J[4].y, J[8].y);
    sk.bindHeight = J[12].y - floorY;
    if (sk.bindHeight <= 0) return false;
    sk.scale = kTargetHeight / sk.bindHeight;
    return true;
}

// ---------------------------------------------------------------- AMC
struct ClipOut {
    bool ok = false;
    std::string err;
    int frames = 0;
    std::vector<uint8_t> data;
    // stats
    double boneDevMax = 0;  // mm, max over checked rigid segments of (max-min length)
    int boneDevSeg = -1;
    double minFoot = 0, medFoot = 0, pelvis0 = 0, pelvisMed = 0, toeFwd = 0, hipZ = 0, toeFwd0 = 0;
    double endDx = 0, endDz = 0, endHeading = 0, pathLen = 0;
    int srcFrames = 0;
};

static const int kSeg[][2] = {{0, 1}, {1, 2}, {2, 3}, {0, 5}, {5, 6}, {6, 7}, {0, 9}, {10, 11},
                              {10, 13}, {13, 14}, {14, 15}, {10, 17}, {17, 18}, {18, 19}};
static const int kSegCount = (int)(sizeof(kSeg) / sizeof(kSeg[0]));

template <class T> static void put(std::vector<uint8_t>& d, T v) {
    size_t n = d.size(); d.resize(n + sizeof(T)); memcpy(&d[n], &v, sizeof(T));
}
static int16_t q(double m) {
    double mm = std::round(m * 1000.0);
    if (mm > 32767) mm = 32767; if (mm < -32768) mm = -32768;
    return (int16_t)mm;
}
static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

static void convertClip(const Skeleton& sk, const std::string& amcPath, int srcFps, ClipOut& co) {
    std::string txt;
    if (!readFile(amcPath, txt)) { co.err = "cannot read amc"; return; }
    size_t nb = sk.bones.size();
    // Parse all frames
    std::vector<std::array<double, 6>> roots;
    std::vector<std::vector<std::array<double, 3>>> bvals;
    const char* p = txt.c_str();
    const char* e = p + txt.size();
    bool started = false;
    while (p < e) {
        const char* ls = p;
        while (p < e && *p != '\n') ++p;
        const char* le = p;
        if (p < e) ++p;
        while (ls < le && (*ls == ' ' || *ls == '\t')) ++ls;
        while (le > ls && (le[-1] == '\r' || le[-1] == ' ' || le[-1] == '\t')) --le;
        if (ls >= le || *ls == '#' || *ls == ':') continue;
        if (isdigit((unsigned char)*ls)) {
            bool allDigits = true;
            for (const char* c = ls; c < le; ++c) if (!isdigit((unsigned char)*c)) { allDigits = false; break; }
            if (allDigits) {
                started = true;
                roots.push_back({0, 0, 0, 0, 0, 0});
                bvals.emplace_back(nb, std::array<double, 3>{0, 0, 0});
                continue;
            }
        }
        if (!started) continue;
        const char* ne = ls;
        while (ne < le && !isspace((unsigned char)*ne)) ++ne;
        std::string name(ls, ne);
        std::string vals(ne, le);
        const char* vp = vals.c_str();
        double v[6]; int n = 0;
        while (n < 6) {
            char* endp;
            double d = strtod(vp, &endp);
            if (endp == vp) break;
            v[n++] = d; vp = endp;
        }
        if (name == "root") {
            for (int k = 0; k < n && k < 6; ++k) roots.back()[k] = v[k];
        } else {
            auto it = sk.byName.find(name);
            if (it == sk.byName.end()) continue;
            int b = it->second;
            for (int k = 0; k < n && k < sk.bones[b].dofCount; ++k) bvals.back()[b][k] = v[k];
        }
    }
    co.srcFrames = (int)roots.size();
    if (roots.empty()) { co.err = "no frames"; return; }
    int step = srcFps >= 120 ? 4 : srcFps >= 60 ? 2 : 1;
    if (srcFps != 120 && srcFps != 60 && srcFps != 30) { co.err = "unsupported fps"; return; }
    int outN = (co.srcFrames + step - 1) / step;
    co.frames = outN;

    std::vector<V3> ends; std::vector<M3> W; V3 rp;
    V3 F0, L0, P0;
    double prevRaw = 0, heading = 0;
    double s = sk.scale;
    std::vector<double> footMins, pelvisYs;
    double segMin[kSegCount], segMax[kSegCount];
    for (int k = 0; k < kSegCount; ++k) { segMin[k] = 1e9; segMax[k] = -1e9; }
    double toeAcc = 0, hipAcc = 0;
    double lastDx = 0, lastDz = 0; double path = 0; V3 prevP;
    co.data.reserve((size_t)outN * (16 + kJoints * 6));
    for (int f = 0; f < outN; ++f) {
        int sf = f * step;
        fk(sk, roots[sf].data(), bvals[sf], ends, rp, W);
        V3 J[kJoints]; jointsFrom(sk, ends, rp, J);
        V3 L = J[1] - J[5]; L.y = 0;
        double ll = len(L);
        if (ll < 1e-9) L = {1, 0, 0}; else L = L * (1.0 / ll);
        V3 F = {-L.z, 0, L.x};  // L x up
        V3 P = J[0];
        if (f == 0) { F0 = F; L0 = L; P0 = P; prevRaw = 0; heading = 0; prevP = P; }
        double raw = std::atan2(dot(F, L0), dot(F, F0));
        if (f > 0) {
            double d = raw - prevRaw;
            while (d > kPi) d -= 2 * kPi;
            while (d < -kPi) d += 2 * kPi;
            heading += d;
        }
        prevRaw = raw;
        V3 D = P - P0; D.y = 0;
        double dx = dot(D, F0) * s, dz = dot(D, L0) * s;
        V3 st = P - prevP; st.y = 0; path += len(st) * s; prevP = P;
        put<float>(co.data, (float)(P.y * s));
        put<float>(co.data, (float)heading);
        put<float>(co.data, (float)dx);
        put<float>(co.data, (float)dz);
        V3 Q[kJoints];  // dequantised output (metres) for stats
        for (int j = 0; j < kJoints; ++j) {
            V3 r = J[j] - V3{P.x, 0, P.z};
            int16_t qx = q(dot(r, F) * s), qy = q(r.y * s), qz = q(dot(r, L) * s);
            put<int16_t>(co.data, qx); put<int16_t>(co.data, qy); put<int16_t>(co.data, qz);
            Q[j] = {qx / 1000.0, qy / 1000.0, qz / 1000.0};
        }
        for (int k = 0; k < kSegCount; ++k) {
            double l = len(Q[kSeg[k][0]] - Q[kSeg[k][1]]);
            segMin[k] = std::min(segMin[k], l); segMax[k] = std::max(segMax[k], l);
        }
        double fm = std::min(std::min(Q[3].y, Q[7].y), std::min(Q[4].y, Q[8].y));
        footMins.push_back(fm);
        pelvisYs.push_back(Q[0].y);
        double tf = 0.5 * ((Q[4].x - Q[3].x) + (Q[8].x - Q[7].x));
        toeAcc += tf; hipAcc += Q[1].z - Q[5].z;
        if (f == 0) { co.pelvis0 = Q[0].y; co.toeFwd0 = tf; }
        lastDx = dx; lastDz = dz;
    }
    for (int k = 0; k < kSegCount; ++k) {
        double dv = (segMax[k] - segMin[k]) * 1000.0;
        if (dv > co.boneDevMax) { co.boneDevMax = dv; co.boneDevSeg = k; }
    }
    co.minFoot = *std::min_element(footMins.begin(), footMins.end());
    co.medFoot = median(footMins);
    co.pelvisMed = median(pelvisYs);
    co.toeFwd = toeAcc / outN; co.hipZ = hipAcc / outN;
    co.endDx = lastDx; co.endDz = lastDz; co.endHeading = heading; co.pathLen = path;
    co.ok = true;
}

// ---------------------------------------------------------------- main
struct Item { int subject, trial, fps; std::string asf, amc; };

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: cmu2motion manifest.tsv out.motion out_clips.tsv [out_subjects.tsv]\n"); return 2; }
    std::string man;
    if (!readFile(argv[1], man)) { fprintf(stderr, "cannot read manifest\n"); return 1; }
    std::vector<Item> items;
    auto lines = splitLines(man);
    for (size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty()) continue;
        std::vector<std::string> c; size_t a = 0;
        while (true) { size_t b = lines[i].find('\t', a); c.push_back(lines[i].substr(a, b == std::string::npos ? std::string::npos : b - a)); if (b == std::string::npos) break; a = b + 1; }
        if (c.size() < 5) continue;
        items.push_back({atoi(c[0].c_str()), atoi(c[1].c_str()), atoi(c[2].c_str()), c[3], c[4]});
    }
    // Skeletons
    std::map<std::string, std::unique_ptr<Skeleton>> skels;
    std::map<std::string, std::string> skelErr;
    for (auto& it : items) {
        if (skels.count(it.asf) || skelErr.count(it.asf)) continue;
        auto sk = std::make_unique<Skeleton>();
        std::string err;
        if (!parseAsf(it.asf, *sk, err) || !bindPose(*sk)) { skelErr[it.asf] = err.empty() ? "bind failed" : err; fprintf(stderr, "ASF %s: %s\n", it.asf.c_str(), skelErr[it.asf].c_str()); continue; }
        skels[it.asf] = std::move(sk);
    }
    std::vector<ClipOut> outs(items.size());
    std::atomic<size_t> next{0};
    std::atomic<int> done{0};
    unsigned nt = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> th;
    for (unsigned t = 0; t < nt; ++t)
        th.emplace_back([&]() {
            for (;;) {
                size_t i = next++;
                if (i >= items.size()) break;
                auto sit = skels.find(items[i].asf);
                if (sit == skels.end()) { outs[i].err = "bad asf"; }
                else convertClip(*sit->second, items[i].amc, items[i].fps, outs[i]);
                int d = ++done;
                if (d % 200 == 0) fprintf(stderr, "%d / %zu\n", d, items.size());
            }
        });
    for (auto& t : th) t.join();

    // Write binary
    std::vector<size_t> okIdx;
    for (size_t i = 0; i < items.size(); ++i) {
        if (outs[i].ok && outs[i].frames > 0) okIdx.push_back(i);
        else fprintf(stderr, "skip %d_%02d: %s\n", items[i].subject, items[i].trial, outs[i].err.c_str());
    }
    FILE* fo = fopen(argv[2], "wb");
    if (!fo) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    uint32_t clipCount = (uint32_t)okIdx.size(), version = 1, jc = kJoints; float fps = 30.0f;
    fwrite("ICMO", 1, 4, fo); fwrite(&version, 4, 1, fo); fwrite(&clipCount, 4, 1, fo); fwrite(&jc, 4, 1, fo); fwrite(&fps, 4, 1, fo);
    uint64_t off = 20 + 8ull * clipCount;
    for (size_t i : okIdx) {
        if (off > 0xFFFFFFFFull) { fprintf(stderr, "file exceeds 4 GB offsets\n"); return 1; }
        uint32_t o = (uint32_t)off, n = (uint32_t)outs[i].frames;
        fwrite(&o, 4, 1, fo); fwrite(&n, 4, 1, fo);
        off += outs[i].data.size();
    }
    for (size_t i : okIdx) fwrite(outs[i].data.data(), 1, outs[i].data.size(), fo);
    fclose(fo);

    FILE* ft = fopen(argv[3], "wb");
    fprintf(ft, "clip\tsubject\ttrial\tsrc_fps\tsrc_frames\tframes\tscale\tbone_dev_mm\tbone_dev_seg\tmin_foot_y\tmed_foot_y\tpelvis_y0\tpelvis_y_med\ttoe_fwd\ttoe_fwd0\thip_dz\tend_dx\tend_dz\tend_heading\tpath_len\n");
    for (size_t c = 0; c < okIdx.size(); ++c) {
        const Item& it = items[okIdx[c]]; const ClipOut& o = outs[okIdx[c]];
        fprintf(ft, "%zu\t%d\t%d\t%d\t%d\t%d\t%.6f\t%.2f\t%d\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t%.3f\t%.3f\t%.4f\t%.3f\n",
                c, it.subject, it.trial, it.fps, o.srcFrames, o.frames, skels[it.asf]->scale, o.boneDevMax, o.boneDevSeg,
                o.minFoot, o.medFoot, o.pelvis0, o.pelvisMed, o.toeFwd, o.toeFwd0, o.hipZ, o.endDx, o.endDz, o.endHeading, o.pathLen);
    }
    fclose(ft);
    if (argc > 4) {
        FILE* fs = fopen(argv[4], "wb");
        fprintf(fs, "asf\tbind_height_units\tscale_m_per_unit\tbind_pelvis_height_m\n");
        for (auto& kv : skels) {
            Skeleton& sk = *kv.second;
            double rv[6] = {0, 0, 0, 0, 0, 0};
            std::vector<std::array<double, 3>> bv(sk.bones.size(), {0, 0, 0});
            std::vector<V3> ends; std::vector<M3> W; V3 rp;
            fk(sk, rv, bv, ends, rp, W);
            V3 J[kJoints]; jointsFrom(sk, ends, rp, J);
            double fl = std::min(J[4].y, J[8].y);
            fprintf(fs, "%s\t%.4f\t%.6f\t%.4f\n", kv.first.c_str(), sk.bindHeight, sk.scale, (J[0].y - fl) * sk.scale);
        }
        fclose(fs);
    }
    fprintf(stderr, "wrote %u clips, %llu bytes\n", clipCount, (unsigned long long)off);
    return 0;
}
