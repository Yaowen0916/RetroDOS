#!/usr/bin/env python3
"""Retro Engine Builder Area (F4) - shared RetroDOS + RetroPC98.

Chang input workflow (2026-12-16): dropped items are first copied into
the input/ work area; classification by filename + content decides the
destination; the F4 page status bar reports what was found, asks for
confirmation, then builds/imports in the background.  Recognised ROMs
only (PC-98 BIOS/font, DOS/V font, MT-32) are placed; unrecognised
items are reported and their input copies are deleted when F4 closes.
Imported items' input copies are deleted too -- input/ is a work area,
never storage.  Closing F4 early does not stop a running build.

Drop / pass: game folders, .zip, disk images (.dim/.hdi/.hdf/.img/.fdi/
.hdm/.d88/.xdf), MT-32 ROMs, DOS/V fonts, PC-98 BIOS/font ROMs.
Import creates, under the Retro root:
  GAME/dos/<CODE>/...      DOS games (zip EXTRACTED to subfolder)
  GAME/pc98/<CODE>/...     PC-98 games / disk images
                           (old GAME/<CODE>/ still read by GUI)
  engines/dos|pc98/        recomp engines by platform
  engines/rom/mt32/        MT-32 / CM-32L ROMs (player's own)
  engines/rom/pc98/        PC-98 BIOS + font ROMs
  engines/rom/dosv/        DOS/V fonts
  Info/<CODE>.ini, saves/<CODE>/
and records what was imported in gamedb.json (media + support_files).
Ships no game assets/ROMs/BIOS; only the player's own files are copied,
locally, into their own Retro folder. Offline."""
import hashlib, json, os, re, shutil, struct, sys, time, zipfile
from pathlib import Path

_here = Path(__file__).resolve().parent
ROOT = _here.parent if (_here.parent / "gamedb.json").exists() else _here
DB_PATH = ROOT / "gamedb.json"
IMG_EXT = {".dim", ".hdi", ".hdf", ".img", ".fdi", ".hdm", ".d88", ".xdf"}
INPUT_DIR = ROOT / "input"
MANIFEST_PATH = INPUT_DIR / ".builder-manifest.json"
STATUS_JSON = ROOT / "Builder" / "status.json"
STATUS_TXT = ROOT / "Builder" / "status.txt"
CLOSE_FLAG = ROOT / "Builder" / ".close-requested"
LOCK_PATH = ROOT / "Builder" / ".builder-lock"
KEEP_INPUT = {".builder-manifest.json", "PUT-FILES-HERE.txt", ".keep"}
PC98_IMG = {".fdi", ".hdm", ".hdi", ".d88", ".dim", ".xdf"}

def sha16_bytes(b): return hashlib.sha256(b).hexdigest()[:16]
def sha16(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(65536), b""): h.update(c)
    return h.hexdigest()[:16]

# ---------- classification ----------
def classify_name(name, size=0, head=b""):
    """Return (kind, dest_subdir_or_None). kind: game|image|mt32|bios|font|unknown"""
    n = name.upper(); ext = Path(name).suffix.lower()
    if re.search(r"(MT32|CM32L|MT-32)", n) and ext in (".rom", ".bin", ""):
        return "mt32", "engines/rom/mt32"
    if n in ("BIOS.ROM", "ITF.ROM", "SOUND.ROM", "FONT.ROM") or \
       re.search(r"PC-?98.*\.(ROM|BIN)$", n) or n.startswith("PC98"):
        return "bios", "engines/rom/pc98"
    if re.search(r"(DOSV|FONTX|JFONT|\$FONT|FONT16|FONT24)", n) or \
       (ext in (".fnt", ".ttf", ".otf") and "PC98" not in n):
        return "font", "engines/rom/dosv"
    if ext in (".fnt", ".ttf", ".otf") or (ext == ".rom" and "FONT" in n):
        return "font", "engines/rom/pc98"
    if ext in IMG_EXT:
        return "image", None
    if ext == ".zip":
        return "zip", None
    if head[:2] == b"MZ" or ext in (".exe", ".com"):
        return "game", None
    return "unknown", None

