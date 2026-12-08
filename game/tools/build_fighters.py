"""Iron Court - builds the realistic fighter models from MakeHuman data (all CC0).

    python -I tools/build_fighters.py <makehuman source dir> <game assets dir>

Source dir: base.obj, default.mhskel, default_weights.mhw, targets/*.target, system_assets.zip
(downloaded from the MakeHuman repositories; see docs/RIG.md). Nothing here is a scan of a real
person: MakeHuman bodies and faces are synthetic, made by blending averaged shape targets.

For each fighter:
  1. shape the base mesh with MakeHuman's macro targets (gender, muscle, weight, ethnic mix)
  2. build MakeHuman's 163-bone skeleton from its joint vertex groups, with its skin weights
  3. close the hands into fists (finger bones posed, linear blend skinning)
  4. retarget onto the game's physics rig (assets/anatomy/rig.txt, measured on a real skeleton):
     every bone is moved, turned and stretched so its joints land exactly on the ragdoll's joints,
     and the skin follows by linear blend skinning - the mesh's rest pose IS the ragdoll's rest pose
  5. one Catmull-Clark subdivision of the body for smooth silhouettes
  6. per-vertex ragdoll part weights (12 physics bodies; the game skins the mesh to the live ragdoll),
     body region for damage, dominant part id for future dismemberment, and painted clothing masks
     (fight shorts, sports top, hand wraps)
  7. hair, eyebrows, eyelashes and eyes fitted from MakeHuman proxies and skinned the same way
Output: assets/fighters/<name>/model.icfm + textures.
"""
import json, math, os, shutil, struct, sys, zipfile
import numpy as np

SRC, ASSETS = sys.argv[1], sys.argv[2]
OUT = os.path.join(ASSETS, "fighters")

FIGHTERS = [
    # name, gender (1 man, 0 woman), muscle, weight, ethnic mix, skin, hair, eyebrows, clothing
    # age 0.5 = 25, 0.56 = about 32
    dict(name="kaito", gender=1.0, age=0.57, muscle=0.85, weight=0.42, ethnic=dict(asian=0.65, caucasian=0.35),
         skin="young_asian_male", hair="short02", brows="eyebrow001", top=False,
         cloth=(150, 20, 26), wraps=(235, 232, 225)),
    dict(name="vex", gender=0.0, age=0.55, muscle=0.80, weight=0.40, ethnic=dict(african=0.55, caucasian=0.45),
         skin="young_african_female", hair="ponytail01", brows="eyebrow009", top=True,
         cloth=(26, 56, 150), wraps=(30, 30, 34)),
]

PARTS = ["pelvis", "abdomen", "chest", "head", "upperarm_l", "forearm_l", "upperarm_r", "forearm_r", "thigh_l", "shin_l", "thigh_r", "shin_r"]
REGION = {0: 1, 1: 1, 2: 1, 3: 0, 4: 3, 5: 3, 6: 3, 7: 3, 8: 2, 9: 2, 10: 2, 11: 2}   # HitRegion: head 0, body 1, legs 2, limb 3


def part_of(bone):
    s = "l" if bone.endswith(".L") else "r" if bone.endswith(".R") else ""
    b = bone.split(".")[0]
    if b in ("root", "pelvis", "spine05"): return 0
    if b in ("spine04", "spine03"): return 1
    if b in ("spine02", "spine01", "clavicle", "shoulder01", "breast"): return 2
    if b.startswith(("upperarm",)): return 4 if s == "l" else 6
    if b.startswith(("lowerarm", "wrist", "metacarpal", "finger")): return 5 if s == "l" else 7
    if b.startswith("upperleg"): return 8 if s == "l" else 10
    if b.startswith(("lowerleg", "foot", "toe")): return 9 if s == "l" else 11
    return 3   # neck, head, face, eyes, tongue, jaw


