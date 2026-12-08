// Iron Court - converts the CMU Graphics Lab Motion Capture Database (ASF/AMC, mocap.cs.cmu.edu) into
// assets\motion\cmu.motion + index.tsv. "The data used in this project was obtained from mocap.cs.cmu.edu.
// The database was created with funding from NSF EIA-0196217."
//
// usage: mocap_import <manifest.tsv> <descriptions.tsv> <outDir>
//   manifest.tsv:     subject trial fps asf amc     (header line)
//   descriptions.tsv: subject trial fps description subject_description
//
// Forward kinematics follow the Acclaim convention: each bone's world rotation is
//   parent * C * M * C^-1, with C from the ASF "axis" (Euler XYZ: Rz*Ry*Rx) and M from the AMC dofs (rx ry rz, Rz*Ry*Rx);
//   bone end = parent end + world rotation * direction * length.
// Output per frame (30 fps): root height, heading (smoothed over 0.6 s, unwrapped, relative to frame 0), ground
// displacement since frame 0 in the frame-0 heading frame, then 21 joint positions in millimetres in the actor's own
// frame (x forward, y up from the floor, z to the actor's left), relative to the pelvis' ground point.
// Every subject is scaled to 1.75 m standing height (toe to the top of the head in the ASF rest pose).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

struct V3 { double x = 0, y = 0, z = 0; };
static V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
static double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static V3 Norm(V3 a) { double l = std::sqrt(Dot(a, a)); return l > 1e-12 ? a * (1 / l) : V3{ 1, 0, 0 }; }

struct M3 { double m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }; };
static M3 Mul(const M3& a, const M3& b) { M3 r; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { r.m[i][j] = 0; for (int k = 0; k < 3; k++) r.m[i][j] += a.m[i][k] * b.m[k][j]; } return r; }
static V3 Mul(const M3& a, V3 v) { return { a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z, a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z }; }
static M3 T(const M3& a) { M3 r; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[i][j] = a.m[j][i]; return r; }
static M3 Rx(double a) { M3 r; double c = std::cos(a), s = std::sin(a); r.m[1][1] = c; r.m[1][2] = -s; r.m[2][1] = s; r.m[2][2] = c; return r; }
static M3 Ry(double a) { M3 r; double c = std::cos(a), s = std::sin(a); r.m[0][0] = c; r.m[0][2] = s; r.m[2][0] = -s; r.m[2][2] = c; return r; }
static M3 Rz(double a) { M3 r; double c = std::cos(a), s = std::sin(a); r.m[0][0] = c; r.m[0][1] = -s; r.m[1][0] = s; r.m[1][1] = c; return r; }
static M3 EulerXYZ(double x, double y, double z) { return Mul(Rz(z), Mul(Ry(y), Rx(x))); }
static const double Deg = 3.14159265358979323846 / 180.0;

struct Bone {
    std::string name; V3 dir; double length = 0; M3 C, Cinv;
    std::vector<int> dof;   // 0 rx 1 ry 2 rz (3 tx 4 ty 5 tz root only)
    int parent = -1;
};
struct Skeleton { std::vector<Bone> bones; std::map<std::string, int> index; double unit = 1; std::vector<int> rootDof; };

static bool ReadFile(const std::string& path, std::string& out) {
    FILE* f = nullptr; if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.resize((size_t)std::max(0L, n)); size_t got = fread(out.data(), 1, out.size(), f); fclose(f); out.resize(got); return true;
}

static int DofIndex(std::string d) { for (auto& c : d) c = (char)tolower((unsigned char)c); if (d == "rx") return 0; if (d == "ry") return 1; if (d == "rz") return 2; if (d == "tx") return 3; if (d == "ty") return 4; if (d == "tz") return 5; return -1; }

