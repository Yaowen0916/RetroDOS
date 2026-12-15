#!/usr/bin/env python3
"""Validate gamedb.json against gamedb.schema.json (stdlib only).

Checks: required fields, enum values (read from the schema $defs so the
schema stays the single source), duplicate (platform, code, variant.key),
duplicate f1 order per platform, and cross-field honesty rules:
  - identity sha256/size null <=> identity_status=not_recorded
  - hint active only if bound to recorded identity + current engine revision
  - paused games overall=paused; DOS mouse paused_unsynced, except
    data-damaged prep-synced titles (ANGEL2 2026-12-14: runtime synced
    F11/F12/Alt+Enter/mouse, paused only for all-zero data) whose
    mouse_note + validation notes say 資料損壞 and 未實機驗
  - intake games must not claim verified stages / engine revision
  - active DOS games must have an engine revision and a detect file
Exit 0 + PASS line on success; exit 1 listing every error otherwise.
"""
import json, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
db = json.loads((HERE / "gamedb.json").read_text(encoding="utf-8"))
schema = json.loads((HERE / "gamedb.schema.json").read_text(encoding="utf-8"))
defs = schema["$defs"]
def enum(name): return set(defs[name]["enum"])
errors = []
def err(msg): errors.append(msg)

for k in schema["required"]:
    if k not in db: err(f"top-level missing required: {k}")
if db.get("schema_version") != 1: err("schema_version must be 1")
if db.get("user_data_policy", {}).get("separated") is not True:
    err("user_data_policy.separated must be true")

GAME_REQ = defs["game"]["required"]
seen, orders = set(), set()
for g in db.get("games", []):
    tag = f"{g.get('platform')}/{g.get('code')}"
    for k in GAME_REQ:
        if k not in g: err(f"{tag}: missing required field {k}")
    if errors and any(k not in g for k in GAME_REQ): continue
    if g["platform"] not in enum("platform"): err(f"{tag}: bad platform")
    if not re.fullmatch(r"[A-Z0-9][A-Z0-9_-]*", g["code"]): err(f"{tag}: bad code")
    if g["status"] not in enum("status"): err(f"{tag}: bad status {g['status']}")
    if g["engine"]["kind"] not in enum("engineKind"): err(f"{tag}: bad engine.kind")
    cap, val, ident = g["capabilities"], g["validation"], g["identity"]
    if cap["mouse_class"] not in enum("mouseClass"): err(f"{tag}: bad mouse_class")
    if cap["gamepad"]["source"] not in enum("gamepadSource"): err(f"{tag}: bad gamepad.source")
    if cap["cheat"]["status"] not in enum("cheatStatus"): err(f"{tag}: bad cheat.status")
    if cap["bezel"] not in enum("bezelStatus"): err(f"{tag}: bad bezel")
    if cap["quicksave"] not in enum("quicksaveStatus"): err(f"{tag}: bad quicksave")
    if cap["midi"]["status"] not in enum("midiStatus"): err(f"{tag}: bad midi.status")
    for p in cap["midi"]["paths"]:
        if p not in enum("midiPath"): err(f"{tag}: bad midi path {p}")
    if g["launch"]["disc"]["requirement"] not in enum("discRequirement"):
        err(f"{tag}: bad disc.requirement")
    if ident["identity_status"] not in enum("identityStatus"): err(f"{tag}: bad identity_status")
    if val["overall"] not in enum("overallValidation"): err(f"{tag}: bad validation.overall")
    for s in ("boot", "title", "gameplay", "battle", "save_load", "ending", "real_machine"):
        if val[s] not in enum("stageStatus"): err(f"{tag}: bad validation.{s}")
    # duplicates: identity is platform+code+variant.key
    key = (g["platform"], g["code"], g["variant"]["key"])
    if key in seen: err(f"{tag}: duplicate (platform,code,variant) {key}")
    seen.add(key)
    okey = (g["platform"], g["f1"]["order"])
    if okey in orders: err(f"{tag}: duplicate f1.order {okey}")
    orders.add(okey)
    # honesty cross-rules
    if (ident["sha256"] is None) != (ident["identity_status"] == "not_recorded"):
        err(f"{tag}: sha256 null must <=> identity_status=not_recorded")
    if ident["sha256"] is not None and not re.fullmatch(r"[0-9a-f]{64}", ident["sha256"]):
        err(f"{tag}: sha256 not 64-hex")
    if g["user_data"]["separated"] is not True: err(f"{tag}: user_data not separated")
    for h in g["hints"]:
        if h["kind"] not in enum("hintKind"): err(f"{tag}: bad hint kind")
        if h["status"] not in enum("hintStatus"): err(f"{tag}: bad hint status")
        if h["status"] == "active" and (
            h["bound_identity_sha256"] != ident["sha256"] or ident["sha256"] is None
            or h["bound_engine_revision"] != g["engine"]["revision"]):
            err(f"{tag}: active hint not bound to recorded identity+revision")
    info = g.get("info", {})
    if not info.get("desc_cht"): err(f"{tag}: info.desc_cht empty")
    if not info.get("genre_cht"): err(f"{tag}: info.genre_cht empty")
    srcs = info.get("sources", [])
    if not srcs or any(not u.startswith(("http://","https://")) for u in srcs):
        err(f"{tag}: info.sources must be non-empty URLs")
    if g["status"] == "paused":
        if val["overall"] != "paused": err(f"{tag}: paused but overall={val['overall']}")
        if g["platform"] == "DOS" and cap["mouse_class"] != "paused_unsynced":
            prep = ("資料損壞" in cap.get("mouse_note", "")
                    and "未實機驗" in cap.get("mouse_note", "")
                    and any("資料損壞" in n for n in val.get("notes", [])))
            if not prep:
                err(f"{tag}: paused DOS must be mouse paused_unsynced "
                    f"(or data-damaged prep-synced with 資料損壞/未實機驗 notes)")
    if g["status"] == "intake":
        if g["engine"]["revision"] is not None: err(f"{tag}: intake with engine revision")
        if any(val[s] == "verified" for s in ("boot", "title", "gameplay")):
            err(f"{tag}: intake claiming verified stage")
        if g["f1"]["include"]: err(f"{tag}: intake must not be in F1 yet")
    if g["status"] == "external" and g["engine"]["kind"] != "external":
        err(f"{tag}: external status must use external engine (not native recomp)")
    if g["status"] == "active" and g["platform"] == "DOS":
        if not g["engine"]["revision"]: err(f"{tag}: active DOS without engine revision")
        if not ident["detect_file"]: err(f"{tag}: active DOS without detect_file")
        if cap["mouse_class"] in ("paused_unsynced", "unknown"):
            err(f"{tag}: active DOS mouse_class must be classified (v1.59)")

if errors:
    print("FAIL"); [print(" -", e) for e in errors]; sys.exit(1)
from collections import Counter
c = Counter(f"{g['platform']}/{g['status']}" for g in db["games"])
print(f"PASS gamedb.json: {len(db['games'])} games {dict(sorted(c.items()))}, "
      f"no duplicate code/variant, enums+required+cross-rules OK")