# ------------------------------------------------------------------------------------------ reading
def read_obj(path_or_lines):
    lines = path_or_lines if isinstance(path_or_lines, list) else open(path_or_lines, encoding="utf8", errors="replace").read().splitlines()
    V, VT, faces, group = [], [], [], ""
    for ln in lines:
        p = ln.split()
        if not p: continue
        if p[0] == "v": V.append([float(x) for x in p[1:4]])
        elif p[0] == "vt": VT.append([float(x) for x in p[1:3]])
        elif p[0] == "g": group = p[1] if len(p) > 1 else ""
        elif p[0] == "f":
            vs, ts = [], []
            for c in p[1:]:
                q = c.split("/")
                vs.append(int(q[0]) - 1); ts.append(int(q[1]) - 1 if len(q) > 1 and q[1] else -1)
            faces.append((group, vs, ts))
    return np.array(V, dtype=np.float64), np.array(VT, dtype=np.float64), faces


def read_target(path):
    idx, off = [], []
    for ln in open(path, encoding="utf8", errors="replace"):
        if ln.startswith("#") or not ln.strip(): continue
        p = ln.split()
        idx.append(int(p[0])); off.append([float(p[1]), float(p[2]), float(p[3])])
    return np.array(idx, dtype=np.int64), np.array(off)


def macro_targets(f):
    def three(v, lo, hi):
        if v < 0.5: return {lo: (0.5 - v) * 2, "average": 1 - (0.5 - v) * 2}
        return {hi: (v - 0.5) * 2, "average": 1 - (v - 0.5) * 2}
    # age: MakeHuman 0.5 = 25 years, 1.0 = 90 years; between them young and old targets blend
    old = max(0.0, (f.get("age", 0.5) - 0.5) * 2)
    out = []
    for g, gw in (("male", f["gender"]), ("female", 1 - f["gender"])):
        if gw <= 0: continue
        for a, aw in (("young", 1 - old), ("old", old)):
            if aw <= 0: continue
            for m, mw in three(f["muscle"], "min", "max").items():
                for w, ww in three(f["weight"], "min", "max").items():
                    out.append((f"universal-{g}-{a}-{m}muscle-{w}weight", gw * aw * mw * ww))
            for e, ew in f["ethnic"].items(): out.append((f"{e}-{g}-{a}", gw * aw * ew))
    return out


# ------------------------------------------------------------------------------------------ math
def rot_between(a, b):
    a = a / np.linalg.norm(a); b = b / np.linalg.norm(b)
    v = np.cross(a, b); c = float(np.dot(a, b))
    if c < -0.999999:
        axis = np.cross(a, [1, 0, 0]); axis = axis if np.linalg.norm(axis) > 1e-6 else np.cross(a, [0, 1, 0])
        return axis_angle(axis / np.linalg.norm(axis), math.pi)
    vx = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + vx + vx @ vx * (1 / (1 + c))


def axis_angle(axis, ang):
    axis = axis / np.linalg.norm(axis); x, y, z = axis; c, s = math.cos(ang), math.sin(ang); C = 1 - c
    return np.array([[c + x * x * C, x * y * C - z * s, x * z * C + y * s], [y * x * C + z * s, c + y * y * C, y * z * C - x * s], [z * x * C - y * s, z * y * C + x * s, c + z * z * C]])


def affine(R, origin, target):   # 4x4: p -> target + R (p - origin)
    M = np.eye(4); M[:3, :3] = R; M[:3, 3] = target - R @ origin
    return M


def lbs(P, W, mats):   # P (n,3), W: list of (idx array, bone index array, weight array) as dense (n, k)
    out = np.zeros_like(P)
    Ph = np.hstack([P, np.ones((len(P), 1))])
    for b, M in mats.items():
        w = W[:, b]
        nz = w > 0
        if not nz.any(): continue
        out[nz] += (Ph[nz] @ M.T)[:, :3] * w[nz, None]
    return out