static bool ParseAsf(const std::string& path, Skeleton& sk) {
    std::string text; if (!ReadFile(path, text)) return false;
    std::istringstream in(text); std::string line, section;
    Bone root; root.name = "root"; sk.bones.push_back(root); sk.index["root"] = 0;
    Bone cur; bool inBone = false;
    while (std::getline(in, line)) {
        std::istringstream ls(line); std::string w; if (!(ls >> w)) continue;
        if (w[0] == ':') { section = w; if (w == ":hierarchy") {} continue; }
        if (section == ":units" && w == "length") { ls >> sk.unit; continue; }
        if (section == ":root" && w == "order") { std::string d; while (ls >> d) sk.rootDof.push_back(DofIndex(d)); continue; }
        if (section == ":bonedata") {
            if (w == "begin") { cur = Bone(); inBone = true; continue; }
            if (w == "end" && inBone) { cur.Cinv = T(cur.C); sk.index[cur.name] = (int)sk.bones.size(); sk.bones.push_back(cur); inBone = false; continue; }
            if (w == "name") ls >> cur.name;
            else if (w == "direction") ls >> cur.dir.x >> cur.dir.y >> cur.dir.z;
            else if (w == "length") ls >> cur.length;
            else if (w == "axis") { double a, b, c; ls >> a >> b >> c; cur.C = EulerXYZ(a * Deg, b * Deg, c * Deg); }
            else if (w == "dof") { std::string d; while (ls >> d) cur.dof.push_back(DofIndex(d)); }
            continue;
        }
        if (section == ":hierarchy") {
            if (w == "begin" || w == "end") continue;
            auto pi = sk.index.find(w); if (pi == sk.index.end()) continue;
            std::string child; while (ls >> child) { auto ci = sk.index.find(child); if (ci != sk.index.end()) sk.bones[ci->second].parent = pi->second; }
        }
    }
    return sk.bones.size() > 20;
}

// joint ends in the order of the output format
static const char* kEnds[21] = { "root", "lhipjoint", "lfemur", "ltibia", "ltoes", "rhipjoint", "rfemur", "rtibia", "rtoes",
                                 "lowerback", "thorax", "lowerneck", "head", "lclavicle", "lhumerus", "lradius", "lhand",
                                 "rclavicle", "rhumerus", "rradius", "rhand" };

// forward kinematics of one frame; vals[bone] = up to 6 numbers in the bone's dof order
static void Fk(const Skeleton& sk, const std::vector<std::vector<double>>& vals, std::vector<V3>& end) {
    size_t n = sk.bones.size();
    std::vector<M3> R(n); end.assign(n, V3{});
    // bones are listed parents first in CMU files, but resolve in dependency order to be safe
    std::vector<int> done(n, 0);
    for (int pass = 0; pass < 8; pass++) for (size_t i = 0; i < n; i++) {
        if (done[i]) continue;
        const Bone& b = sk.bones[i];
        if (i == 0) {
            double r[3] = { 0, 0, 0 }; V3 t;
            const auto& v = vals[0];
            for (size_t k = 0; k < sk.rootDof.size() && k < v.size(); k++) {
                int d = sk.rootDof[k];
                if (d >= 0 && d < 3) r[d] = v[k] * Deg; else if (d == 3) t.x = v[k]; else if (d == 4) t.y = v[k]; else if (d == 5) t.z = v[k];
            }
            R[0] = EulerXYZ(r[0], r[1], r[2]); end[0] = t; done[0] = 1; continue;
        }
        if (b.parent < 0 || !done[b.parent]) continue;
        double r[3] = { 0, 0, 0 };
        const auto& v = vals[i];
        for (size_t k = 0; k < b.dof.size() && k < v.size(); k++) if (b.dof[k] >= 0 && b.dof[k] < 3) r[b.dof[k]] = v[k] * Deg;
        R[i] = Mul(R[b.parent], Mul(b.C, Mul(EulerXYZ(r[0], r[1], r[2]), b.Cinv)));
        end[i] = end[b.parent] + Mul(R[i], b.dir) * b.length;
        done[i] = 1;
    }
}

