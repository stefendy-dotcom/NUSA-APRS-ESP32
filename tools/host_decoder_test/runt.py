#!/usr/bin/env python3
# usage: runt.py <bin> <track#> <peak> <label> [squelch=55]   -> one JSON line; saves frame set to res/sets_t/
import os, subprocess, sys, time, json
from collections import Counter
B = "/tmp/tnctest"
exe, t, peak, label = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
sq = sys.argv[5] if len(sys.argv) > 5 else "55"
raw = f"{B}/raw/track{t}_p{peak}.raw16"
if not os.path.exists(raw):
    tmp = raw + f".{os.getpid()}"
    subprocess.run([B + "/bin/resamp", f"{B}/wav/track{t}.wav", tmp, peak], check=True, stderr=subprocess.DEVNULL)
    os.replace(tmp, raw)
t0 = time.time()
r = subprocess.run([exe, raw, sq], capture_output=True, text=True)
if r.returncode: sys.exit(f"gagal: {r.stderr[:300]}")
fr, st = [], ""
for line in r.stdout.splitlines():
    if line.startswith("F "):
        p = line.split(); fr.append((int(p[1]), int(p[3]), p[4]))
    elif line.startswith("STATS"):
        st = line
os.makedirs(B + "/res/sets_t", exist_ok=True)
json.dump(fr, open(f"{B}/res/sets_t/{label}_t{t}_p{peak}.json", "w"))
def ref(F): return [l.split()[1] for l in open(f"{B}/res/ref_track{t}.E+.F{F}.hex") if len(l.split()) == 2]
hx = [h for _, _, h in fr]; c = Counter(hx)
out = {"label": label, "track": t, "peak": peak, "n": len(fr), "s": round(time.time() - t0, 1)}
for F in ("0", "1"):
    rf = Counter(ref(F)); out[f"dw{F}"] = sum(rf.values()); out[f"common{F}"] = sum((c & rf).values()); out[f"onlySk{F}"] = sum((c - rf).values())
cpu = [x for x in st.split() if x.startswith("cpu=")]
out["cpu"] = cpu[0][4:] if cpu else ""
print(json.dumps(out), flush=True)