def mz_kind(head, full=b""):
    if head[:2] != b"MZ": return "data"
    if len(head) >= 0x40:
        off = struct.unpack_from("<I", head, 0x3c)[0]
        sig = full[off:off+4] if full else b""
        if sig[:2] == b"LE": return "MZ+LE (DOS/4GW)"
        if sig[:2] == b"NE": return "MZ+NE"
        if sig[:4] == b"PE\0\0": return "MZ+PE (Windows)"
    return "MZ executable"

def inventory_names(names):
    return {Path(n).name.upper() for n in names}

def detect(names, db, has_pc98_img=False, has_le=False):
    names_u = inventory_names(names); matches = []
    for g in db["games"]:
        df = ((g.get("identity") or {}).get("detect_file") or "").upper()
        score = 0
        if df and df in names_u: score = 10
        elif any(n.startswith(g["code"] + "_") or n.startswith(g["code"] + ".")
                 for n in names_u): score = 6
        if score:
            if has_pc98_img and g["platform"] == "PC98": score += 5
            if has_le and g["platform"] == "DOS": score += 5
            matches.append((score, g))
    matches.sort(key=lambda x: -x[0])
    return matches

def plat_dir(plat):
    return "pc98" if str(plat).upper().startswith("PC98") else "dos"

# ---------- plan ----------
def plan_path(p, db):
    """Return a plan dict; no filesystem writes."""
    p = Path(p)
    if p.is_dir():
        files = [x for x in sorted(p.rglob("*")) if x.is_file()]
        names = [str(x.relative_to(p)) for x in files]
        has_img = any(x.suffix.lower() in PC98_IMG for x in files)
        has_le = any(mz_kind(open(x, "rb").read(4096), open(x, "rb").read())
                     .startswith("MZ+LE") for x in files
                     if x.suffix.lower() == ".exe")
        m = detect(names, db, has_img, has_le)
        code = m[0][1]["code"] if m else "UNKNOWN-" + p.name.upper()
        plat = m[0][1]["platform"] if m else ("PC98" if has_img else "DOS?")
        return {"src": str(p), "kind": "game-dir", "code": code, "platform": plat,
                "matched": bool(m), "files": len(files),
                "dest": f"GAME/{plat_dir(plat)}/{code}/", "media_kind": "dir"}
    kind, dest = classify_name(p.name, p.stat().st_size if p.exists() else 0)
    if kind in ("mt32", "bios", "font"):
        return {"src": str(p), "kind": kind, "code": None, "platform": "-",
                "matched": True, "files": 1, "dest": f"{dest}/{p.name}",
                "media_kind": "support"}
    if kind == "image":
        m = detect([p.name], db, p.suffix.lower() in PC98_IMG)
        code = m[0][1]["code"] if m else "UNKNOWN-" + p.stem.upper()
        plat = m[0][1]["platform"] if m else "PC98"
        return {"src": str(p), "kind": "image", "code": code, "platform": plat,
                "matched": bool(m), "files": 1,
                "dest": f"GAME/{plat_dir(plat)}/{code}/{p.name}", "media_kind": "image"}
    if kind == "zip":
        with zipfile.ZipFile(p) as z:
            infos = z.infolist(); names = [i.filename for i in infos]
            support = []
            for i in infos:
                k, d = classify_name(Path(i.filename).name, i.file_size)
                if k in ("mt32", "bios", "font"):
                    support.append({"member": i.filename, "kind": k,
                                    "dest": f"{d}/{Path(i.filename).name}"})
            has_img = any(Path(n).suffix.lower() in PC98_IMG for n in names)
            has_le = False
            for i in infos:
                if i.filename.lower().endswith(".exe") and i.file_size < 8_000_000:
                    data = z.read(i)
                    if mz_kind(data[:4096], data).startswith("MZ+LE"):
                        has_le = True; break
        m = detect(names, db, has_img, has_le)
        if m:
            code, plat = m[0][1]["code"], m[0][1]["platform"]
            return {"src": str(p), "kind": "game-zip", "code": code,
                    "platform": plat, "matched": True, "files": len(names),
                    "dest": f"GAME/{plat_dir(plat)}/{code}/", "media_kind": "dir",
                    "support_members": support}
        if support and len(support) >= max(1, len(names) - 2):
            return {"src": str(p), "kind": "support-zip", "code": None,
                    "platform": "-", "matched": True, "files": len(names),
                    "dest": "engines/ (extract support only)",
                    "media_kind": "support", "support_members": support}
        code = "UNKNOWN-" + p.stem.upper()
        return {"src": str(p), "kind": "game-zip", "code": code,
                "platform": "PC98" if has_img else "DOS?", "matched": False,
                "files": len(names),
                "dest": f"GAME/{'pc98' if has_img else 'dos'}/{code}/",
                "media_kind": "dir", "support_members": support}
    if kind == "game":
        code = "UNKNOWN-" + re.sub(r"[^A-Z0-9]+", "-", p.stem.upper()).strip("-")
        return {"src": str(p), "kind": "game-file", "code": code,
                "platform": "DOS", "matched": False, "files": 1,
                "dest": f"GAME/dos/{code}/{p.name}", "media_kind": "dir"}
    return {"src": str(p), "kind": "unknown", "code": None, "platform": "?",
            "matched": False, "files": 1, "dest": "(not imported)",
            "media_kind": "unknown"}