struct Clip { int subject = 0, trial = 0; double fps = 120; std::string asf, amc, desc, subjDesc, category; std::vector<char> data; int frames = 0; std::string error; };

static std::string Category(std::string d) {
    for (auto& c : d) c = (char)tolower((unsigned char)c);
    auto has = [&](std::initializer_list<const char*> ws) { for (auto w : ws) if (d.find(w) != std::string::npos) return true; return false; };
    if (has({ "box" })) return "box";
    if (has({ "kick" })) return "kick";
    if (has({ "punch", "jab", "hook", "uppercut" })) return "punch";
    if (has({ "martial", "karate", "kung", "taekwondo", "fight", "tai chi", "taichi" })) return "martial";
    if (has({ "fall", "collapse", "trip" })) return "fall";
    if (has({ "get up", "getup", "stand up", "rise from", "get on" })) return "getup";
    if (has({ "dance", "salsa", "waltz", "ballet", "tango", "charleston", "swing dancing" })) return "dance";
    if (has({ "jump", "hop", "leap" })) return "jump";
    if (has({ "run", "jog", "sprint" })) return "run";
    if (has({ "walk", "step", "stride", "march", "sneak", "stroll" })) return "walk";
    if (has({ "climb", "ladder" })) return "climb";
    if (has({ "sit", "chair", "stool" })) return "sit";
    if (has({ "basketball", "golf", "soccer", "football", "baseball", "swim", "tennis", "bowling", "frisbee", "hockey", "volleyball", "boxing" })) return "sport";
    if (has({ "idle", "stand", "wait", "pose", "breath", "look around" })) return "idle";
    return "misc";
}

