#!/usr/bin/env python3
"""Generate the F1 support list (DOS/PC98/X68K) from gamedb.json.

Format (Chang preference): code + Chinese title only, paused marked
（暫停）, no other annotations.  `python3 gen_f1.py` prints DOS + PC98
lists; `--check` compares the DOS list against the current hand-written
HELP_LINES support section in ../src/RetroDOS.cpp and exits non-zero on
any difference (proof the DB reproduces the current F1 exactly).
Note: FD2 is status=abandoned, which intentionally does NOT add the
（暫停）marker, matching current F1; whether it should be marked is a
pending decision flagged in README.md, not silently changed here.
"""
import json, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
db = json.loads((HERE / "gamedb.json").read_text(encoding="utf-8"))

def f1_lines(platform):
    games = [g for g in db["games"]
             if g["platform"] == platform and g["f1"]["include"]]
    games.sort(key=lambda g: g["f1"]["order"])
    width = max([9] + [len(g["code"]) + 1 for g in games])  # DOS stays 9
    return [f"  {g['code']:<{width}}{g['title_cht']}"
            + ("（暫停）" if g["status"] == "paused" else "")
            for g in games]

if "--check" in sys.argv:
    cpp = (HERE / ".." / "src" / "RetroDOS.cpp").read_text(encoding="utf-8")
    m = re.search(r'"支援遊戲：",\n(.*?)\n    "",', cpp, re.S)
    if not m:
        print("FAIL: support section not found in RetroDOS.cpp"); sys.exit(1)
    current = re.findall(r'"(.*?)",', m.group(1))
    generated = f1_lines("DOS")
    if current == generated:
        print(f"PASS F1 check: generated DOS list == current RetroDOS.cpp "
              f"HELP_LINES ({len(generated)} lines, exact match)")
    else:
        print("FAIL F1 check: generated != current")
        for a, b in zip(current, generated):
            if a != b: print(f"  current={a!r} generated={b!r}")
        if len(current) != len(generated):
            print(f"  length current={len(current)} generated={len(generated)}")
        sys.exit(1)
else:
    for platform in ("DOS", "PC98", "X68K"):
        print(f"支援遊戲（{platform}，由 gamedb.json 產生）：")
        print("\n".join(f1_lines(platform)))
        print()