# ------------------------------------------------------------------------------------------ Catmull-Clark
def catmull_clark(P, attrs, faces, uvs):
    """P (n,3) positions, attrs (n,k) linear per-vertex data, faces: list of vertex index lists,
    uvs: list of per-corner uv lists. Returns new P, attrs, quads (vertex index), quad uvs."""
    n = len(P)
    edge_faces, edge_id = {}, {}
    for fi, f in enumerate(faces):
        for i in range(len(f)):
            e = (min(f[i], f[(i + 1) % len(f)]), max(f[i], f[(i + 1) % len(f)]))
            edge_faces.setdefault(e, []).append(fi)
    fp = np.array([P[f].mean(axis=0) for f in faces])
    fa = np.array([attrs[f].mean(axis=0) for f in faces])
    edges = list(edge_faces.keys())
    for i, e in enumerate(edges): edge_id[e] = i
    ep = np.zeros((len(edges), 3)); ea = np.zeros((len(edges), attrs.shape[1]))
    boundary = np.zeros(n, dtype=bool)
    for i, e in enumerate(edges):
        fs = edge_faces[e]
        mid = (P[e[0]] + P[e[1]]) / 2
        ep[i] = (P[e[0]] + P[e[1]] + fp[fs[0]] + fp[fs[1]]) / 4 if len(fs) == 2 else mid
        ea[i] = (attrs[e[0]] + attrs[e[1]]) / 2
        if len(fs) != 2: boundary[e[0]] = boundary[e[1]] = True
    vf = [[] for _ in range(n)]; ve = [[] for _ in range(n)]
    for fi, f in enumerate(faces):
        for v in f: vf[v].append(fi)
    for e in edges: ve[e[0]].append(e); ve[e[1]].append(e)
    NP = P.copy()
    for v in range(n):
        if not vf[v]: continue
        if boundary[v]:
            bn = [e[0] if e[1] == v else e[1] for e in ve[v] if len(edge_faces[e]) != 2]
            if len(bn) == 2: NP[v] = 0.75 * P[v] + 0.125 * (P[bn[0]] + P[bn[1]])
            continue
        k = len(vf[v]); Q = fp[vf[v]].mean(axis=0)
        Rm = np.mean([(P[e[0]] + P[e[1]]) / 2 for e in ve[v]], axis=0)
        NP[v] = (Q + 2 * Rm + (k - 3) * P[v]) / k
    nf, ne = len(faces), len(edges)
    allP = np.vstack([NP, ep, fp]); allA = np.vstack([attrs, ea, fa])
    quads, quv = [], []
    for fi, f in enumerate(faces):
        m = len(f); uv = uvs[fi]; fuv = np.mean(uv, axis=0)
        for i in range(m):
            a, b, pz = f[i], f[(i + 1) % m], f[(i - 1) % m]
            e_next = n + edge_id[(min(a, b), max(a, b))]; e_prev = n + edge_id[(min(a, pz), max(a, pz))]
            quads.append([a, e_next, n + ne + fi, e_prev])
            quv.append([uv[i], (uv[i] + uv[(i + 1) % m]) / 2, fuv, (uv[i] + uv[(i - 1) % m]) / 2])
    return allP, allA, quads, quv


