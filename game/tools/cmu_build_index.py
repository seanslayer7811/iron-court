# Builds game/assets/motion/index.tsv from the converter's clip table and the scraped
# descriptions, assigns a category keyword, and independently re-reads cmu.motion to verify it.
# Usage: python -I cmu_build_index.py <clips.tsv> <descriptions.tsv> <cmu.motion> <out index.tsv>
import re, struct, sys
from collections import Counter

clips_tsv, desc_tsv, motion_path, out_index = sys.argv[1:5]

def read_tsv(p):
    with open(p, encoding="utf-8") as f:
        head = f.readline().rstrip("\n").split("\t")
        return [dict(zip(head, l.rstrip("\n").split("\t"))) for l in f if l.strip()]

desc = {}
subj_desc = {}
for r in read_tsv(desc_tsv):
    desc[(int(r["subject"]), int(r["trial"]))] = r["description"]
    subj_desc[int(r["subject"])] = r["subject_description"]

# Ordered: first match wins. Calibration/junk first (so it is never picked), then fighting-relevant
# and "event" categories, then locomotion, then everything else. Text is matched after splitting
# CamelCase and underscores ("RugPullFall" -> "Rug Pull Fall").
RULES = [
    ("rom",     r"range\s*of\s*motion|calibrat|\bt-?pose|motor\s*cycle|lost marker|bad amc|dont match|no movie"),
    ("getup",   r"get(ting)?\s*up|getup|stand(ing)?\s*up\s*from\s*(the\s*)?(floor|ground|lying)|rise from|from (the )?(floor|ground)|crawl.*stand"),
    ("fall",    r"\bfall|\bfell|collaps|faint|\btrip|stumbl|knock(ed)?\s*(down|over|out)|\bpushed|shoved|\bslip"),
    ("hit",     r"\bhit\b|react|get(ting)? (hit|punched|kicked)|being (hit|punched)|stagger|recoil"),
    ("hurt",    r"\bhurt|\binjur|wounded|\blimp|\bpain\b|painful|achey|drag\s*bad\s*leg"),
    ("dodge",   r"\bduck(?!\s*foot)|dodg|\bavoid(?!\s*stepping)|evad|\bweav"),
    ("box",     r"\bboxing\b|shadow\s*box|uppercut|\bboxer"),
    ("kick",    r"\bkick|geri\b"),
    ("punch",   r"\bpunch|\bstrik|\bjab|zuki|tsuki|duki\b"),
    ("martial", r"martial|karate|kung\s*fu|tai\s*chi|taichi|wushu|kendo|\bsword|\bfight|\bblock|\bduel|\bstab|\bslash|\bspar\b|\bkata\b|bassai|empi|heian|gedan|barai|syutou|shuto|uke\b|\bready stance|\bguard\b"),
    ("dance",   r"danc|salsa|waltz|char\w*ston|ballet|lambada|\bjig\b|cha-cha|tango|indian|mambo|lindy|polka|hip\s*hop|arabesque|pirouette"),
    ("acrobat", r"cartwheel|flip|handstand|hand\s*spring|somersault|summersult|\broll|acrobat|gymnast|helicopter"),
    ("sport",   r"basketball|soccer|golf|\bputt\b|\btee\b|baseball|football|tennis|frisbee|\bbowl|\bski|skat|volleyball|\bball\b|dribbl|\bthrow|\btoss|\bpitch|\bbat\b|\bshoot|\bshot\b|\bdrive\b|\bfeint|offensive|defensive|pivoting|\bswim|stroke|butterfly|free\s*style|rowing|\bbike|bicycl|yoga|stretch|exercis|jumping jacks|squat|lunge|sun salutation|swing\b"),
    ("jump",    r"\bjump|\bhop|\bleap|\bbounc"),
    ("run",     r"\brun|\bjog|sprint|\bdash"),
    ("walk",    r"walk|\bstride|\bmarch|sneak|stroll|step|\bturn|figure\s*8|figure8|zigzag|navigat|\bpac(e|ing)|\bcreep|\blimp|suitcase|\bforward\b|\bstop and go|^\d+$|\bslope"),
    ("climb",   r"climb|ladder|stair"),
    ("floor",   r"\bcrawl|lay(ing)? down|lie down|lying"),
    ("sit",     r"\bsit|\bstool|\bchair|\bbench|\bkneel|\bcrouch"),
    ("animal",  r"human subject|\b(monkey|chicken|bear|dog|cat|mouse|snake|elephant|whale|penguin|dragon|dinosaur|t-?rex|tyrannosaurus|squirrel|chip\s*monk|chipmunk|gorilla|panther|tiger|horse|cow|fish|bird|panda|hippo|prairie dog|roadrunner|pterosaur|hummingbird|insect)\b"),
    ("idle",    r"\bstand|\bidle|\bwait|\bpose\b|\bbreath|\bbalanc|\bstill\b|shifting weight|looking around|look around"),
    ("gesture", r"\bwav(e|ing)|\bpoint|gestur|laugh|\bdrink|\bchug|\bsip|\btalk|\bclap|\bshrug|\bsalute|\bcheer|express|\beat|\bphone|\bwash|\bsweep|\bmop|\breach|\bpick|\bcarry|\blift|\bpush|\bpull|\bopen|\bclose|\bmime|\bpantomim|\bdirect|peek|high five|shak(e|ing) hands|hand\s*shake|\bbow\b|curtsey|comfort|shelter|nursery|rhyme|story"),
]
RULES = [(n, re.compile(p, re.I)) for n, p in RULES]
UNINFORMATIVE = re.compile(r"^\s*$|^clean(ed)?$|^story$|^sequesnce$|^start$|^\d+$|^[\d.]+\s*lbs?$", re.I)

