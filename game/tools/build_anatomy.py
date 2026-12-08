"""Iron Court - converts BodyParts3D (real human anatomy from medical scans, DBCLS, CC BY 4.0)
into game assets in fighter space (metres, y up, x forward, z = fighter's left, feet at the origin,
scaled to the 1.78 m fighters).

Writes:
  assets/anatomy/meshes/<part>.obj   - each organ/bone as a mesh for the renderer (x-ray views, wounds)
  assets/anatomy/anatomy.txt         - per part: kind, body region, centre, oriented box (PCA axes +
                                       half extents), volume; read by the injury model (Anatomy.cpp)
Usage: python -I build_anatomy.py <bodyparts3d src dir> <assets/anatomy dir>
"""
import math, os, sys

SRC, OUT = sys.argv[1], sys.argv[2]
OBJ_DIR = os.path.join(SRC, "obj", "partof_BP3D_4.0_obj_99")
FIGHTER_HEIGHT = 1.78

# part name in BodyParts3D -> (kind, hit region 0 head / 1 body / 2 legs / 3 arms)
PARTS = {
    "skin": ("skin", 1),
    "brain": ("organ", 0), "right eyeball": ("organ", 0), "left eyeball": ("organ", 0),
    "neurocranium": ("bone", 0), "frontal bone": ("bone", 0), "mandible": ("bone", 0),
    "right zygomatic bone": ("bone", 0), "left zygomatic bone": ("bone", 0),
    "right nasal bone": ("bone", 0), "left nasal bone": ("bone", 0),
    "right maxilla": ("bone", 0), "left maxilla": ("bone", 0),
    "trachea": ("organ", 1), "esophagus": ("organ", 1),
    "heart": ("organ", 1), "right lung": ("organ", 1), "left lung": ("organ", 1),
    "liver": ("organ", 1), "stomach": ("organ", 1), "spleen": ("organ", 1), "pancreas": ("organ", 1),
    "gallbladder": ("organ", 1), "right kidney": ("organ", 1), "left kidney": ("organ", 1),
    "small intestine": ("organ", 1), "large intestine": ("organ", 1), "urinary bladder": ("organ", 1),
    "diaphragm": ("organ", 1),
    "aorta": ("vessel", 1), "superior vena cava": ("vessel", 1), "inferior vena cava": ("vessel", 1),
    "sternum": ("bone", 1), "right clavicle": ("bone", 1), "left clavicle": ("bone", 1),
    "thoracic vertebral column": ("bone", 1), "lumbar vertebral column": ("bone", 1), "cervical vertebral column": ("bone", 1),
    "right hip bone": ("bone", 2), "left hip bone": ("bone", 2),
    "right humerus": ("bone", 3), "left humerus": ("bone", 3), "right radius": ("bone", 3), "left radius": ("bone", 3),
    "right ulna": ("bone", 3), "left ulna": ("bone", 3),
    "right femur": ("bone", 2), "left femur": ("bone", 2), "right tibia": ("bone", 2), "left tibia": ("bone", 2),
    "right fibula": ("bone", 2), "left fibula": ("bone", 2),
}
ORD = ["first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth", "tenth", "eleventh", "twelfth"]
for side in ("right", "left"):
    for o in ORD:
        PARTS[f"{side} {o} rib"] = ("bone", 1)

# element files per part
elements = {}
with open(os.path.join(SRC, "partof_element_parts.txt"), encoding="utf-8") as f:
    next(f)
    for line in f:
        cols = line.rstrip("\n").split("\t")
        if len(cols) >= 3:
            elements.setdefault(cols[1], []).append(cols[2])

def load(name, groups=None):
    verts, faces = [], []
    for fj in elements.get(name, []):
        path = os.path.join(OBJ_DIR, fj + ".obj")
        if not os.path.exists(path):
            continue
        base = len(verts)
        if groups is not None: groups.append(len(faces))
        with open(path, encoding="utf-8", errors="ignore") as f:
            for line in f:
                if line.startswith("v "):
                    _, x, y, z = line.split()[:4]
                    verts.append((float(x), float(y), float(z)))
                elif line.startswith("f "):
                    idx = [int(p.split("/")[0]) for p in line.split()[1:]]
                    for k in range(1, len(idx) - 1):
                        faces.append((base + idx[0] - 1, base + idx[k] - 1, base + idx[k + 1] - 1))
    return verts, faces