# ------------------------------------------------------------------------------------------ build
def main():
    V0, VT, faces = read_obj(os.path.join(SRC, "base.obj"))
    skel = json.load(open(os.path.join(SRC, "default.mhskel")))
    wfile = json.load(open(os.path.join(SRC, "default_weights.mhw")))["weights"]
    bones = list(skel["bones"].keys())
    bidx = {b: i for i, b in enumerate(bones)}
    body = [(vs, ts) for g, vs, ts in faces if g == "body"]
    print(f"base mesh {len(V0)} verts, body {len(body)} faces, skeleton {len(bones)} bones, weights for {len(wfile)} bones")
    W = np.zeros((len(V0), len(bones)))
    for b, lst in wfile.items():
        if b not in bidx: continue
        for vi, w in lst: W[vi, bidx[b]] += w
    s = W.sum(axis=1); W[s > 0] /= s[s > 0, None]
    rig = {}
    for ln in open(os.path.join(ASSETS, "anatomy", "rig.txt")):
        if ln.startswith("#") or not ln.strip(): continue
        p = ln.split(); rig[p[0]] = np.array([float(p[2]), float(p[3]), float(p[4])])
    zf = zipfile.ZipFile(os.path.join(SRC, "system_assets.zip"))
    def zread(suffix):
        hits = [n for n in zf.namelist() if n.endswith(suffix)]
        return zf.read(hits[0]) if hits else None

    for F in FIGHTERS:
        print(f"\n== {F['name']}")
        V = V0.copy()
        for name, w in macro_targets(F):
            if w <= 1e-4: continue
            path = os.path.join(SRC, "targets", name + ".target")
            if not os.path.exists(path): print("  missing target", name); continue
            ii, off = read_target(path)
            if len(ii): V[ii] += off * w
        # MakeHuman space (left +x, up +y, forward +z, decimetres) -> game fighter space (forward +x, up +y, left +z, metres)
        def to_game(A): return np.stack([A[:, 2], A[:, 1], A[:, 0]], axis=1) * 0.1
        G = to_game(V)
        joint = {j: G[np.array(vs)].mean(axis=0) for j, vs in skel["joints"].items()}
        head = {b: joint[skel["bones"][b]["head"]] for b in bones}
        tail = {b: joint[skel["bones"][b]["tail"]] for b in bones}
        parent = {b: skel["bones"][b]["parent"] for b in bones}
        print(f"  hand.L at z {head['wrist.L'][2]:+.3f} (left must be +z), crown {tail['head'][1]:.3f}, feet {G[:, 1].min():.3f}")

        # 3. fists: curl finger bones toward the palm (proximal 80, middle 95, distal 65 degrees; thumb tucked)
        mats = {}
        for side in ("L", "R"):
            idx_dir = tail[f"finger2-1.{side}"] - head[f"finger2-1.{side}"]
            idx_dir /= np.linalg.norm(idx_dir)
            # MakeHuman's A pose has the palms facing down: the palm side is "down", square to the fingers
            palm = np.array([0.0, -1.0, 0.0]) - np.dot([0.0, -1.0, 0.0], idx_dir) * idx_dir
            palm /= np.linalg.norm(palm)
            for f_ in range(1, 6):
                angs = (25, 30, 35) if f_ == 1 else (80, 95, 65)
                world = np.eye(4)
                for seg in range(1, 4):
                    b = f"finger{f_}-{seg}.{side}"
                    if b not in bidx: continue
                    h = (world @ np.append(head[b], 1))[:3]; t = (world @ np.append(tail[b], 1))[:3]
                    d = (t - h) / np.linalg.norm(t - h)
                    axis = np.cross(d, palm); axis /= np.linalg.norm(axis)
                    ang = math.radians(angs[seg - 1])
                    if np.dot(axis_angle(axis, ang) @ d, palm) < np.dot(d, palm): ang = -ang
                    Rm = np.eye(4); Rm[:3, :3] = axis_angle(axis, ang)
                    T1 = np.eye(4); T1[:3, 3] = -h; T2 = np.eye(4); T2[:3, 3] = h
                    world = T2 @ Rm @ T1 @ world
                    mats[bidx[b]] = world.copy()
        Wd = W
        posed = G.copy()
        fb = list(mats.keys())
        wf = Wd[:, fb].sum(axis=1)
        moved = lbs(G, Wd, mats)
        posed = moved + G * (1 - wf)[:, None]
        for b in bones:   # move finger joints too
            if bidx[b] in mats:
                head[b] = (mats[bidx[b]] @ np.append(head[b], 1))[:3]; tail[b] = (mats[bidx[b]] @ np.append(tail[b], 1))[:3]
        G = posed

        # 4. retarget onto the physics rig. Stature first, then every joint point mapped onto the rig.
        crown, feet = tail["head"][1], G[:, 1].min()
        sc = (rig["head_end"][1] - 0.0) / (crown - feet)
        pel = head["upperleg01.L"] * 0.5 + head["upperleg01.R"] * 0.5
        def norm(p): return (p - np.array([pel[0], feet, pel[2]])) * sc
        G = norm(G); head = {b: norm(p) for b, p in head.items()}; tail = {b: norm(p) for b, p in tail.items()}
        mh = dict(pelvis=(head["upperleg01.L"] + head["upperleg01.R"]) / 2, spine_02=head["spine02"], spine_03=head["spine01"],
                  neck_01=head["neck01"], head=head["head"], head_end=tail["head"])
        mh["spine_01"] = head["spine04"]
        spine_names = ["pelvis", "spine_01", "spine_02", "spine_03", "neck_01", "head", "head_end"]
        mh_h = np.array([mh[n][1] for n in spine_names]); rg_h = np.array([rig[n][1] for n in spine_names])
        def torso(p):   # follow the spine by height; keep the offsets from the spine line
            y2 = np.interp(p[1], mh_h, rg_h)
            c_mh = np.array([np.interp(p[1], mh_h, [mh[n][k] for n in spine_names]) for k in range(3)])
            c_rg = np.array([np.interp(y2, rg_h, [rig[n][k] for n in spine_names]) for k in range(3)])
            q = p - c_mh; return np.array([c_rg[0] + q[0], y2, c_rg[2] + q[2]])
        def chain(p, pts_mh, pts_rg):   # a point along a limb chain keeps its place along the chain and its offset
            best = None
            for i in range(len(pts_mh) - 1):
                a, b = pts_mh[i], pts_mh[i + 1]; d = b - a; L = np.dot(d, d)
                t = np.clip(np.dot(p - a, d) / L, 0, 1); dist = np.linalg.norm(a + d * t - p)
                if best is None or dist < best[0]: best = (dist, i, t)
            _, i, t = best
            a, b = pts_mh[i], pts_mh[i + 1]; a2, b2 = pts_rg[i], pts_rg[i + 1]
            R = rot_between(b - a, b2 - a2)
            on = a + (b - a) * t
            return a2 + (b2 - a2) * t + R @ (p - on)
        limb = {}
        for s, side in (("l", "L"), ("r", "R")):
            limb["arm" + side] = ([head[f"upperarm01.{side}"], head[f"lowerarm01.{side}"], head[f"wrist.{side}"]], [rig[f"upperarm_{s}"], rig[f"lowerarm_{s}"], rig[f"hand_{s}"]])
            limb["leg" + side] = ([head[f"upperleg01.{side}"], head[f"lowerleg01.{side}"], head[f"foot.{side}"]], [rig[f"thigh_{s}"], rig[f"calf_{s}"], rig[f"foot_{s}"]])
            limb["clav" + side] = ([torso(head[f"clavicle.{side}"]) * 0 + head[f"clavicle.{side}"], head[f"upperarm01.{side}"]], [torso(head[f"clavicle.{side}"]), rig[f"upperarm_{s}"]])
        def mapped(bone, p):
            side = "L" if bone.endswith(".L") else "R" if bone.endswith(".R") else ""
            b = bone.split(".")[0]
            if b.startswith(("upperarm", "lowerarm")): return chain(p, *limb["arm" + side])
            if b.startswith(("wrist", "metacarpal", "finger")):   # the hand rides rigidly on the forearm
                (e, w), (e2, w2) = limb["arm" + side][0][1:], limb["arm" + side][1][1:]
                return w2 + rot_between(w - e, w2 - e2) @ (p - w)
            if b.startswith(("upperleg", "lowerleg")): return chain(p, *limb["leg" + side])
            if b.startswith(("foot", "toe")):   # feet stay flat: they only move with the ankle
                return p + (limb["leg" + side][1][2] - limb["leg" + side][0][2])
            if b.startswith(("clavicle", "shoulder01")): return chain(p, *limb["clav" + side])
            # the neck stretches between the rig's neck and skull joints; the head and face keep their own shape
            if b.startswith("neck"): return chain(p, [head["neck01"], head["head"]], [rig["neck_01"], rig["head"]])
            if part_of(bone) == 3: return p + (rig["head"] - head["head"])
            return torso(p)
        rmats = {}
        for b in bones:
            h, t = head[b], tail[b]
            h2, t2 = mapped(b, h), mapped(b, t)
            d1, d2 = t - h, t2 - h2
            if np.linalg.norm(d1) < 1e-6 or np.linalg.norm(d2) < 1e-6:
                rmats[bidx[b]] = affine(np.eye(3), h, h2); continue
            R = rot_between(d1, d2)
            s_ = np.linalg.norm(d2) / np.linalg.norm(d1)
            u = d1 / np.linalg.norm(d1)
            S = np.eye(3) + (s_ - 1) * np.outer(u, u)   # stretch along the bone only: limb girth unchanged
            rmats[bidx[b]] = affine(R @ S, h, h2)
        G = lbs(G, W, rmats)
        print(f"  retargeted: crown {G[:, 1].max():.3f} m, hand_l joint target {rig['hand_l']}, feet {G[:, 1].min():.3f}")

        # per-vertex part weights (12 ragdoll bodies), top 4
        PW = np.zeros((len(G), 12))
        for b in bones: PW[:, part_of(b)] += W[:, bidx[b]]
        unw = PW.sum(axis=1) <= 0
        PW[unw, 3] = 1   # stray helper verts
        # hands: wraps mask from the hand bones' weight
        handw = np.zeros(len(G))
        for b in bones:
            nb = b.split(".")[0]
            if nb.startswith(("wrist", "metacarpal")) or nb in ("finger2-1", "finger3-1", "finger4-1", "finger5-1", "finger1-1", "finger1-2"):
                handw += W[:, bidx[b]]
            if nb.startswith("lowerarm02"): handw += W[:, bidx[b]] * 0.6
        attrs = np.hstack([PW, handw[:, None]])

        # body faces, then one Catmull-Clark subdivision
        used = sorted({v for vs, ts in body for v in vs})
        remap = {v: i for i, v in enumerate(used)}
        bf = [[remap[v] for v in vs] for vs, ts in body]
        buv = [np.array([VT[t] for t in ts]) for vs, ts in body]
        P1, A1, quads, quv = catmull_clark(G[used], attrs[used], bf, buv)
        print(f"  subdivided body: {len(P1)} positions, {len(quads)} quads")
        sub_body = make_submesh(P1, A1, quads, quv, F, rig, top=F["top"])

        # proxies: hair, eyebrows, eyelashes, eyes - fitted to the shaped base mesh, skinned like it
        skin_tex = None
        for ln in zread(f"/{F['skin']}.mhmat").decode("utf8", "replace").splitlines():
            q = ln.split()
            if q and q[0] == "diffuseTexture": skin_tex = os.path.basename(q[1])
        subs = [("body", skin_tex, 6, sub_body)]
        Gfit_src = to_game(V)   # proxies are fitted in MakeHuman space then follow the same transforms
        for kind, asset, tex_mode in (("hair", F["hair"], 7), ("brows", F["brows"], 7), ("lashes", "eyelashes01", 7), ("eyes", "high-poly", 7)):
            clo = zread(f"/{asset}.mhclo")
            if clo is None: print("  missing proxy", asset); continue
            px = fit_proxy(clo.decode("utf8", "replace"), V, zread)
            if px is None: continue
            PV, PUV, PF, texname, refs = px
            if kind == "eyes": texname = "brown_eye.png"   # eye colour comes from a separate eye material
            # proxy verts: game space, then the same fist (no effect) + normalisation + retarget skinning
            Pg = norm(to_game(PV))
            Wp = np.zeros((len(PV), len(bones)))
            for i, (vv, ww) in enumerate(refs): Wp[i] = (W[vv] * np.array(ww)[:, None]).sum(axis=0)
            s2 = Wp.sum(axis=1); Wp[s2 > 0] /= s2[s2 > 0, None]
            # proxies hung on helper geometry (the eyes) have no skin weights: borrow the nearest body vertex's
            body_v = np.array(used); BP = to_game(V)[body_v]
            for i in np.where(s2 <= 0)[0]:
                p = to_game(PV[i:i + 1])[0]
                Wp[i] = W[body_v[np.argmin(((BP - p) ** 2).sum(axis=1))]]
            Pg = lbs(Pg, Wp, rmats)
            PWp = np.zeros((len(PV), 12))
            for b in bones: PWp[:, part_of(b)] += Wp[:, bidx[b]]
            PWp[PWp.sum(axis=1) <= 0, 3] = 1
            Ap = np.hstack([PWp, np.zeros((len(PV), 1))])
            sm = make_submesh(Pg, Ap, PF, PUV, F, rig, top=False, proxy=True)
            subs.append((kind, texname, tex_mode, sm))
            print(f"  {kind}: {asset}, {len(PV)} verts")
        write_model(F, subs, zf, zread)


