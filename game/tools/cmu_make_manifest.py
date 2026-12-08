# Builds the cmu2motion manifest: every NN_TT.amc under the given roots, ordered by
# (subject, trial), with the frame rate from descriptions.tsv (default 120).
# Usage: python -I cmu_make_manifest.py <descriptions.tsv> <out_manifest.tsv> <root> [<root> ...]
import os, re, sys

fps = {}
with open(sys.argv[1], encoding="utf-8") as f:
    next(f)
    for line in f:
        c = line.rstrip("\n").split("\t")
        fps[(int(c[0]), int(c[1]))] = int(c[2])

items = {}
for root in sys.argv[3:]:
    for dp, dn, fn in os.walk(root):
        for n in fn:
            m = re.fullmatch(r"(\d+)_(\d+)\.amc", n, re.I)
            if not m:
                continue
            s, t = int(m.group(1)), int(m.group(2))
            asf = os.path.join(dp, m.group(1) + ".asf")
            if not os.path.exists(asf):
                print("no asf for", n)
                continue
            items[(s, t)] = (asf, os.path.join(dp, n))

with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as fo:
    fo.write("subject\ttrial\tfps\tasf\tamc\n")
    for (s, t) in sorted(items):
        asf, amc = items[(s, t)]
        fo.write(f"{s}\t{t}\t{fps.get((s, t), 120)}\t{asf}\t{amc}\n")
print(len(items), "trials;", sum(1 for k in items if k not in fps), "without listing entry")