static void Convert(Clip& c) {
    Skeleton sk;
    if (!ParseAsf(c.asf, sk)) { c.error = "asf"; return; }
    int ends[21];
    for (int j = 0; j < 21; j++) {
        auto it = sk.index.find(kEnds[j]);
        if (it == sk.index.end() && j == 4) it = sk.index.find("lfoot");
        if (it == sk.index.end() && j == 8) it = sk.index.find("rfoot");
        if (it == sk.index.end()) { c.error = std::string("bone ") + kEnds[j]; return; }
        ends[j] = it->second;
    }
    // standing height from the rest pose (all rotations zero)
    std::vector<std::vector<double>> zero(sk.bones.size());
    std::vector<V3> rest; Fk(sk, zero, rest);
    // scale by leg length (hip to ankle), matched to the game rig's 0.848 m: the "head" bone of the CMU skeleton
    // ends well short of the crown, so standing height would make everyone about 10% too big
    double leg = std::sqrt(Dot(rest[ends[3]] - rest[ends[1]], rest[ends[3]] - rest[ends[1]]));
    if (leg <= 0) { c.error = "leg"; return; }
    double scale = 0.848 / leg;

    std::string text; if (!ReadFile(c.amc, text)) { c.error = "amc"; return; }
    // frames: a line with just a number, then "bonename v v v" lines
    std::vector<std::vector<std::vector<double>>> frames;
    {
        const char* p = text.data(); const char* e = p + text.size();
        std::vector<std::vector<double>> cur; bool have = false;
        while (p < e) {
            const char* ln = p; while (p < e && *p != '\n') p++; const char* le = p; if (p < e) p++;
            while (ln < le && (*ln == ' ' || *ln == '\t' || *ln == '\r')) ln++;
            if (ln >= le || *ln == '#' || *ln == ':') continue;
            if (*ln >= '0' && *ln <= '9') {   // a frame number
                if (have) frames.push_back(cur);
                cur.assign(sk.bones.size(), {}); have = true; continue;
            }
            const char* ne = ln; while (ne < le && *ne != ' ' && *ne != '\t') ne++;
            std::string name(ln, ne);
            auto it = sk.index.find(name); if (it == sk.index.end() || !have) continue;
            std::vector<double>& v = cur[it->second];
            const char* q = ne;
            while (q < le) { char* stop = nullptr; double x = strtod(q, &stop); if (stop == q) break; v.push_back(x); q = stop; }
        }
        if (have) frames.push_back(cur);
    }
    if (frames.size() < 8) { c.error = "frames"; return; }
    int outN = (int)std::floor((frames.size() - 1) * 30.0 / c.fps) + 1;
    std::vector<std::vector<V3>> pos(outN);
    for (int i = 0; i < outN; i++) {
        size_t src = std::min(frames.size() - 1, (size_t)std::llround(i * c.fps / 30.0));
        std::vector<V3> all; Fk(sk, frames[src], all);
        pos[i].resize(21);
        for (int j = 0; j < 21; j++) pos[i][j] = all[ends[j]] * scale;
    }
    // floor: the low feet over the clip (5th percentile of the lowest toe/ankle), so a jump doesn't lift it
    std::vector<double> lows; for (auto& f : pos) lows.push_back(std::min({ f[4].y, f[8].y, f[3].y - 0.06, f[7].y - 0.06 }));
    std::sort(lows.begin(), lows.end());
    double floorY = lows[lows.size() / 20];
    // heading from the hips: left = hip_l - hip_r on the ground. The CMU coordinate system is mirrored relative to the
    // actors' anatomy (with the l/r bone names, up x left points backwards: toes and walking go the other way), so
    // forward = left x up; the joints expressed on (forward, up, left) then form a correct, unmirrored body.
    std::vector<double> head(outN);
    for (int i = 0; i < outN; i++) {
        V3 L = pos[i][1] - pos[i][5]; L.y = 0; L = Norm(L);
        V3 F = Cross(L, V3{ 0, 1, 0 });
        head[i] = std::atan2(F.z, F.x);
        if (i > 0) { while (head[i] - head[i - 1] > 3.14159265) head[i] -= 6.2831853; while (head[i] - head[i - 1] < -3.14159265) head[i] += 6.2831853; }
    }
    std::vector<double> sm(outN);   // smoothed over 0.6 s: the hips' sway in a stride stays in the pose
    for (int i = 0; i < outN; i++) { double s = 0; int n = 0; for (int k = std::max(0, i - 9); k <= std::min(outN - 1, i + 9); k++) { s += head[k]; n++; } sm[i] = s / n; }
    V3 g0 = pos[0][0]; g0.y = 0;
    V3 F0{ std::cos(sm[0]), 0, std::sin(sm[0]) }, L0 = Cross(V3{ 0, 1, 0 }, F0);
    c.data.reserve((size_t)outN * (16 + 21 * 6));
    auto putf = [&](float f) { const char* b = (const char*)&f; c.data.insert(c.data.end(), b, b + 4); };
    auto puts16 = [&](double v) { int16_t s = (int16_t)std::clamp(std::llround(v * 1000.0), -32767LL, 32767LL); const char* b = (const char*)&s; c.data.insert(c.data.end(), b, b + 2); };
    for (int i = 0; i < outN; i++) {
        V3 F{ std::cos(sm[i]), 0, std::sin(sm[i]) }, L = Cross(V3{ 0, 1, 0 }, F);
        V3 g = pos[i][0]; g.y = 0;
        V3 d = g - g0;
        putf((float)(pos[i][0].y - floorY)); putf((float)(sm[i] - sm[0])); putf((float)Dot(d, F0)); putf((float)Dot(d, L0));
        for (int j = 0; j < 21; j++) {
            V3 r = pos[i][j] - g;
            puts16(Dot(r, F)); puts16(pos[i][j].y - floorY); puts16(Dot(r, L));
        }
    }
    c.frames = outN;
    c.category = Category(c.desc + " " + c.subjDesc);
}

static std::vector<std::vector<std::string>> Tsv(const std::string& path) {
    std::vector<std::vector<std::string>> rows; std::ifstream in(path); std::string line; bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) { first = false; continue; }
        std::vector<std::string> cols; size_t a = 0;
        while (true) { size_t b = line.find('\t', a); cols.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a)); if (b == std::string::npos) break; a = b + 1; }
        rows.push_back(cols);
    }
    return rows;
}