def fit_proxy(text, Vmh, zread):
    lines = text.splitlines()
    scales = {}
    obj = None; mat = None; refs = []; in_verts = False
    for ln in lines:
        p = ln.split()
        if not p or p[0].startswith("#"): continue
        if in_verts:
            if len(p) == 9:
                refs.append(([int(p[0]), int(p[1]), int(p[2])], [float(p[3]), float(p[4]), float(p[5])], [float(p[6]), float(p[7]), float(p[8])]))
                continue
            if len(p) == 1 and p[0].isdigit():
                refs.append(([int(p[0])] * 3, [1.0, 0, 0], [0, 0, 0])); continue
            if p[0] in ("delete_verts", "weights"): in_verts = False   # other keywords may sit inside the list
        if p[0] == "obj_file": obj = p[1]
        elif p[0] == "material": mat = p[1]
        elif p[0] in ("x_scale", "y_scale", "z_scale"): scales[p[0][0]] = (int(p[1]), int(p[2]), float(p[3]))
        elif p[0] == "verts": in_verts = True
    if obj is None: return None
    data = zread("/" + obj)
    PVo, PUVo, PFo = read_obj(data.decode("utf8", "replace").splitlines())
    sc = np.ones(3)
    for k, ax in (("x", 0), ("y", 1), ("z", 2)):
        if k in scales:
            a, b, d = scales[k]; sc[ax] = abs(Vmh[a, ax] - Vmh[b, ax]) / d if d else 1
    PV = np.zeros((len(refs), 3))
    for i, (vv, ww, off) in enumerate(refs):
        PV[i] = sum(Vmh[v] * w for v, w in zip(vv, ww)) + np.array(off) * sc
    texname = None
    if mat:
        mt = zread("/" + mat)
        if mt:
            for ln in mt.decode("utf8", "replace").splitlines():
                q = ln.split()
                if q and q[0] == "diffuseTexture": texname = os.path.basename(q[1])
    faces = [vs for g, vs, ts in PFo]
    fuv = [np.array([PUVo[t] for t in ts]) for g, vs, ts in PFo]
    return PV, fuv, faces, texname, [(vv, ww) for vv, ww, off in refs]