def jacobi(a):
    """Eigenvectors of a symmetric 3x3 matrix (columns of v)."""
    a = [row[:] for row in a]
    v = [[1.0 if i == j else 0.0 for j in range(3)] for i in range(3)]
    for _ in range(60):
        p, q = max(((0, 1), (0, 2), (1, 2)), key=lambda pq: abs(a[pq[0]][pq[1]]))
        if abs(a[p][q]) < 1e-15:
            break
        th = 0.5 * math.atan2(2 * a[p][q], a[q][q] - a[p][p])
        c, s = math.cos(th), math.sin(th)
        for k in range(3):
            akp, akq = a[k][p], a[k][q]
            a[k][p], a[k][q] = c * akp - s * akq, s * akp + c * akq
        for k in range(3):
            apk, aqk = a[p][k], a[q][k]
            a[p][k], a[q][k] = c * apk - s * aqk, s * apk + c * aqk
        for k in range(3):
            vkp, vkq = v[k][p], v[k][q]
            v[k][p], v[k][q] = c * vkp - s * vkq, s * vkp + c * vkq
    return [[v[0][i], v[1][i], v[2][i]] for i in range(3)]

# body frame from the skin: feet at 0, scaled to the fighter's height
skin_v, _ = load("skin")
if not skin_v:
    sys.exit("skin not found")
zmin = min(v[2] for v in skin_v); zmax = max(v[2] for v in skin_v)
# centre on the trunk at hip height (feet include the toes, which sit forward of the body)
hips = [v for v in skin_v if zmin + 0.50 * (zmax - zmin) < v[2] < zmin + 0.58 * (zmax - zmin)]
xc = (min(v[0] for v in hips) + max(v[0] for v in hips)) / 2; yc = (min(v[1] for v in hips) + max(v[1] for v in hips)) / 2
scale = FIGHTER_HEIGHT / ((zmax - zmin) / 1000.0) / 1000.0
liver_v, _ = load("liver")
liver_x = sum(v[0] for v in liver_v) / len(liver_v)
side = -1.0 if liver_x > xc else 1.0   # the liver is on the body's right; our +z is the fighter's left
print(f"source body height {(zmax - zmin) / 10:.1f} cm -> scaled x{scale * 1000:.3f}; liver on {'+' if liver_x > xc else '-'}x")

def to_local(v):
    x, y, z = v
    return (-(y - yc) * scale, (z - zmin) * scale, (x - xc) * scale * side)   # forward, up, left

os.makedirs(os.path.join(OUT, "meshes"), exist_ok=True)
rows, missing = [], []
for name, (kind, region) in PARTS.items():
    groups = []
    verts, faces = load(name, groups)
    if not verts:
        missing.append(name); continue
    lv = [to_local(v) for v in verts]
    n = len(lv)
    c = [sum(p[i] for p in lv) / n for i in range(3)]
    cov = [[sum((p[i] - c[i]) * (p[j] - c[j]) for p in lv) / n for j in range(3)] for i in range(3)]
    axes = jacobi(cov)
    half = []
    for ax in axes:
        proj = [sum((p[i] - c[i]) * ax[i] for i in range(3)) for p in lv]
        lo, hi = min(proj), max(proj)
        mid = (lo + hi) / 2
        c = [c[i] + ax[i] * mid for i in range(3)]   # centre the box
        half.append((hi - lo) / 2)
    vol, total = 0.0, 0.0
    bounds = groups + [len(faces)]
    for gi in range(len(groups)):
      vol = 0.0
      for a, b, d in faces[bounds[gi]:bounds[gi + 1]]:
        p, q, r = lv[a], lv[b], lv[d]
        vol += (p[0] * (q[1] * r[2] - q[2] * r[1]) - p[1] * (q[0] * r[2] - q[2] * r[0]) + p[2] * (q[0] * r[1] - q[1] * r[0])) / 6
      total += abs(vol)
    vol = total
    fname = name.replace(" ", "_")
    with open(os.path.join(OUT, "meshes", fname + ".obj"), "w", encoding="utf-8") as f:
        f.write(f"# {name} - BodyParts3D, (c) The Database Center for Life Science, CC BY 4.0. Iron Court fighter space, metres.\n")
        for p in lv:
            f.write(f"v {p[0]:.5f} {p[1]:.5f} {p[2]:.5f}\n")
        for a, b, d in faces:
            f.write(f"f {a + 1} {b + 1} {d + 1}\n")
    rows.append((fname, kind, region, c, axes, half, abs(vol) * 1e6, len(faces)))