def norm(text):
    t = text.replace("_", " ")
    return re.sub(r"(?<=[a-z])(?=[A-Z])", " ", t)

def categorize(text):
    t = norm(text)
    for name, rx in RULES:
        if rx.search(t):
            if name == "getup" and re.search(r"chair|stool|\bsit", t, re.I):
                return "sit"
            return name
    return "misc"

# Subjects in allasfamc.zip that the all-motions listing omits; 63's own subject page says 'golf'.
SUBJECT_EXTRA = {63: "golf"}

rows = read_tsv(clips_tsv)
index = []
for r in rows:
    s, t = int(r["subject"]), int(r["trial"])
    d = desc.get((s, t))
    sd = subj_desc.get(s, "")
    if d is None:
        d = "(no description on mocap.cs.cmu.edu)"
        sd = sd or SUBJECT_EXTRA.get(s, "(subject not listed on mocap.cs.cmu.edu)")
        cat = categorize(sd) if s in SUBJECT_EXTRA else "unknown"
    else:
        cat = categorize(d)
        if cat == "misc":
            sc = categorize(sd)
            # terse trial name ("clean", "", "180") or a styled walk/dance session ("Zombie" in
            # "Various Style Walks"): fall back to the subject's description
            if UNINFORMATIVE.search(d) or sc in ("walk", "dance"):
                cat = sc
    frames = int(r["frames"])
    index.append((int(r["clip"]), s, t, frames, frames / 30.0, cat, d, r, sd))

with open(out_index, "w", encoding="utf-8", newline="\n") as f:
    f.write("clip\tsubject\ttrial\tframes\tseconds\tcategory\tdescription\tsubject_description\n")
    for c, s, t, n, sec, cat, d, _, sd in index:
        f.write(f"{c}\t{s}\t{t}\t{n}\t{sec:.2f}\t{cat}\t{d.replace(chr(9), ' ')}\t{sd.replace(chr(9), ' ')}\n")
# ---------------------------------------------------------------- independent binary check
data = open(motion_path, "rb").read()
magic, ver, count, jc, fps = struct.unpack_from("<4sIIIf", data, 0)
assert magic == b"ICMO" and ver == 1 and jc == 21 and fps == 30.0, (magic, ver, jc, fps)
assert count == len(rows), (count, len(rows))
fsize = 16 + 21 * 6
expect = 20 + 8 * count
total_frames = 0
for i in range(count):
    off, n = struct.unpack_from("<II", data, 20 + 8 * i)
    assert off == expect, (i, off, expect)
    assert n == int(rows[i]["frames"])
    expect += n * fsize
    total_frames += n