# ---------- import ----------
def ensure_dirs(root):
    for d in ("GAME/dos", "GAME/pc98", "Info", "saves",
              "engines/dos", "engines/pc98", "engines/rom/mt32",
              "engines/rom/pc98", "engines/rom/dosv"):
        (root / d).mkdir(parents=True, exist_ok=True)

def record_support(db, kind, rel, size, sha):
    db.setdefault("support_files", [])
    db["support_files"] = [s for s in db["support_files"] if s["path"] != rel]
    db["support_files"].append({"kind": kind, "path": rel, "size": size,
                                "sha256_16": sha})

def record_game(db, plan, media_path):
    rec = next((g for g in db["games"] if g["code"] == plan["code"]), None)
    if rec is None:
        rec = {"platform": "PC98" if plat_dir(plan["platform"])=="pc98" else "DOS", "code": plan["code"],
               "title_cht": plan["code"], "status": "intake", "engine": None,
               "identity": {"detect_file": None},
               "note": "imported via Builder Area; fill from real files, do not guess"}
        db["games"] = sorted(db["games"] + [rec],
                             key=lambda g: (g["platform"], g["code"]))
    rec["imported"] = True
    rec["media"] = {"kind": plan["media_kind"], "path": media_path,
                    "files": plan["files"]}
    return rec

def import_plan(plan, db, root):
    src = Path(plan["src"]); ensure_dirs(root)
    if plan["kind"] == "unknown":
        return "skipped (unknown, not imported)"
    if plan["kind"] in ("mt32", "bios", "font"):
        dest = root / plan["dest"]; dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
        record_support(db, plan["kind"], plan["dest"], src.stat().st_size, sha16(src))
        return f"support -> {plan['dest']}"
    if plan["kind"] == "support-zip":
        with zipfile.ZipFile(src) as z:
            for s in plan["support_members"]:
                dest = root / s["dest"]; dest.parent.mkdir(parents=True, exist_ok=True)
                data = z.read(s["member"]); dest.write_bytes(data)
                record_support(db, s["kind"], s["dest"], len(data), sha16_bytes(data))
        return f"support zip -> {len(plan['support_members'])} files into engines/"
    # game: zip extracted to GAME/<CODE>/ subfolder / dir / image
    dest = root / plan["dest"]
    if plan["kind"] == "game-zip":
        dest.mkdir(parents=True, exist_ok=True)  # merge, never wipe a game
        support_names = {s["member"] for s in plan.get("support_members", [])}
        with zipfile.ZipFile(src) as z:
            members = [i for i in z.infolist() if not i.is_dir() and ".." not in Path(i.filename).parts]
            # strip a single common top folder (GAME.zip/GAME/...) if present
            tops = {Path(i.filename).parts[0] for i in members if Path(i.filename).parts}
            strip = tops.pop() if len(tops) == 1 and all(
                len(Path(i.filename).parts) > 1 for i in members) else None
            for i in members:
                parts = Path(i.filename).parts
                if strip and parts and parts[0] == strip: parts = parts[1:]
                if not parts or ".." in parts: continue  # zip-slip guard
                out = dest.joinpath(*parts)
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(z.read(i))
            # support members also copied to engines/ (game copy stays too)
            for s in plan.get("support_members", []):
                d = root / s["dest"]; d.parent.mkdir(parents=True, exist_ok=True)
                data = z.read(s["member"]); d.write_bytes(data)
                record_support(db, s["kind"], s["dest"], len(data),
                               sha16_bytes(data))
    elif plan["kind"] == "game-dir":
        shutil.copytree(src, dest, dirs_exist_ok=True)  # merge
    elif plan["kind"] in ("image", "game-file"):
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
    (root / "saves" / plan["code"]).mkdir(parents=True, exist_ok=True)
    dest = root / plan["dest"]
    info = root / "Info" / f"{plan['code']}.ini"
    if not info.exists():
        info.write_text(f"[Game]\nCode={plan['code']}\nPlatform={plan['platform']}\n"
                        f"Media={plan['dest']}\n", encoding="utf-8")
    record_game(db, plan, plan["dest"])
    return f"game -> {plan['dest']} (GameDB imported=true)"

