r"""Iron Court - makes Poly Haven's photo-scanned models light enough for real time.

    python -I tools/decimate_models.py <assets\stages\models> [target_triangles]

Scanned rocks and cliffs come with 0.5 to 1.3 million triangles; their normal maps already hold the
fine detail, so the geometry can be reduced a lot with no visible change at game distances. Vertex
clustering on a grid that respects UV charts (vertices only merge when they are close in space AND
in texture space, so seams stay intact). Rewrites each heavy model's .bin and .gltf in place; the
originals stay available through tools/fetch_stage_assets.ps1. Models with alpha-tested leaves are
skipped (clustering destroys leaf cards).
"""
import json, os, struct, sys
import numpy as np

ROOT = sys.argv[1]
TARGET = int(sys.argv[2]) if len(sys.argv) > 2 else 110000
DT = {5126: (np.float32, 4), 5125: (np.uint32, 4), 5123: (np.uint16, 2), 5121: (np.uint8, 1)}
NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


def read(g, buf, ai):
    a = g["accessors"][ai]; bv = g["bufferViews"][a["bufferView"]]
    dt, size = DT[a["componentType"]]; n = NC[a["type"]]
    off = bv.get("byteOffset", 0) + a.get("byteOffset", 0); stride = bv.get("byteStride", size * n)
    if stride == size * n: return np.frombuffer(buf, dt, a["count"] * n, off).reshape(a["count"], n).copy()
    raw = np.frombuffer(buf, np.uint8, a["count"] * stride, off).reshape(a["count"], stride)
    return raw[:, :size * n].copy().view(dt).reshape(a["count"], n)


def cluster(P, N, UV, I, cells):
    lo, hi = P.min(0), P.max(0); ext = max((hi - lo).max(), 1e-6)
    q = np.floor((P - lo) / ext * cells).astype(np.int64)
    uq = np.floor(UV * 24).astype(np.int64)   # do not merge across texture charts
    key = ((q[:, 0] * 4099 + q[:, 1]) * 4099 + q[:, 2]) * 1031 * 1031 + uq[:, 0] * 1031 + uq[:, 1]
    uniq, inv = np.unique(key, return_inverse=True)
    m = len(uniq)
    cnt = np.bincount(inv, minlength=m).astype(np.float64)[:, None]
    P2 = np.zeros((m, 3)); np.add.at(P2, inv, P); P2 /= cnt
    UV2 = np.zeros((m, 2)); np.add.at(UV2, inv, UV); UV2 /= cnt
    N2 = np.zeros((m, 3)); np.add.at(N2, inv, N); N2 /= np.maximum(np.linalg.norm(N2, axis=1, keepdims=True), 1e-9)
    T = inv[I.reshape(-1, 3)]
    ok = (T[:, 0] != T[:, 1]) & (T[:, 1] != T[:, 2]) & (T[:, 0] != T[:, 2])
    return P2.astype(np.float32), N2.astype(np.float32), UV2.astype(np.float32), T[ok].astype(np.uint32)


def process(name):
    gp = os.path.join(ROOT, name, name + ".gltf")
    if not os.path.exists(gp): return
    g = json.load(open(gp))
    if any(mt.get("alphaMode") in ("MASK", "BLEND") for mt in g.get("materials", [])): return
    prims = [pr for me in g["meshes"] for pr in me["primitives"]]
    total = sum(g["accessors"][pr["indices"]]["count"] // 3 for pr in prims if "indices" in pr)
    if total <= TARGET * 1.3: return
    bp = os.path.join(ROOT, name, g["buffers"][0]["uri"])
    buf = open(bp, "rb").read()
    out = bytearray(); views = []; accs = []
    def add(arr, target, typ, ctype, minmax=False):
        nonlocal out
        while len(out) % 4: out += b"\0"
        off = len(out); data = arr.tobytes(); out += data
        views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), **({"target": target} if target else {})})
        a = {"bufferView": len(views) - 1, "componentType": ctype, "count": int(arr.shape[0]) if typ != "SCALAR" else int(arr.size), "type": typ}
        if minmax: a["min"] = arr.min(0).tolist(); a["max"] = arr.max(0).tolist()
        accs.append(a); return len(accs) - 1
    after = 0
    for pr in prims:
        att = pr["attributes"]
        P = read(g, buf, att["POSITION"]).astype(np.float64)
        N = read(g, buf, att["NORMAL"]).astype(np.float64) if "NORMAL" in att else np.tile([0.0, 1.0, 0.0], (len(P), 1))
        UV = read(g, buf, att["TEXCOORD_0"]).astype(np.float64) if "TEXCOORD_0" in att else np.zeros((len(P), 2))
        I = read(g, buf, pr["indices"]).reshape(-1).astype(np.int64)
        ntri = len(I) // 3
        share = TARGET * ntri / total
        cells = 64.0
        for _ in range(14):   # search the grid size that lands near this primitive's share of the target
            P2, N2, UV2, T = cluster(P, N, UV, I, cells)
            if len(T) > share * 1.15: cells *= 0.8
            elif len(T) < share * 0.8 and cells < 4000: cells *= 1.3
            else: break
        after += len(T)
        pr["attributes"] = {"POSITION": add(P2, 34962, "VEC3", 5126, True), "NORMAL": add(N2, 34962, "VEC3", 5126), "TEXCOORD_0": add(UV2, 34962, "VEC2", 5126)}
        pr["indices"] = add(T.reshape(-1), 34963, "SCALAR", 5125)
    g["accessors"] = accs; g["bufferViews"] = views
    g["buffers"] = [{"uri": g["buffers"][0]["uri"], "byteLength": len(out)}]
    open(bp, "wb").write(bytes(out))
    json.dump(g, open(gp, "w"))
    print(f"{name:24s} {total:9d} -> {after:8d} triangles")


for m in sorted(os.listdir(ROOT)): process(m)
