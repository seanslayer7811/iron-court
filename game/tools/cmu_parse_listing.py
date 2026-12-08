# Parses the CMU mocap "all motions" listing page
# (http://mocap.cs.cmu.edu/search.php?subjectnumber=%&motion=%) into a TSV:
#   subject  trial  fps  description  subject_description
# Usage: python -I cmu_parse_listing.py <all_motions.html> <out.tsv>
import html, re, sys

src = open(sys.argv[1], encoding="latin-1").read()
subj_re = re.compile(r"Subject #(\d+)\s*\((.*?)\)\s*<A HREF", re.S)
row_re = re.compile(r"<TR[^>]*><TD>(?:[^<]|<(?!/TD>))*</TD><TD>(\d+)</TD><TD>(.*?)</TD>(.*?)</TR>", re.S | re.I)
amc_re = re.compile(r'/subjects/(\d+)/(\d+)_(\d+)\.amc', re.I)
fps_re = re.compile(r"<TD>\s*(\d+)\s*</TD>", re.I)

heads = [(m.start(), int(m.group(1)), html.unescape(m.group(2)).strip()) for m in subj_re.finditer(src)]
out = []
for i, (pos, subj, sdesc) in enumerate(heads):
    end = heads[i + 1][0] if i + 1 < len(heads) else len(src)
    block = src[pos:end]
    for r in row_re.finditer(block):
        rest = r.group(3)
        a = amc_re.search(rest)
        if not a:
            continue
        fps = 120
        f = fps_re.findall(rest)
        if f:
            fps = int(f[-1])
        desc = html.unescape(re.sub(r"<[^>]+>", "", r.group(2))).strip()
        desc = " ".join(desc.split())
        out.append((int(a.group(2)), int(a.group(3)), fps, desc, sdesc))

with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as fo:
    fo.write("subject\ttrial\tfps\tdescription\tsubject_description\n")
    for s, t, fps, d, sd in out:
        fo.write(f"{s}\t{t}\t{fps}\t{d}\t{sd}\n")
print(len(heads), "subjects", len(out), "trials")
from collections import Counter
print(Counter(o[2] for o in out))