# BodyParts3D has no spleen mesh: place it from standard anatomy (left upper quadrant, beside and
# above the left kidney, under ribs 9-11), about 12 x 7 x 4 cm, 150 ml.
lk = next((r for r in rows if r[0] == "left_kidney"), None)
if lk and not any(r[0] == "spleen" for r in rows):
    c = [lk[3][0] + 0.01, lk[3][1] + 0.07, lk[3][2] + 0.035]
    rows.append(("spleen", "organ", 1, c, [[0, 1, 0], [1, 0, 0], [0, 0, 1]], [0.06, 0.035, 0.02], 150.0, 0))
    missing.remove("spleen")

# collision meshes for the injury model: the real shapes, simplified by 4 mm vertex clustering
def simplify(lv, faces, cell=0.004):
    key_of, new_v, remap = {}, [], []
    for p in lv:
        k = (round(p[0] / cell), round(p[1] / cell), round(p[2] / cell))
        if k not in key_of:
            key_of[k] = len(new_v); new_v.append([0.0, 0.0, 0.0, 0])
        i = key_of[k]; nv = new_v[i]
        nv[0] += p[0]; nv[1] += p[1]; nv[2] += p[2]; nv[3] += 1
        remap.append(i)
    verts = [(v[0] / v[3], v[1] / v[3], v[2] / v[3]) for v in new_v]
    tris = set()
    for a, b, c in faces:
        a, b, c = remap[a], remap[b], remap[c]
        if a != b and b != c and a != c:
            tris.add((a, b, c))
    return verts, sorted(tris)

total_tris = 0
with open(os.path.join(OUT, "collision.txt"), "w", encoding="utf-8") as f:
    f.write("# BodyParts3D, (c) The Database Center for Life Science, CC BY 4.0 - simplified collision meshes, fighter space\n")
    for name in PARTS:
        if name == "skin":
            continue
        verts, faces = load(name)
        if not verts:
            continue
        lvv = [to_local(v) for v in verts]
        sv, st = simplify(lvv, faces)
        if len(st) > 6000:   # big organs: coarser is plenty
            sv, st = simplify(lvv, faces, 0.009)
        total_tris += len(st)
        f.write(f"part {name.replace(' ', '_')} {len(sv)} {len(st)}\n")
        for p in sv:
            f.write(f"{p[0]:.4f} {p[1]:.4f} {p[2]:.4f}\n")
        for a, b, c in st:
            f.write(f"{a} {b} {c}\n")
print(f"collision meshes: {total_tris} triangles")

# ---- rig: joint centres measured on the real skeleton ----
def pts(name):
    v, _ = load(name)
    return [to_local(p) for p in v]
def avg(ps):
    return tuple(sum(p[i] for p in ps) / len(ps) for i in range(3)) if ps else None
def top(ps, h=0.03):
    y = max(p[1] for p in ps); return [p for p in ps if p[1] > y - h]
def bottom(ps, h=0.02):
    y = min(p[1] for p in ps); return [p for p in ps if p[1] < y + h]
def mid(a, b):
    return tuple((a[i] + b[i]) / 2 for i in range(3))