def vertex_normals(P, faces):
    pn = np.zeros((len(P), 3))
    for f in faces:
        for i in range(1, len(f) - 1):
            a, b, c = P[f[0]], P[f[i]], P[f[i + 1]]
            n = -np.cross(b - a, c - a)   # game space is mirrored relative to MakeHuman's winding
            pn[f[0]] += n; pn[f[i]] += n; pn[f[i + 1]] += n
    ln = np.linalg.norm(pn, axis=1); ln[ln == 0] = 1
    return pn / ln[:, None]


def paint_clothing(P, A, faces, rig, top):
    """Fight shorts (and a sports top), hand wraps. Clothing is real geometry: the fabric smooths over
    the body's small detail and stands a few millimetres off the skin."""
    PW = A[:, :12]; dom = PW.argmax(axis=1); y = P[:, 1]
    waist = rig["pelvis"][1] + 0.105
    thigh_cut = rig["calf_l"][1] + 0.62 * (rig["thigh_l"][1] - rig["calf_l"][1])
    trunk = np.isin(dom, [0, 1, 2]); legs = np.isin(dom, [8, 10]) | (PW[:, 8] + PW[:, 10] > 0.3)
    cloth = np.clip((waist - y) / 0.015, 0, 1) * np.clip((y - thigh_cut) / 0.015, 0, 1) * (trunk | legs)
    if top:
        under, upper = rig["spine_03"][1] - 0.115, rig["spine_03"][1] + 0.085
        chest = (dom == 2) | (dom == 1)
        band = np.clip((y - under) / 0.012, 0, 1) * np.clip((upper - y) / 0.012, 0, 1) * chest * (np.abs(P[:, 2]) < 0.19)
        cloth = np.maximum(cloth, band)
    wraps = np.clip((A[:, 12] - 0.35) / 0.3, 0, 1)
    nb = [set() for _ in range(len(P))]
    for f in faces:
        for i in range(len(f)):
            nb[f[i]].add(f[(i + 1) % len(f)]); nb[f[i]].add(f[(i - 1) % len(f)])
    nbl = [np.array(list(s)) if s else np.array([i]) for i, s in enumerate(nb)]
    Q = P.copy()
    sel = np.where(cloth > 0.05)[0]
    for _ in range(30):   # Laplacian smoothing under the fabric (compression wear flattens small detail)
        avg = np.array([Q[nbl[i]].mean(axis=0) for i in sel])
        Q[sel] += (avg - Q[sel]) * 0.5 * cloth[sel, None]
    N = vertex_normals(Q, faces)
    Q += N * (0.004 * cloth + 0.002 * wraps)[:, None]
    return Q, cloth, wraps