# ---------- input work area / status (F4 page) ----------
def write_status(state, lines, items=None):
    STATUS_JSON.parent.mkdir(parents=True, exist_ok=True)
    data = {"state": state, "lines": lines, "items": items or [],
            "updated": time.strftime("%Y-%m-%d %H:%M:%S")}
    tmp = STATUS_JSON.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(data, ensure_ascii=False, indent=1), encoding="utf-8")
    tmp.replace(STATUS_JSON)
    tmp2 = STATUS_TXT.with_suffix(".txt.tmp")
    tmp2.write_text("state=" + state + "\n" + "\n".join(lines) + "\n",
                    encoding="utf-8")
    tmp2.replace(STATUS_TXT)
    return data

def load_manifest():
    try:
        return json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    except Exception:
        return {"items": []}

def save_manifest(m):
    INPUT_DIR.mkdir(parents=True, exist_ok=True)
    tmp = MANIFEST_PATH.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(m, ensure_ascii=False, indent=1), encoding="utf-8")
    tmp.replace(MANIFEST_PATH)

def load_db():
    return json.load(open(DB_PATH, encoding="utf-8")) if DB_PATH.exists() else {"games": []}

def save_db(db):
    tmp = DB_PATH.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(db, ensure_ascii=False, indent=1), encoding="utf-8")
    tmp.replace(DB_PATH)

def describe(plan):
    name = Path(plan["src"]).name
    if plan["kind"] in ("game-dir", "game-zip", "image", "game-file"):
        plat = "PC-98" if plat_dir(plan["platform"]) == "pc98" else "DOS"
        what = {"game-dir": "遊戲目錄", "game-zip": "遊戲 zip",
                "image": "磁碟映像", "game-file": "遊戲主程式"}[plan["kind"]]
        known = plan["code"] if plan["matched"] else plan["code"] + "（未對應 GameDB，先以 intake 記錄）"
        return f"發現{what} {name}，判定 {plat}（{known}）→ {plan['dest']}"
    if plan["kind"] in ("mt32", "bios", "font", "support-zip"):
        label = {"mt32": "MT-32 ROM", "bios": "PC-98 BIOS/字型 ROM",
                 "font": "DOS/V 字型", "support-zip": "ROM/字型 zip"}[plan["kind"]]
        if plan["kind"] == "font" and "pc98" in plan["dest"]:
            label = "PC-98 字型"
        return f"發現 {label} {name}，認識 → {plan['dest']}"
    return f"認不得 {name}，用不到，不會匯入；F4 關閉後刪除 input 複本"

def status_lines(m, tail):
    lines = [describe(it["plan"]) for it in m["items"]]
    return lines + tail

def unique_input_name(name):
    cand, i = name, 2
    while (INPUT_DIR / cand).exists():
        stem, suf = Path(name).stem, Path(name).suffix
        cand = f"{stem} ({i}){suf}"; i += 1
    return cand