joints = {}
for sd, s in (("l", "left"), ("r", "right")):
    femur, tibia, fibula = pts(f"{s} femur"), pts(f"{s} tibia"), pts(f"{s} fibula")
    humerus, ulna, radius = pts(f"{s} humerus"), pts(f"{s} ulna"), pts(f"{s} radius")
    clav = pts(f"{s} clavicle")
    if femur:
        head = top(femur, 0.05); zs = sorted(abs(p[2]) for p in head); med = zs[len(zs) // 2]
        joints[f"thigh_{sd}"] = avg([p for p in head if abs(p[2]) <= med])          # femoral head (hip joint)
    if femur and tibia: joints[f"calf_{sd}"] = mid(avg(bottom(femur)), avg(top(tibia, 0.02)))   # knee
    if tibia and fibula: joints[f"foot_{sd}"] = mid(avg(bottom(tibia)), avg(bottom(fibula)))  # ankle
    if humerus: joints[f"upperarm_{sd}"] = avg(top(humerus, 0.03))                # shoulder (humeral head)
    if humerus and ulna: joints[f"lowerarm_{sd}"] = mid(avg(bottom(humerus)), avg(top(ulna, 0.02)))   # elbow
    if radius and ulna: joints[f"hand_{sd}"] = mid(avg(bottom(radius)), avg(bottom(ulna)))   # wrist
    if clav:
        zs = sorted(clav, key=lambda p: abs(p[2]))
        joints[f"clavicle_{sd}"] = avg(zs[:max(1, len(zs) // 10)])               # sternal end
lumbar, thoracic, cervical, skull = pts("lumbar vertebral column"), pts("thoracic vertebral column"), pts("cervical vertebral column"), pts("neurocranium")
if "thigh_l" in joints and "thigh_r" in joints:
    joints["pelvis"] = mid(joints["thigh_l"], joints["thigh_r"])
if lumbar:
    joints["spine_01"] = avg(bottom(lumbar, 0.02)); joints["spine_02"] = avg(top(lumbar, 0.02))
if thoracic:
    ty0, ty1 = min(p[1] for p in thoracic), max(p[1] for p in thoracic)
    joints["spine_03"] = avg([p for p in thoracic if abs(p[1] - (ty0 + ty1) / 2) < 0.015])
    joints["neck_01"] = avg(top(thoracic, 0.02))
if cervical:
    joints["head"] = avg(top(cervical, 0.015))                                       # atlas: head pivots here
if skull:
    joints["head_end"] = (avg(skull)[0], max(p[1] for p in skull), 0.0)
parent = {"pelvis": None, "spine_01": "pelvis", "spine_02": "spine_01", "spine_03": "spine_02", "neck_01": "spine_03",
          "head": "neck_01", "head_end": "head",
          "clavicle_l": "spine_03", "upperarm_l": "clavicle_l", "lowerarm_l": "upperarm_l", "hand_l": "lowerarm_l",
          "clavicle_r": "spine_03", "upperarm_r": "clavicle_r", "lowerarm_r": "upperarm_r", "hand_r": "lowerarm_r",
          "thigh_l": "pelvis", "calf_l": "thigh_l", "foot_l": "calf_l", "thigh_r": "pelvis", "calf_r": "thigh_r", "foot_r": "calf_r"}
with open(os.path.join(OUT, "rig.txt"), "w", encoding="utf-8") as f:
    f.write("# joint parent x y z - joint centres measured on BodyParts3D bones (CC BY 4.0), fighter space metres\n")
    for j, p in parent.items():
        if j in joints:
            x, y, z = joints[j]
            f.write(f"{j} {p or '-'} {x:.4f} {y:.4f} {z:.4f}\n")
print("rig joints: " + ", ".join(f"{j} y={joints[j][1]:.2f}" for j in ("thigh_l", "calf_l", "foot_l", "upperarm_l", "lowerarm_l", "hand_l", "head") if j in joints))

with open(os.path.join(OUT, "anatomy.txt"), "w", encoding="utf-8") as f:
    f.write("# name kind region cx cy cz  a0x a0y a0z  a1x a1y a1z  a2x a2y a2z  h0 h1 h2  volume_ml triangles\n")
    f.write("# BodyParts3D, (c) The Database Center for Life Science licensed under CC Attribution 4.0 International\n")
    for fname, kind, region, c, axes, half, vol, tris in rows:
        vals = list(c) + [x for ax in axes for x in ax] + list(half)
        f.write(f"{fname} {kind} {region} " + " ".join(f"{x:.5f}" for x in vals) + f" {vol:.1f} {tris}\n")

for fname, kind, region, c, axes, half, vol, tris in rows:
    if fname in ("heart", "liver", "brain", "right_kidney", "left_lung", "spleen", "stomach"):
        print(f"  {fname:14s} centre ({c[0]:+.3f}, {c[1]:.3f}, {c[2]:+.3f}) m  volume {vol:7.0f} ml  {tris} triangles")
print(f"{len(rows)} parts written, missing: {missing}")