def make_submesh(P, A, faces, fuvs, F, rig, top, proxy=False):
    """Split face-varying UVs into unique vertices, triangulate, smooth normals, paint masks."""
    cloth_v = wraps_v = None
    if not proxy: P, cloth_v, wraps_v = paint_clothing(P, A, faces, rig, top)
    key = {}; verts = []; tris = []
    for fi, f in enumerate(faces):
        ids = []
        for c, v in enumerate(f):
            uv = fuvs[fi][c]
            k = (v, round(float(uv[0]), 5), round(float(uv[1]), 5))
            if k not in key: key[k] = len(verts); verts.append((v, uv))
            ids.append(key[k])
        for i in range(1, len(ids) - 1): tris.append((ids[0], ids[i], ids[i + 1]))
    pos = np.array([P[v] for v, uv in verts]); uv = np.array([[uv[0], 1 - uv[1]] for v, uv in verts])
    att = np.array([A[v] for v, uv in verts])
    # smooth normals over shared positions (game space is mirrored relative to MakeHuman's winding)
    pn = np.zeros((len(P), 3))
    T = np.array(tris)
    vp = np.array([v for v, uvv in verts])
    a, b, c = P[vp[T[:, 0]]], P[vp[T[:, 1]]], P[vp[T[:, 2]]]
    fn = -np.cross(b - a, c - a)
    for k in range(3): np.add.at(pn, vp[T[:, k]], fn)
    ln = np.linalg.norm(pn, axis=1); ln[ln == 0] = 1; pn /= ln[:, None]
    nrm = pn[vp]
    # part weights: top 4
    PW = att[:, :12]
    ids = np.argsort(-PW, axis=1)[:, :4]
    ws = np.take_along_axis(PW, ids, axis=1); ws /= np.maximum(ws.sum(axis=1, keepdims=True), 1e-9)
    dom = ids[:, 0]
    # masks: r cloth (fight shorts, sports top), g hand wraps, b body region, a dominant part (dismemberment)
    col = np.zeros((len(pos), 4))
    if not proxy:
        col[:, 0] = cloth_v[vp]
        col[:, 1] = wraps_v[vp]
    col[:, 2] = np.array([REGION[d] for d in dom]) / 3.0
    col[:, 3] = dom / 11.0
    return dict(pos=pos.astype(np.float32), nrm=nrm.astype(np.float32), uv=uv.astype(np.float32),
                col=np.clip(col * 255 + 0.5, 0, 255).astype(np.uint8), ids=ids.astype(np.float32), ws=ws.astype(np.float32),
                idx=T.astype(np.uint32).reshape(-1))