int main(int argc, char** argv) {
    if (argc < 4) { std::printf("usage: mocap_import manifest.tsv descriptions.tsv outDir\n"); return 1; }
    auto man = Tsv(argv[1]), des = Tsv(argv[2]);
    std::map<std::pair<int, int>, std::pair<std::string, std::string>> descs;
    for (auto& r : des) if (r.size() >= 5) descs[{ atoi(r[0].c_str()), atoi(r[1].c_str()) }] = { r[3], r[4] };
    std::vector<Clip> clips;
    for (auto& r : man) {
        if (r.size() < 5) continue;
        Clip c; c.subject = atoi(r[0].c_str()); c.trial = atoi(r[1].c_str()); c.fps = atof(r[2].c_str()); if (c.fps <= 0) c.fps = 120;
        c.asf = r[3]; c.amc = r[4];
        auto it = descs.find({ c.subject, c.trial }); if (it != descs.end()) { c.desc = it->second.first; c.subjDesc = it->second.second; }
        clips.push_back(c);
    }
    std::atomic<size_t> next{ 0 }, done{ 0 };
    std::vector<std::thread> pool;
    unsigned workers = std::max(2u, std::thread::hardware_concurrency());
    for (unsigned w = 0; w < workers; w++) pool.emplace_back([&] {
        for (size_t i; (i = next++) < clips.size();) { Convert(clips[i]); size_t d = ++done; if (d % 200 == 0) std::printf("%zu / %zu\n", d, clips.size()); }
    });
    for (auto& t : pool) t.join();

    std::string outDir = argv[3];
    std::vector<const Clip*> good; for (auto& c : clips) if (c.frames > 0) good.push_back(&c);
    FILE* f = nullptr; if (fopen_s(&f, (outDir + "/cmu.motion").c_str(), "wb") != 0 || !f) { std::printf("cannot write\n"); return 1; }
    uint32_t version = 1, count = (uint32_t)good.size(), joints = 21; float fps = 30;
    fwrite("ICMO", 1, 4, f); fwrite(&version, 4, 1, f); fwrite(&count, 4, 1, f); fwrite(&joints, 4, 1, f); fwrite(&fps, 4, 1, f);
    uint64_t off = 20 + (uint64_t)count * 8;
    for (auto* c : good) { uint32_t o = (uint32_t)off, n = (uint32_t)c->frames; fwrite(&o, 4, 1, f); fwrite(&n, 4, 1, f); off += c->data.size(); }
    for (auto* c : good) fwrite(c->data.data(), 1, c->data.size(), f);
    fclose(f);
    std::ofstream idx(outDir + "/index.tsv", std::ios::binary);
    idx << "clip\tsubject\ttrial\tframes\tseconds\tcategory\tdescription\tsubject_description\n";
    std::map<std::string, int> cats; double secs = 0;
    for (size_t i = 0; i < good.size(); i++) {
        const Clip& c = *good[i];
        char s[32]; std::snprintf(s, sizeof s, "%.1f", c.frames / 30.0);
        idx << i << '\t' << c.subject << '\t' << c.trial << '\t' << c.frames << '\t' << s << '\t' << c.category << '\t' << c.desc << '\t' << c.subjDesc << '\n';
        cats[c.category]++; secs += c.frames / 30.0;
    }
    int failed = 0; for (auto& c : clips) if (c.frames == 0) { failed++; if (failed <= 10) std::printf("failed %02d_%02d: %s\n", c.subject, c.trial, c.error.c_str()); }
    std::printf("clips %zu (failed %d), %.1f hours, %.1f MB\n", good.size(), failed, secs / 3600, off / 1048576.0);
    for (auto& [k, v] : cats) std::printf("  %-8s %d\n", k.c_str(), v);
    return 0;
}