def stage_paths(paths):
    """Copy dropped items into input/ work area, plan, ask to confirm."""
    INPUT_DIR.mkdir(parents=True, exist_ok=True)
    m = load_manifest()
    write_status("staging", ["正在複製到 input 工作區…"])
    for raw in paths:
        src = Path(raw)
        if not src.exists():
            m["items"].append({"staged": None, "original": str(src),
                               "state": "unknown",
                               "plan": {"src": str(src), "kind": "unknown",
                                        "code": None, "platform": "?",
                                        "matched": False, "files": 0,
                                        "dest": "(not imported)",
                                        "media_kind": "unknown"}})
            continue
        try:
            inside = src.resolve().is_relative_to(INPUT_DIR.resolve())
        except AttributeError:
            inside = str(src.resolve()).startswith(str(INPUT_DIR.resolve()))
        if inside:
            staged = src
        else:
            staged = INPUT_DIR / unique_input_name(src.name)
            if src.is_dir():
                shutil.copytree(src, staged)
            else:
                shutil.copy2(src, staged)
        if any(it.get("staged") == staged.name for it in m["items"]):
            continue
        m["items"].append({"staged": staged.name, "original": str(src),
                           "state": "staged", "plan": None})
    return plan_manifest(m)

def plan_manifest(m):
    db = load_db()
    for it in m["items"]:
        if it["state"] in ("staged",) and it.get("staged"):
            it["plan"] = plan_path(INPUT_DIR / it["staged"], db)
            it["state"] = "unknown" if it["plan"]["kind"] == "unknown" else "awaiting-confirm"
    save_manifest(m)
    waiting = [it for it in m["items"] if it["state"] == "awaiting-confirm"]
    if waiting:
        write_status("awaiting-confirm", status_lines(m, [
            "確認 build engine？按 Enter 開始匯入。",
            "開始後可按 F4 關閉，背景繼續，不卡畫面。"]),
            [it["plan"] for it in m["items"]])
    elif m["items"]:
        write_status("awaiting-confirm", status_lines(m, [
            "沒有認識的東西。按 F4 關閉，用不到的 input 複本會刪除。"]),
            [it["plan"] for it in m["items"]])
    else:
        write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來。"])
    return m

def plan_input():
    """Adopt anything the player put into input/ by hand, then plan."""
    INPUT_DIR.mkdir(parents=True, exist_ok=True)
    m = load_manifest()
    known = {it.get("staged") for it in m["items"]}
    for entry in sorted(INPUT_DIR.iterdir()):
        if entry.name in KEEP_INPUT or entry.name in known:
            continue
        m["items"].append({"staged": entry.name, "original": str(entry),
                           "state": "staged", "plan": None})
    if any(it["state"] == "staged" for it in m["items"]):
        return plan_manifest(m)
    if not m["items"]:
        write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來。",
                              "也可以先把檔案放進 input 資料夾，再按 F4。"])
    return m

def delete_staged(it):
    name = it.get("staged")
    if not name or name in KEEP_INPUT:
        return
    target = INPUT_DIR / name
    # safety: only ever delete inside the input work area
    if target.resolve().parent != INPUT_DIR.resolve():
        return
    if target.is_dir():
        shutil.rmtree(target, ignore_errors=True)
    elif target.exists():
        target.unlink()

def confirm_import():
    """Background build: import recognised items, clean input copies."""
    if LOCK_PATH.exists():
        print("builder already running"); return 0
    LOCK_PATH.parent.mkdir(parents=True, exist_ok=True)
    LOCK_PATH.write_text(str(os.getpid()), encoding="utf-8")
    try:
        m = load_manifest()
        db = load_db()
        delay = float(os.environ.get("BUILDER_TEST_DELAY_SEC", "0") or 0)
        todo = [it for it in m["items"] if it["state"] == "awaiting-confirm"]
        write_status("building", status_lines(m, ["開始 build engine…"]),
                     [it["plan"] for it in m["items"]])
        done = []
        for it in todo:
            if delay:
                time.sleep(delay)
            write_status("building", status_lines(m, [
                f"正在匯入 {Path(it['plan']['src']).name} → {it['plan']['dest']} …"]),
                [x["plan"] for x in m["items"]])
            try:
                msg = import_plan(it["plan"], db, ROOT)
                it["state"] = "done"; done.append(msg)
                delete_staged(it)  # input copy deleted after import
            except Exception as e:  # keep copy, report honestly
                it["state"] = "error"; done.append(f"失敗 {it['staged']}: {e}")
            save_manifest(m); save_db(db)
        unknown = [it for it in m["items"] if it["state"] == "unknown"]
        tail = ["status: done"] + done
        if unknown:
            tail.append("用不到的還在 input，按 F4 關閉後刪除。")
        write_status("done", status_lines(m, tail),
                     [it["plan"] for it in m["items"]])
        if CLOSE_FLAG.exists():
            CLOSE_FLAG.unlink()
            close_input(after_build=True)
        return 0
    finally:
        LOCK_PATH.unlink(missing_ok=True)