def write_model(F, subs, zf, zread):
    d = os.path.join(OUT, F["name"]); os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "model.icfm"), "wb") as f:
        f.write(b"ICFM"); f.write(struct.pack("<ii", 1, len(subs)))
        f.write(struct.pack("<6B", *F["cloth"], *F["wraps"]))
        for name, tex, mode, s in subs:
            f.write(name.encode().ljust(32, b"\0")); f.write((tex or "").encode().ljust(64, b"\0"))
            f.write(struct.pack("<iii", mode, len(s["pos"]), len(s["idx"])))
            for k in ("pos", "nrm", "uv", "col", "ids", "ws", "idx"): f.write(s[k].tobytes())
            if tex:
                data = zread("/" + tex)
                if not data: print("  missing texture", tex); continue
                open(os.path.join(d, tex), "wb").write(data)
                if name == "eyes":   # MakeHuman's brown iris is nearly pure red-brown: give it a natural brown
                    from PIL import Image
                    im = Image.open(os.path.join(d, tex)).convert("RGBA"); a = np.array(im).astype(np.float32)
                    r, g, b = a[..., 0], a[..., 1], a[..., 2]
                    iris = r > g * 1.6 + 10
                    a[..., 1] = np.where(iris, r * 0.58, g); a[..., 2] = np.where(iris, r * 0.36, b)
                    Image.fromarray(a.clip(0, 255).astype(np.uint8)).save(os.path.join(d, tex))
    tot = sum(len(s["idx"]) // 3 for _, _, _, s in subs)
    print(f"  wrote {d}\\model.icfm: {len(subs)} parts, {tot} triangles")


if __name__ == "__main__":
    main()