assert expect == len(data), (expect, len(data))
print(f"binary OK: {count} clips, {total_frames} frames, {total_frames/30/3600:.2f} h, {len(data)} bytes")

def clip_frames(i):
    off, n = struct.unpack_from("<II", data, 20 + 8 * i)
    out = []
    for k in range(n):
        o = off + k * fsize
        root = struct.unpack_from("<4f", data, o)
        j = struct.unpack_from("<63h", data, o + 16)
        out.append((root, [(j[3 * q] / 1000, j[3 * q + 1] / 1000, j[3 * q + 2] / 1000) for q in range(21)]))
    return out

def stat(vals):
    v = sorted(vals)
    return v[0], v[len(v) // 2], v[-1]

# Aggregate numeric checks from the converter table
bd = [float(r["bone_dev_mm"]) for r in rows]
print("rigid-bone length variation per clip (max-min, mm, incl. 1 mm quantisation): min/median/max = %.2f / %.2f / %.2f" % stat(bd))
print("clips with bone variation > 3 mm:", sum(1 for x in bd if x > 3))
hz = [float(r["hip_dz"]) for r in rows]
print("hip_l.z - hip_r.z mean per clip (m): min/median/max = %.3f / %.3f / %.3f" % stat(hz))
tf = [float(r["toe_fwd"]) for r in rows]
print("toe.x - ankle.x mean per clip (m): min/median/max = %.3f / %.3f / %.3f; clips with <=0: %d" % (*stat(tf), sum(1 for x in tf if x <= 0)))

cats = Counter(x[5] for x in index)
print("categories:", ", ".join(f"{k} {v}" for k, v in cats.most_common()))
frames_by_cat = Counter()
for x in index:
    frames_by_cat[x[5]] += x[3]

# Walking-clip checks
walks = [x for x in index if x[5] == "walk" and re.search(r"^walk$|^walking$|^walk\b", x[6], re.I)]
fw = [float(x[7]["end_dx"]) / max(1e-6, float(x[7]["path_len"])) for x in walks]
print(f"plain 'walk' clips: {len(walks)}; end_dx/path_len median {stat(fw)[1]:.2f}; clips moving backward (<0): {sum(1 for v in fw if v < 0)}")
for x in walks[:6]:
    r = x[7]
    print(f"  clip {x[0]} ({x[1]}_{x[2]:02d} '{x[6]}'): end dx {r['end_dx']} dz {r['end_dz']} m, heading {r['end_heading']} rad, toe_fwd {r['toe_fwd']}, pelvis_med {r['pelvis_y_med']}, med_foot_y {r['med_foot_y']}")

# Standing / idle-type checks: pelvis height and foot height in frames where the body is upright and still
pel = []; foot = []
for x in index:
    if x[5] in ("walk", "idle", "box", "punch", "kick", "martial"):
        pel.append(float(x[7]["pelvis_y_med"])); foot.append(float(x[7]["med_foot_y"]))
print("walk/idle/fight clips: median pelvis y (m) min/median/max = %.3f / %.3f / %.3f" % stat(pel))
print("walk/idle/fight clips: median lowest-foot-joint y (m) min/median/max = %.3f / %.3f / %.3f" % stat(foot))

# Decode check of a known walk clip
for x in walks[:1]:
    fr = clip_frames(x[0])
    root0, j0 = fr[0]
    print(f"decode clip {x[0]} frame0: rootY {root0[0]:.3f}, pelvis joint {j0[0]}, hip_l {j0[1]}, hip_r {j0[5]}, toe_l {j0[4]}, ankle_l {j0[3]}, head_top {j0[12]}")
    rootL, jL = fr[-1]
    print(f"  last frame root: y {rootL[0]:.3f} heading {rootL[1]:.3f} dx {rootL[2]:.3f} dz {rootL[3]:.3f}")
    # stride check: knee-ankle length
    import math
    L = [math.dist(f[1][2], f[1][3]) for f in fr]
    print(f"  tibia length over clip: {min(L):.4f}..{max(L):.4f} m")