def close_input(after_build=False):
    """F4 closed: delete unknown input copies; never stop a build."""
    if LOCK_PATH.exists() and not after_build:
        CLOSE_FLAG.parent.mkdir(parents=True, exist_ok=True)
        CLOSE_FLAG.write_text("1", encoding="utf-8")
        print("build running in background; cleanup after done")
        return 0
    m = load_manifest()
    kept = []
    for it in m["items"]:
        if it["state"] in ("unknown", "done"):
            delete_staged(it)
        elif it["state"] == "awaiting-confirm":
            kept.append(it)  # not confirmed yet: keep, ask again on F4
        elif it["state"] == "error":
            kept.append(it)
    m["items"] = kept
    save_manifest(m)
    if kept:
        write_status("awaiting-confirm", status_lines(m, [
            "還沒確認。按 Enter 開始匯入，或按 Backspace 取消並刪除 input 複本。"]),
            [it["plan"] for it in kept])
    else:
        if after_build:
            prev = []
            if STATUS_TXT.exists():
                prev = [l for l in STATUS_TXT.read_text(encoding="utf-8").splitlines()[1:]
                        if l and not l.startswith("用不到的還在 input")]
            write_status("done", prev + ["input 工作區已清理，複本已刪除。"])
        else:
            write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來。"])
    return 0

def cancel_input():
    if LOCK_PATH.exists():
        print("build running; cannot cancel"); return 0
    m = load_manifest()
    for it in m["items"]:
        delete_staged(it)
    save_manifest({"items": []})
    write_status("idle", ["已取消，input 複本已刪除。",
                          "把遊戲目錄、zip、映像、ROM 或字型拖進來。"])
    return 0

def main(argv):
    if "--stage" in argv:
        paths = [a for a in argv if not a.startswith("--")]
        stage_paths(paths); return 0
    if "--plan-input" in argv:
        plan_input(); return 0
    if "--confirm" in argv:
        return confirm_import()
    if "--close" in argv:
        return close_input()
    if "--cancel" in argv:
        return cancel_input()
    if "--status" in argv:
        print(STATUS_TXT.read_text(encoding="utf-8") if STATUS_TXT.exists()
              else "state=idle\n把檔案拖進來。")
        return 0
    dry = "--dry-run" in argv
    paths = [a for a in argv if not a.startswith("--")]
    if not paths:
        print("Usage: builder_area.py [--dry-run] <folder|zip|image|rom|font> ...")
        print("F4 page: --stage <paths> / --plan-input / --confirm / --close")
        print("Windows: drag files onto BUILDER-AREA.bat")
        return 0
    db = load_db()
    plans = [plan_path(p, db) for p in paths]
    print("== Builder Area plan ==")
    for pl in plans:
        print(f"- {Path(pl['src']).name}: {pl['kind']} platform={pl['platform']} "
              f"code={pl['code']} files={pl['files']} -> {pl['dest']}")
    if dry:
        print("(dry-run: nothing written)"); return 0
    for pl in plans:
        print(import_plan(pl, db, ROOT))
    save_db(db)
    print(f"GameDB updated: {len(db['games'])} games, "
          f"{len(db.get('support_files', []))} support files recorded.")
    print("Legal: your own legally obtained files only; no assets shipped. "
          "Thanks: karmasugar (MIT), neetandev (BSD-3), SDLPAL (GPL-3.0), "
          "M-HT (MIT), sp00nznet (MIT).")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
