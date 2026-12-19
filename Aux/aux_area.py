#!/usr/bin/env python3
"""RetroDOS 輔助匯入 (F1) - shared RetroDOS + RetroPC98.

Chang input workflow (2026-12-16, auto-import 2026-12-17): dropped
items are first copied into the input/ work area; classification by
filename + content decides the destination; recognised items import
automatically in the background -- no Enter confirmation (Chang:
pressing Enter felt clumsy).  The F1 status bar reports what was
found and the result.  Recognised ROMs
only (PC-98 BIOS/font, DOS/V font, MT-32) are placed; unrecognised
items are reported and their input copies are deleted when F1 closes.
Imported items' input copies are deleted too -- input/ is a work area,
never storage.  Closing F1 early does not stop a running build.

Drop / pass: game folders, .zip, disk images (.dim/.hdi/.hdf/.img/.fdi/
.hdm/.d88/.xdf), MT-32 ROMs, DOS/V fonts, PC-98 BIOS/font ROMs.
Import creates, under the Retro root:
  GAME/dos/<CODE>/...      DOS games (zip EXTRACTED to subfolder)
  GAME/pc98/<CODE>/...     PC-98 games; FDI/HDI/HDM/D88 images are
                           EXTRACTED to real files here (early Rusty
                           way, Chang 2026-12-16: an HDI is not all
                           used, keeping the whole image wastes space).
                           The image itself is NOT kept in GAME; the
                           engines read the extracted folder, and old
                           folders still holding images still launch.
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
MANIFEST_PATH = INPUT_DIR / ".aux-manifest.json"
STATUS_JSON = ROOT / "Aux" / "status.json"
STATUS_TXT = ROOT / "Aux" / "status.txt"
CLOSE_FLAG = ROOT / "Aux" / ".close-requested"
LOCK_PATH = ROOT / "Aux" / ".aux-lock"
KEEP_INPUT = {".aux-manifest.json", "PUT-FILES-HERE.txt", ".keep"}
LOG_DIR = ROOT / "logs"
ENGINE_OVERRIDES = {"PAL": "engines/dos/sdlpal.exe"}  # SDLPAL fork, GS MIDI
def log_event(msg):
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    f = LOG_DIR / ("update-" + time.strftime("%Y%m%d") + ".log")
    with open(f, "a", encoding="utf-8") as fh:
        fh.write(time.strftime("%Y-%m-%d %H:%M:%S ") + msg + "\n")
    return f
def engine_for(plan, db):
    if plan.get("code") in ENGINE_OVERRIDES:
        return ENGINE_OVERRIDES[plan["code"]]
    plat = str(plan.get("platform") or "").upper()
    rec = next((g for g in db["games"]
                if g["code"] == plan.get("code")
                and (not plat or str(g.get("platform") or "").upper() == plat)), None)
    if rec is None:  # legacy plans without a platform
        rec = next((g for g in db["games"] if g["code"] == plan.get("code")), None)
    return (rec or {}).get("engine_path")

SUPPORT_BEGIN = "<!-- SUPPORT-LIST:BEGIN (generated from gamedb.json + engine pool; do not hand-edit) -->"
SUPPORT_END = "<!-- SUPPORT-LIST:END -->"

def supported_games(db, root=ROOT):
    """Current support = GameDB record AND its engine file is in the pool.

    This is the same test 輔助 import applies (engine_path, PAL's
    SDLPAL override, then the file must exist), so the README list can
    never promise a game 輔助 would honestly fail.  Generated from
    gamedb.json every time; never hand-maintained.
    """
    out = {"DOS": [], "PC98": []}
    for g in db.get("games", []):
        plat = str(g.get("platform") or "").upper()
        if plat not in out:
            continue
        eng = ENGINE_OVERRIDES.get(g.get("code")) or g.get("engine_path")
        if eng and (Path(root) / eng).exists():
            out[plat].append(g)
    return out

INCOMPLETE_NOTES = {
    # Known unfinished points, stated plainly so the list never reads
    # as "formally playable, complete" (Chang 2026-12-16).
    "LEGEND": "戰鬥、存讀檔往返、速度未完",
    "TOUGH": "SC-8850／DIG／速度手感未驗完",
    "BANDIT": "intake，選單文字等未完",
    "SAN": "intake，未完",
    "MACROSS": "intake，未完",
    "KHAN": "實機與長線未驗完",
}

def support_degree(g):
    """Conservative wording: entered the game screen and operable is
    all that is claimed; the full process (mid/late game, battle,
    save/load, ending, real machine) is NOT verified per game."""
    overall = str((g.get("validation") or {}).get("overall") or "")
    note = INCOMPLETE_NOTES.get(g.get("code"))
    if overall == "playable_confirmed_by_user":
        degree = "已進遊戲畫面、可操作（實機確認）；未檢驗全過程"
    elif overall == "playable_headless":
        degree = "已進遊戲畫面、可操作（headless）；未檢驗全過程"
    else:
        degree = "未完：已進遊戲畫面、可操作程度有限；未檢驗全過程"
    if note:
        degree += f"（{note}）"
    return degree

def render_support_markdown(db, root=ROOT):
    sup = supported_games(db, root)
    lines = [SUPPORT_BEGIN, "## 目前支援清單（support）", "",
             "目前支援清單內的遊戲，皆已確認可進入遊戲畫面並操作；"
             "惟尚未完整檢驗全程流程，個別遊戲可能仍有未完成之處。"
             "本清單不是「正式可玩完成品」清單；列入只表示 GameDB 有記錄、"
             "且 `engines\\` 裡有對應引擎，F1「輔助」能匯入並啟動。"
             "未檢驗全程包含中後期、戰鬥、存讀檔、結局、實機手感；"
             "未完的款項在程度欄標明。"
             "不在清單上的遊戲目前未支援，F1「輔助」不會匯入"
             "原因寫進 log，input 複本保留。", ""]
    for plat, label in (("DOS", "DOS"), ("PC98", "PC-98")):
        lines += [f"### {label}（{len(sup[plat])} 款）", "",
                  "| 代號 | 中文名 | 目前程度 |", "|---|---|---|"]
        for g in sup[plat]:
            title = str(g.get("title_cht") or g["code"]).replace("|", "／")
            lines.append(f"| {g['code']} | {title} | {support_degree(g)} |")
        lines.append("")
    lines.append(SUPPORT_END)
    return "\n".join(lines) + "\n", sup

def update_readme_support(root=ROOT):
    db = load_db()
    block, sup = render_support_markdown(db, root)
    readme = Path(root) / "README.md"
    text = readme.read_text(encoding="utf-8") if readme.exists() else "# RetroDOS recomp\n"
    if SUPPORT_BEGIN in text and SUPPORT_END in text:
        a = text.index(SUPPORT_BEGIN); b = text.index(SUPPORT_END) + len(SUPPORT_END)
        text = text[:a] + block.rstrip("\n") + text[b:]
    elif "\n感謝 " in text:  # keep thanks/license last
        a = text.index("\n感謝 ")
        text = text[:a] + "\n" + block + text[a:]
    else:
        text = text.rstrip("\n") + "\n\n" + block
    readme.write_text(text, encoding="utf-8")
    return sup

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
        # Code in a filename (BANDIT_A.FDI) breaks ties when the detect
        # file is shared (KOEI.COM: KOUKAI1 and BANDIT both carry it,
        # now visible because image contents are peeked).
        if any(n.startswith(g["code"] + "_") or n.startswith(g["code"] + ".")
               for n in names_u): score += 8
        if score:
            if has_pc98_img and g["platform"] == "PC98": score += 5
            if has_le and g["platform"] == "DOS": score += 5
            matches.append((score, g))
    matches.sort(key=lambda x: -x[0])
    return matches

def plat_dir(plat):
    return "pc98" if str(plat).upper().startswith("PC98") else "dos"

# ---------- PC-98 disk image extraction (FDI/HDI/HDM/D88) ----------
# Same reading rules as the engines' runtime/disk.c (port of
# rusty-bin tools/pc98disk.py): HDI first PC-98 partition, FDI Anex86
# header, D88 sector flattening, HDM raw; FAT12/16; PC-98 2HD floppies
# whose sector 0 is IPL code with no BPB get the standard 2HD geometry
# (verified byte-identical extraction on BANDIT_A.FDI / TEK_A.FDI).
# Only real files are written out; free clusters / unused image space
# are dropped, which is the space saving Chang asked for.
PC98_EXTRACT_EXT = {".fdi", ".hdi", ".hdm", ".d88"}

class DiskFormatError(Exception):
    pass

def _d88_flat(data):
    if len(data) < 0x2B0:
        raise DiskFormatError("D88 檔太小，不是有效映像")
    flat = bytearray()
    for track_offset in struct.unpack_from("<164I", data, 0x20):
        if not track_offset:
            continue
        if track_offset + 16 > len(data):
            raise DiskFormatError("D88 track offset 超出檔案")
        sectors, pos = [], track_offset
        count = struct.unpack_from("<H", data, pos + 4)[0]
        for _ in range(count):
            if pos + 16 > len(data):
                raise DiskFormatError("D88 sector header 超出檔案")
            record = data[pos + 2]
            size = struct.unpack_from("<H", data, pos + 0x0E)[0]
            payload = data[pos + 16:pos + 16 + size]
            if len(payload) != size:
                raise DiskFormatError("D88 sector 資料不完整")
            sectors.append((record, payload))
            pos += 16 + size
        for _record, payload in sorted(sectors):
            flat += payload
    if not flat:
        raise DiskFormatError("D88 裡沒有 sector 資料")
    return bytes(flat)

def _hdi_partition(data):
    if len(data) < 0x1C:
        raise DiskFormatError("HDI 檔太小，不是有效映像")
    header_size, data_size, sector_size, sectors, heads = \
        struct.unpack_from("<5I", data, 8)
    if header_size > len(data) or not sector_size or not sectors or not heads:
        raise DiskFormatError("HDI header 不正確")
    data_size = min(data_size, len(data) - header_size)
    body = data[header_size:header_size + data_size]
    table = body[sector_size:sector_size + 512]
    for i in range(len(table) // 32):
        entry = table[i * 32:(i + 1) * 32]
        if not entry[0]:
            continue
        start_sector, start_head, start_cylinder = \
            struct.unpack_from("<BBH", entry, 8)
        lba = (start_cylinder * heads + start_head) * sectors + start_sector
        return body, lba * sector_size
    raise DiskFormatError("HDI 裡找不到 PC-98 partition table")

def _fdi_body(data):
    if len(data) < 0x1C:
        raise DiskFormatError("FDI 檔太小，不是有效映像")
    header_size, data_size = struct.unpack_from("<2I", data, 8)
    if not header_size or header_size >= len(data):
        raise DiskFormatError("FDI header 不正確")
    if not data_size or data_size > len(data) - header_size:
        data_size = len(data) - header_size
    return data[header_size:header_size + data_size]

def _dos_name(raw):
    if raw[0] == 0x05:
        raw = b"\xe5" + raw[1:]
    base = raw[:8].decode("cp932", errors="replace").rstrip()
    ext = raw[8:11].decode("cp932", errors="replace").rstrip()
    return f"{base}.{ext}" if ext else base

class _FatVolume:
    def __init__(self, image, offset=0):
        self.image, self.offset = image, offset
        boot = image[offset:offset + 512]
        if len(boot) < 512:
            raise DiskFormatError("映像太小，沒有 FAT boot sector")
        (bps, spc, reserved, fats, root_entries, total, _media, spf) = \
            struct.unpack_from("<HBHBHHBH", boot, 0x0B)
        if bps not in (256, 512, 1024, 2048) or not spc or not fats \
                or not reserved or not spf or not root_entries:
            # PC-98 2HD IPL disk: no BPB, standard geometry instead.
            if offset == 0 and len(image) >= 1232 * 1024 \
                    and image[1024:1027] in (b"\xfe\xff\xff", b"\xff\xff\xff"):
                bps, spc, reserved, fats = 1024, 1, 1, 2
                root_entries, total, spf = 192, 1232, 2
            else:
                raise DiskFormatError(
                    "找不到 FAT 檔案系統（可能是自訂開機的非 FAT 映像，"
                    "解不出檔案；舊映像放 GAME 仍可相容啟動）")
        if not total:
            total = struct.unpack_from("<I", boot, 0x20)[0]
        self.bps, self.spc = bps, spc
        self.fat_start = reserved
        self.root_start = reserved + fats * spf
        self.root_sectors = (root_entries * 32 + bps - 1) // bps
        self.data_start = self.root_start + self.root_sectors
        if not total or self.data_start >= total:
            raise DiskFormatError("FAT 幾何不正確")
        self.cluster_count = (total - self.data_start) // spc
        self.fat12 = self.cluster_count < 4085
        self.fat = self._sectors(self.fat_start, spf)
        self.root = self._sectors(self.root_start, self.root_sectors)
        if len(self.fat) < spf * bps or len(self.root) < self.root_sectors * bps:
            raise DiskFormatError("映像不完整，FAT／根目錄超出檔案")

    def _sectors(self, sector, count):
        start = self.offset + sector * self.bps
        return self.image[start:start + count * self.bps]

    def _next(self, cluster):
        if self.fat12:
            pos = cluster + cluster // 2
            if pos + 2 > len(self.fat):
                raise DiskFormatError("FAT chain 超出範圍")
            value = struct.unpack_from("<H", self.fat, pos)[0]
            return value >> 4 if cluster & 1 else value & 0x0FFF
        if cluster * 2 + 2 > len(self.fat):
            raise DiskFormatError("FAT chain 超出範圍")
        return struct.unpack_from("<H", self.fat, cluster * 2)[0]

    def _chain(self, first):
        chunks, cluster, seen = [], first, set()
        end = 0xFF8 if self.fat12 else 0xFFF8
        while 2 <= cluster < end:
            if cluster in seen or cluster - 2 >= self.cluster_count:
                raise DiskFormatError(f"FAT chain 損壞（cluster {cluster}）")
            seen.add(cluster)
            sector = self.data_start + (cluster - 2) * self.spc
            chunk = self._sectors(sector, self.spc)
            if len(chunk) != self.spc * self.bps:
                raise DiskFormatError("映像不完整，檔案資料超出檔案")
            chunks.append(chunk)
            cluster = self._next(cluster)
        return b"".join(chunks)

    def walk(self, table=None, prefix=""):
        """[(relative path, is_dir, size, first_cluster)] recursively."""
        if table is None:
            table = self.root
        out = []
        for pos in range(0, len(table) - 31, 32):
            raw = table[pos:pos + 32]
            if raw[0] == 0x00:
                break
            if raw[0] == 0xE5 or raw[11] == 0x0F:  # deleted / long name
                continue
            name = _dos_name(raw[:11])
            if name in (".", "..") or raw[11] & 0x08:  # volume label
                continue
            first, size = struct.unpack_from("<HI", raw, 26)
            is_dir = bool(raw[11] & 0x10)
            out.append((prefix + name, is_dir, size, first))
            if is_dir and first >= 2:
                out.extend(self.walk(self._chain(first), prefix + name + "/"))
        return out

    def read_file(self, first, size):
        if not size:
            return b""
        data = self._chain(first)
        if len(data) < size:
            raise DiskFormatError("檔案資料不完整（FAT chain 太短）")
        return data[:size]

def open_pc98_image(data, name):
    ext = Path(name).suffix.lower()
    if ext == ".hdi":
        body, offset = _hdi_partition(data)
        return _FatVolume(body, offset)
    if ext == ".fdi":
        return _FatVolume(_fdi_body(data))
    if ext == ".d88":
        return _FatVolume(_d88_flat(data))
    return _FatVolume(data)  # .hdm raw

def peek_pc98_image(data, name):
    """[(path, size)] of real files inside; raises DiskFormatError."""
    vol = open_pc98_image(data, name)
    files = [(rel, size) for rel, is_dir, size, _first in vol.walk()
             if not is_dir]
    if not files:
        raise DiskFormatError("映像裡解不出任何檔案（空片或非 FAT）")
    return files

def _safe_rel(rel):
    parts = []
    for part in rel.split("/"):
        part = re.sub(r'[<>:"|?*\x00-\x1f]', "_", part).rstrip(". ")
        if part in ("", ".", ".."):
            raise DiskFormatError(f"映像內路徑不安全：{rel}")
        parts.append(part)
    return parts

def extract_pc98_image(data, name, dest):
    """Write the image's real files into dest; never keep the image.

    Same-path conflicts keep the FIRST copy (engine disk.c rule: A disk
    before B disk), identical copies are skipped, differing copies are
    reported as conflicts instead of silently overwriting.
    Returns per-image stats for GameDB / status / log.
    """
    vol = open_pc98_image(data, name)
    entries = vol.walk()
    files = [e for e in entries if not e[1]]
    if not files:
        raise DiskFormatError("映像裡解不出任何檔案（空片或非 FAT）")
    dest = Path(dest)
    stats = {"name": name, "size": len(data), "image_files": len(files),
             "written_files": 0, "skipped_same": 0, "extracted_size": 0,
             "conflicts": []}
    for rel, is_dir, _size, _first in entries:
        if is_dir:
            dest.joinpath(*_safe_rel(rel)).mkdir(parents=True, exist_ok=True)
    for rel, _is_dir, size, first in files:
        out = dest.joinpath(*_safe_rel(rel))
        payload = vol.read_file(first, size)
        if out.exists():
            if out.stat().st_size == size and sha16(out) == sha16_bytes(payload):
                stats["skipped_same"] += 1
                stats["extracted_size"] += size
            else:
                stats["conflicts"].append(rel)  # first copy wins
            continue
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(payload)
        stats["written_files"] += 1
        stats["extracted_size"] += size
    # An old whole-image copy of this same image in the game folder is
    # exactly the wasted space this replaces; remove only that file.
    old = dest / name
    if old.exists() and old.is_file():
        old.unlink()
        stats["removed_old_image"] = True
    return stats

def _mb(n):
    return f"{n / 1048576:.1f} MB" if n >= 1048576 else f"{n // 1024} KB"

# ---------- plan ----------
def _peek_images(items):
    """items: [(name, bytes)] -> (inner names, file count, bytes, error)"""
    names, count, total, error = [], 0, 0, None
    for name, data in items:
        try:
            files = peek_pc98_image(data, name)
        except Exception as e:
            error = f"{name} 解出失敗：{e}"
            continue
        names += [rel for rel, _size in files]
        count += len(files)
        total += sum(size for _rel, size in files)
    return names, count, total, error


# ---------- old RetroDOS directory reorganise ----------
def _db_game(db, code, plat=None):
    code=str(code).upper()
    for g in db.get("games",[]):
        if g["code"].upper()==code and (not plat or str(g.get("platform") or "").upper()==str(plat).upper()):
            return g
    return None

def _force_game_plan(plan, code, plat, db):
    g=_db_game(db,code,plat) or _db_game(db,code)
    if g:
        plan=dict(plan); plan["code"]=g["code"]; plan["platform"]=g["platform"]
        plan["matched"]=True; plan["dest"]=f"GAME/{plat_dir(g['platform'])}/{g['code']}/"
        if plan.get("media_kind")=="image":
            plan["dest"]+=Path(plan["src"]).name
    plan["no_overwrite"]=True
    return plan

def _game_subplans(game_root, db):
    out=[]
    if not game_root or not Path(game_root).is_dir(): return out
    game_root=Path(game_root)
    for plat_name,plat in (("dos","DOS"),("pc98","PC98")):
        d=game_root/plat_name
        if d.is_dir():
            for code_dir in sorted(x for x in d.iterdir() if x.is_dir()):
                if any(x.is_file() and x.name!="PUT-FILES-HERE.txt" for x in code_dir.rglob("*")):
                    out.append(_force_game_plan(plan_path(code_dir,db),code_dir.name,plat,db))
    for code_dir in sorted(x for x in game_root.iterdir() if x.is_dir() and x.name.lower() not in ("dos","pc98")):
        if any(x.is_file() and x.name!="PUT-FILES-HERE.txt" for x in code_dir.rglob("*")):
            g=_db_game(db,code_dir.name)
            out.append(_force_game_plan(plan_path(code_dir,db),code_dir.name,(g or {}).get("platform"),db))
    return out

def _old_root_plan(p, db):
    p=Path(p); base=None; game_root=None
    if (p/"GAME").is_dir(): base,game_root=p,p/"GAME"
    elif p.name.upper()=="GAME": game_root=p
    elif (p/"dos").is_dir() or (p/"pc98").is_dir(): game_root=p
    elif p.name.lower() in ("dos","pc98"):
        plat="DOS" if p.name.lower()=="dos" else "PC98"; subs=[]
        for code_dir in sorted(x for x in p.iterdir() if x.is_dir()):
            if any(x.is_file() and x.name!="PUT-FILES-HERE.txt" for x in code_dir.rglob("*")):
                subs.append(_force_game_plan(plan_path(code_dir,db),code_dir.name,plat,db))
        if subs:
            return {"src":str(p),"kind":"old-root","code":None,"platform":"-","matched":True,"files":sum(x.get("files",0) for x in subs),"dest":"GAME/dos|pc98/<code>/","media_kind":"dir","subplans":subs,"no_overwrite":True}
    else:
        cands=[]
        for d in p.rglob("GAME"):
            if d.is_dir() and len(d.relative_to(p).parts)<=3 and ((d/"dos").is_dir() or (d/"pc98").is_dir()):
                cands.append(d)
        if len(cands)==1: game_root=cands[0]; base=game_root.parent
    subs=[]
    if game_root is not None:
        subs=_game_subplans(game_root,db)
        if base is not None:
            rom=base/"engines"/"rom"
            if rom.is_dir():
                for f in sorted(x for x in rom.rglob("*") if x.is_file() and x.name!="PUT-FILES-HERE.txt"):
                    kind,dest=classify_name(f.name,f.stat().st_size)
                    if kind in ("mt32","bios","font"):
                        subs.append({"src":str(f),"kind":"copy-file","code":None,"platform":"-","matched":True,"files":1,"dest":f"{dest}/{f.name}","media_kind":"support","no_overwrite":True,"support_kind":kind})
            for name in ("saves","Info"):
                d=base/name
                if d.is_dir() and any(x.is_file() and x.name!="PUT-FILES-HERE.txt" for x in d.rglob("*")):
                    subs.append({"src":str(d),"kind":"copy-tree","code":None,"platform":"-","matched":True,"files":sum(1 for x in d.rglob("*") if x.is_file()),"dest":name+"/","media_kind":"support","no_overwrite":True})
        if subs:
            return {"src":str(p),"kind":"old-root","code":None,"platform":"-","matched":True,
                    "files":sum(x.get("files",0) for x in subs),"dest":"GAME/dos|pc98/<code>/",
                    "media_kind":"dir","subplans":subs,"no_overwrite":True}
    # Generic folder containing several game folders: split, never
    # treat the whole container as one game (the reported bug).
    child=[]
    for d in sorted(x for x in p.iterdir() if x.is_dir()):
        try: pl=plan_path(d,db)
        except Exception: continue
        if pl.get("matched") and pl.get("code"): child.append(_force_game_plan(pl,pl["code"],pl["platform"],db))
    if len({x["code"] for x in child})>=2:
        return {"src":str(p),"kind":"old-root","code":None,"platform":"-","matched":True,
                "files":sum(x.get("files",0) for x in child),"dest":"GAME/dos|pc98/<code>/",
                "media_kind":"dir","subplans":child,"no_overwrite":True}
    return None

def _safe_write(dest, data):
    dest=Path(dest)
    if dest.exists():
        return "same" if dest.read_bytes()==data else "conflict"
    dest.parent.mkdir(parents=True,exist_ok=True); dest.write_bytes(data); return "copied"

def _safe_copy_file(src,dest):
    src,dest=Path(src),Path(dest)
    if dest.exists():
        return "same" if sha16(src)==sha16(dest) else "conflict"
    dest.parent.mkdir(parents=True,exist_ok=True); shutil.copy2(src,dest); return "copied"

def _safe_copy_tree(src,dest,skip=()):
    src,dest=Path(src),Path(dest); copied=same=0; conflicts=[]
    for f in sorted(x for x in src.rglob("*") if x.is_file()):
        rel=f.relative_to(src)
        if str(rel) in skip or rel.as_posix() in skip: continue
        r=_safe_copy_file(f,dest/rel)
        if r=="copied": copied+=1
        elif r=="same": same+=1
        else: conflicts.append(rel.as_posix())
    return copied,same,conflicts

def plan_path(p, db):
    """Return a plan dict; no filesystem writes."""
    p = Path(p)
    if p.is_dir():
        old=_old_root_plan(p,db)
        if old: return old
        files = [x for x in sorted(p.rglob("*")) if x.is_file()]
        names = [str(x.relative_to(p)) for x in files]
        has_img = any(x.suffix.lower() in PC98_IMG for x in files)
        has_le = any(mz_kind(open(x, "rb").read(4096), open(x, "rb").read())
                     .startswith("MZ+LE") for x in files
                     if x.suffix.lower() == ".exe")
        # PC-98 images inside the folder are extracted to real files,
        # not copied whole; peek inside for detection + file count.
        img_files = [x for x in files
                      if x.suffix.lower() in PC98_EXTRACT_EXT]
        inner, inner_count, inner_size, img_error = _peek_images(
            [(x.name, x.read_bytes()) for x in sorted(img_files)])
        m = detect(names + inner, db, has_img, has_le)
        # Zips inside the folder (Chang 2026-12-17: 目錄內有 zip 呢):
        # peek into each one.  A zip that identifies as the same game
        # as the loose files -- or, when the loose files identify as
        # nothing, the one game the folder's zips identify as -- is
        # extracted on import instead of copied in as a dead .zip.
        zip_infos = []
        for zf in sorted(x for x in files if x.suffix.lower() == ".zip"):
            try:
                with zipfile.ZipFile(zf) as z:
                    infos = [i for i in z.infolist() if not i.is_dir()]
                    znames = [i.filename for i in infos]
                    z_enc = any(i.flag_bits & 0x1 for i in infos)
                    z_img = any(Path(n).suffix.lower() in PC98_IMG
                                for n in znames)
                    z_le = False
                    if not z_enc:
                        for i in infos:
                            if i.filename.lower().endswith(".exe") \
                                    and i.file_size < 8_000_000:
                                data = z.read(i)
                                if mz_kind(data[:4096], data) \
                                        .startswith("MZ+LE"):
                                    z_le = True; break
                    z_support = []
                    for i in infos:
                        k, d = classify_name(Path(i.filename).name,
                                             i.file_size)
                        if k in ("mt32", "bios", "font"):
                            z_support.append(
                                {"member": i.filename, "kind": k,
                                 "dest": f"{d}/{Path(i.filename).name}"})
            except Exception:
                continue  # unreadable zip: copied as-is, like before
            zm = detect(znames, db, z_img, z_le)
            zip_infos.append({"rel": str(zf.relative_to(p)),
                              "names": znames, "encrypted": z_enc,
                              "support": z_support,
                              "match": zm[0][1] if zm else None})
        extract_zips, zip_error, support_members = [], None, []
        if m:
            code, plat = m[0][1]["code"], m[0][1]["platform"]
            for zi in zip_infos:
                if zi["match"] and zi["match"]["code"] == code \
                        and not zi["encrypted"]:
                    extract_zips.append(zi["rel"])
                    support_members += zi["support"]
        else:
            matched = [zi for zi in zip_infos if zi["match"]]
            codes = {zi["match"]["code"] for zi in matched}
            if len(codes) == 1:
                game = matched[0]["match"]
                code, plat = game["code"], game["platform"]
                m = [(0, game)]
                for zi in matched:
                    if zi["encrypted"]:
                        zip_error = (f"目錄內 zip {Path(zi['rel']).name} "
                                     "有加密，輔助無法解壓；請先自行解壓"
                                     "成目錄再拖進來，或換未加密 zip")
                    else:
                        extract_zips.append(zi["rel"])
                        support_members += zi["support"]
            elif len(codes) > 1:
                code = "UNKNOWN-" + p.name.upper()
                plat = "PC98" if has_img else "DOS?"
                zip_error = ("目錄內 zip 分別判定為不同遊戲（"
                             + "、".join(sorted(codes))
                             + "）；請把 zip 分開拖入，一次一款")
            else:
                code = "UNKNOWN-" + p.name.upper()
                plat = "PC98" if has_img else "DOS?"
        extracted_members = sum(len(zi["names"]) for zi in zip_infos
                                if zi["rel"] in extract_zips)
        plan = {"src": str(p), "kind": "game-dir", "code": code,
                "platform": plat, "matched": bool(m),
                "files": (len(files) - len(img_files) + inner_count
                          - len(extract_zips) + extracted_members),
                "dest": f"GAME/{plat_dir(plat)}/{code}/", "media_kind": "dir"}
        if extract_zips:
            plan["extract_zips"] = extract_zips
            plan["support_members"] = support_members
        if zip_error:
            plan["error"] = zip_error + "；input 複本保留，修正後重新拖入或重開 F1 會自動重試"
        if img_files and plat_dir(plat) == "pc98":
            plan["extract_images"] = [str(x.relative_to(p))
                                      for x in sorted(img_files)]
            plan["source_size"] = sum(x.stat().st_size for x in img_files)
            plan["extracted_size"] = inner_size
            if img_error:
                plan["error"] = img_error + "；input 複本保留，修正後重新拖入或重開 F1 會自動重試"
        return plan
    kind, dest = classify_name(p.name, p.stat().st_size if p.exists() else 0)
    if kind in ("mt32", "bios", "font"):
        return {"src": str(p), "kind": kind, "code": None, "platform": "-",
                "matched": True, "files": 1, "dest": f"{dest}/{p.name}",
                "media_kind": "support"}
    if kind == "image":
        if p.suffix.lower() in PC98_EXTRACT_EXT:
            # Extract real files to GAME/pc98/<CODE>/; do not keep the
            # whole image (HDI unused space is the waste Chang flagged).
            data = p.read_bytes()
            inner, count, total, error = _peek_images([(p.name, data)])
            m = detect([p.name] + inner, db, True)
            code = m[0][1]["code"] if m else "UNKNOWN-" + p.stem.upper()
            plat = m[0][1]["platform"] if m else "PC98"
            plan = {"src": str(p), "kind": "image", "code": code,
                    "platform": plat, "matched": bool(m), "files": count,
                    "dest": f"GAME/{plat_dir(plat)}/{code}/",
                    "media_kind": "dir", "extract_images": [p.name],
                    "source_size": len(data), "extracted_size": total}
            if error:
                plan["error"] = error + "；input 複本保留，修正後重新拖入或重開 F1 會自動重試"
            return plan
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
            encrypted = any(i.flag_bits & 0x1 for i in infos if not i.is_dir())
            if encrypted:
                m = detect(names, db, has_img, False)
                code = m[0][1]["code"] if m else "UNKNOWN-" + p.stem.upper()
                plat = m[0][1]["platform"] if m else "DOS?"
                return {"src": str(p), "kind": "encrypted-zip", "code": code,
                        "platform": plat, "matched": bool(m), "files": len(names),
                        "dest": f"GAME/{plat_dir(plat)}/{code}/",
                        "media_kind": "dir", "support_members": support,
                        "error": "zip 有加密，輔助無法解壓；請先自行解壓成目錄再拖進來，或換未加密 zip"}
            has_le = False
            for i in infos:
                if i.filename.lower().endswith(".exe") and i.file_size < 8_000_000:
                    data = z.read(i)
                    if mz_kind(data[:4096], data).startswith("MZ+LE"):
                        has_le = True; break
            # PC-98 images in the zip: extracted to real files on
            # import, the image member itself is not kept in GAME.
            img_members = sorted(
                (i for i in infos if not i.is_dir()
                 and Path(i.filename).suffix.lower() in PC98_EXTRACT_EXT),
                key=lambda i: Path(i.filename).name)
            inner, inner_count, inner_size, img_error = _peek_images(
                [(Path(i.filename).name, z.read(i)) for i in img_members])
            img_names = [i.filename for i in img_members]
            img_source = sum(i.file_size for i in img_members)
        m = detect(names + inner, db, has_img, has_le)
        if m:
            code, plat = m[0][1]["code"], m[0][1]["platform"]
            plan = {"src": str(p), "kind": "game-zip", "code": code,
                    "platform": plat, "matched": True,
                    "files": len(names) - len(img_names) + inner_count,
                    "dest": f"GAME/{plat_dir(plat)}/{code}/",
                    "media_kind": "dir", "support_members": support}
            if img_names and plat_dir(plat) == "pc98":
                plan["extract_images"] = img_names
                plan["source_size"] = img_source
                plan["extracted_size"] = inner_size
                if img_error:
                    plan["error"] = img_error + "；input 複本保留，修正後重新拖入或重開 F1 會自動重試"
            return plan
        if support and len(support) >= max(1, len(names) - 2):
            return {"src": str(p), "kind": "support-zip", "code": None,
                    "platform": "-", "matched": True, "files": len(names),
                    "dest": "engines/ (extract support only)",
                    "media_kind": "support", "support_members": support}
        code = "UNKNOWN-" + p.stem.upper()
        plan = {"src": str(p), "kind": "game-zip", "code": code,
                "platform": "PC98" if has_img else "DOS?", "matched": False,
                "files": len(names) - len(img_names) + inner_count,
                "dest": f"GAME/{'pc98' if has_img else 'dos'}/{code}/",
                "media_kind": "dir", "support_members": support}
        if img_names and has_img:
            plan["extract_images"] = img_names
            plan["source_size"] = img_source
            plan["extracted_size"] = inner_size
            if img_error:
                plan["error"] = img_error + "；input 複本保留，修正後重新拖入或重開 F1 會自動重試"
        return plan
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

def record_game(db, plan, media_path, extract_stats=None, dest_dir=None):
    rec = next((g for g in db["games"] if g["code"] == plan["code"]
                and str(g.get("platform") or "").upper()
                == str(plan["platform"]).upper()), None)
    if rec is None:
        rec = next((g for g in db["games"] if g["code"] == plan["code"]), None)
    if rec is None:
        rec = {"platform": "PC98" if plat_dir(plan["platform"])=="pc98" else "DOS", "code": plan["code"],
               "title_cht": plan["code"], "status": "intake", "engine": None,
               "identity": {"detect_file": None},
               "note": "imported via 輔助匯入; fill from real files, do not guess"}
        db["games"] = sorted(db["games"] + [rec],
                             key=lambda g: (g["platform"], g["code"]))
    rec["imported"] = True
    files = plan["files"]
    if dest_dir is not None and Path(dest_dir).is_dir():
        files = sum(1 for x in Path(dest_dir).rglob("*") if x.is_file())
    media = {"kind": plan["media_kind"], "path": media_path, "files": files}
    if extract_stats:
        # PC-98 image extraction record: where the files came from and
        # how much space dropping the whole image saved.  Merged by
        # image name so importing disk B later keeps disk A's record.
        old = (rec.get("media") or {}).get("source_images") or []
        by_name = {s["name"]: s for s in old}
        for s in extract_stats:
            by_name[s["name"]] = {
                "name": s["name"], "size": s["size"],
                "extracted_files": s["written_files"] + s["skipped_same"],
                "extracted_size": s["extracted_size"]}
            if s["conflicts"]:
                by_name[s["name"]]["conflicts_kept_first"] = s["conflicts"]
        source_images = [by_name[k] for k in sorted(by_name)]
        media["source_images"] = source_images
        media["source_size"] = sum(s["size"] for s in source_images)
        media["extracted_size"] = sum(s["extracted_size"]
                                      for s in source_images)
        media["saved_size"] = max(0, media["source_size"]
                                  - media["extracted_size"])
    rec["media"] = media
    return rec

def import_plan(plan, db, root):
    src = Path(plan["src"]); ensure_dirs(root)
    if plan["kind"] == "unknown":
        return "skipped (unknown, not imported)"
    if plan["kind"] == "encrypted-zip":
        raise RuntimeError(plan.get("error", "zip 有加密，無法解壓"))
    if plan["kind"] == "old-root":
        done=[]; failed=[]
        for sub in plan.get("subplans",[]):
            try: done.append(import_plan(sub,db,root))
            except Exception as e: failed.append(f"{sub.get('code') or Path(sub['src']).name}: {e}")
        log_event(f"old-root reorganised done={len(done)} failed={len(failed)} src={src}")
        if failed:
            raise RuntimeError("舊目錄重整部分失敗（成功的不重覆寫）："+"; ".join(failed))
        return "🟢 舊目錄重整完成："+"; ".join(done)
    if plan["kind"] in ("copy-file","copy-tree"):
        dest=root/plan["dest"]
        if plan["kind"]=="copy-file":
            r=_safe_copy_file(src,dest)
            if plan.get("support_kind") and r!="conflict":
                record_support(db,plan["support_kind"],plan["dest"],src.stat().st_size,sha16(src))
            log_event(f"copy-file {src} -> {plan['dest']} {r}")
            return f"🟢 {plan['dest']}（{r}，衝突不覆寫）" if r=="conflict" else f"🟢 {plan['dest']}"
        copied,same,conflicts=_safe_copy_tree(src,dest)
        log_event(f"copy-tree {src} -> {plan['dest']} copied={copied} same={same} conflicts={conflicts}")
        return f"🟢 {plan['dest']} 複製{copied}檔、相同{same}檔"+(f"、衝突保留原檔：{', '.join(conflicts)}" if conflicts else "")
    if plan["kind"] in ("mt32", "bios", "font"):
        dest = root / plan["dest"]; dest.parent.mkdir(parents=True, exist_ok=True)
        if plan.get("no_overwrite"):
            r=_safe_copy_file(src,dest)
            if r=="conflict": return f"🟢 {plan['dest']} 已有不同內容，保留原檔不覆寫"
        else: shutil.copy2(src, dest)
        record_support(db, plan["kind"], plan["dest"], src.stat().st_size, sha16(src))
        return f"support -> {plan['dest']}"
    if plan["kind"] == "support-zip":
        with zipfile.ZipFile(src) as z:
            for s in plan["support_members"]:
                dest = root / s["dest"]; dest.parent.mkdir(parents=True, exist_ok=True)
                data = z.read(s["member"]); dest.write_bytes(data)
                record_support(db, s["kind"], s["dest"], len(data), sha16_bytes(data))
        return f"support zip -> {len(plan['support_members'])} files into engines/"
    if plan.get("error"):
        # e.g. a PC-98 image that cannot be extracted (non-FAT custom
        # boot disk), an encrypted zip inside the folder, or zips of
        # different games in one folder: fail honestly with that
        # reason, keep the input copy for retry, write nothing.
        raise RuntimeError(plan["error"])
    # game: verify engine pool first; missing engine = fail, input retained for retry
    eng = engine_for(plan, db)
    if not eng:
        # No GameDB record / no engine (e.g. Falcon 3): fail honestly BEFORE
        # extracting anything.  Never fake "done" for a game that cannot run.
        raise RuntimeError(
            f"沒有對應引擎：{plan['code']} 未對應 GameDB 或尚未支援，"
            f"判定 {plan['platform']}、{plan['files']} 檔；不能 build、還不能玩。"
            "input 複本保留，等支援後重開 F1 會自動重試，或按 Backspace 取消刪除複本")
    if not (root / eng).exists():
        raise FileNotFoundError(f"引擎池缺少 {eng}，input 複本保留，補齊後重開 F1 會自動重試")
    dest = root / plan["dest"]
    extract_stats = []
    extract_set = set(plan.get("extract_images") or [])
    if plan["kind"] == "game-zip":
        dest.mkdir(parents=True, exist_ok=True)  # merge, never wipe a game
        with zipfile.ZipFile(src) as z:
            members = [i for i in z.infolist() if not i.is_dir() and ".." not in Path(i.filename).parts]
            # strip a single common top folder (GAME.zip/GAME/...) if present
            tops = {Path(i.filename).parts[0] for i in members if Path(i.filename).parts}
            strip = tops.pop() if len(tops) == 1 and all(
                len(Path(i.filename).parts) > 1 for i in members) else None
            for i in members:
                if i.filename in extract_set:
                    continue  # PC-98 image: extracted below, not kept
                parts = Path(i.filename).parts
                if strip and parts and parts[0] == strip: parts = parts[1:]
                if not parts or ".." in parts: continue  # zip-slip guard
                out = dest.joinpath(*parts)
                if plan.get("no_overwrite"): _safe_write(out,z.read(i))
                else:
                    out.parent.mkdir(parents=True, exist_ok=True); out.write_bytes(z.read(i))
            for member in sorted(extract_set,
                                 key=lambda n: Path(n).name):
                extract_stats.append(extract_pc98_image(
                    z.read(member), Path(member).name, dest))
            # support members also copied to engines/ (game copy stays too)
            for s in plan.get("support_members", []):
                d = root / s["dest"]; d.parent.mkdir(parents=True, exist_ok=True)
                data = z.read(s["member"]); d.write_bytes(data)
                record_support(db, s["kind"], s["dest"], len(data),
                               sha16_bytes(data))
    elif plan["kind"] == "game-dir":
        dest.mkdir(parents=True, exist_ok=True)
        zip_set = set(plan.get("extract_zips") or [])
        skip = extract_set | zip_set
        def _ignore(dirpath, names):
            rel = Path(dirpath).relative_to(src)
            return [n for n in names
                    if str(rel / n) in skip
                    or (rel / n).as_posix() in skip]
        if plan.get("no_overwrite"):
            _safe_copy_tree(src,dest,skip)
        else:
            shutil.copytree(src, dest, dirs_exist_ok=True,
                            ignore=_ignore if skip else None)  # merge
        for rel in sorted(extract_set, key=lambda n: Path(n).name):
            extract_stats.append(extract_pc98_image(
                (src / rel).read_bytes(), Path(rel).name, dest))
        # Zips inside the folder that identify as this game: extract
        # their contents here; the .zip itself is not kept in GAME.
        for rel in sorted(zip_set):
            with zipfile.ZipFile(src / rel) as z:
                members = [i for i in z.infolist() if not i.is_dir()
                           and ".." not in Path(i.filename).parts]
                tops = {Path(i.filename).parts[0] for i in members
                        if Path(i.filename).parts}
                strip = tops.pop() if len(tops) == 1 and all(
                    len(Path(i.filename).parts) > 1
                    for i in members) else None
                for i in members:
                    if plat_dir(plan["platform"]) == "pc98" and \
                            Path(i.filename).suffix.lower() \
                            in PC98_EXTRACT_EXT:
                        extract_stats.append(extract_pc98_image(
                            z.read(i), Path(i.filename).name, dest))
                        continue
                    parts = Path(i.filename).parts
                    if strip and parts and parts[0] == strip:
                        parts = parts[1:]
                    if not parts or ".." in parts: continue
                    out = dest.joinpath(*parts)
                    if plan.get("no_overwrite"): _safe_write(out,z.read(i))
                    else:
                        out.parent.mkdir(parents=True, exist_ok=True); out.write_bytes(z.read(i))
                for s in plan.get("support_members", []):
                    if s["member"] not in z.namelist():
                        continue
                    d = root / s["dest"]
                    data = z.read(s["member"])
                    if plan.get("no_overwrite"): _safe_write(d,data)
                    else:
                        d.parent.mkdir(parents=True, exist_ok=True); d.write_bytes(data)
                    record_support(db, s["kind"], s["dest"],
                                   len(data), sha16_bytes(data))
    elif plan["kind"] == "image" and extract_set:
        dest.mkdir(parents=True, exist_ok=True)
        extract_stats.append(extract_pc98_image(
            src.read_bytes(), src.name, dest))
    elif plan["kind"] in ("image", "game-file"):
        if plan.get("no_overwrite"): _safe_copy_file(src,dest)
        else:
            dest.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(src, dest)
    (root / "saves" / plan["code"]).mkdir(parents=True, exist_ok=True)
    dest = root / plan["dest"]
    info = root / "Info" / f"{plan['code']}.ini"
    if not info.exists():
        info.write_text(f"[Game]\nCode={plan['code']}\nPlatform={plan['platform']}\n"
                        f"Media={plan['dest']}\n", encoding="utf-8")
    rec = record_game(db, plan, plan["dest"], extract_stats or None,
                      dest if plan["media_kind"] == "dir" else None)
    if eng:
        rec["engine_path"] = eng
    # extract corresponding GameDB record verbatim (+imported/media/engine_path)
    extract = root / "Info" / f"{plan['code']}.gamedb.json"
    extract.write_text(json.dumps(rec, ensure_ascii=False, indent=1), encoding="utf-8")
    log_event(f"imported {plan['code']} platform={plan['platform']} dest={plan['dest']} engine={eng} extract=Info/{plan['code']}.gamedb.json")
    msg = (f"🟢 game -> {plan['dest']} (GameDB imported=true, engine={eng}, "
           f"extract=Info/{plan['code']}.gamedb.json)")
    if extract_stats:
        source = sum(s["size"] for s in extract_stats)
        got = sum(s["extracted_size"] for s in extract_stats)
        written = sum(s["written_files"] + s["skipped_same"]
                      for s in extract_stats)
        conflicts = [c for s in extract_stats for c in s["conflicts"]]
        for s in extract_stats:
            log_event(
                f"pc98 image extracted {s['name']} size={s['size']} "
                f"files={s['written_files']}+{s['skipped_same']}same "
                f"extracted_size={s['extracted_size']} "
                f"conflicts_kept_first={','.join(s['conflicts']) or '-'} "
                f"dest={plan['dest']}")
        msg += (f"；PC-98 映像解出 {written} 檔（{_mb(got)}），"
                f"不保留整顆映像（{_mb(source)}），省約 {_mb(max(0, source - got))}")
        if conflicts:
            msg += f"；同名不同內容保留先到的一份：{', '.join(conflicts)}"
    return msg

# ---------- input work area / status (F1 page) ----------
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
    if plan["kind"] == "encrypted-zip":
        return f"發現遊戲 zip {name}，判定 {plan['platform']}（{plan['code']}），但 zip 有加密，無法解壓；請先自行解壓成目錄再拖進來"
    if plan["kind"] == "old-root":
        names="、".join(x.get("code") or Path(x["src"]).name for x in plan.get("subplans",[]))
        return f"發現舊目錄 {name}，遞迴重整 {len(plan.get('subplans',[]))} 項（{names}）→ GAME\\dos|pc98\\<code>，只複製不刪、衝突不覆寫"
    if plan["kind"] in ("copy-file","copy-tree"):
        return f"發現 {name} → {plan['dest']}（只複製不刪、衝突不覆寫）"
    if plan["kind"] in ("game-dir", "game-zip", "image", "game-file"):
        plat = "PC-98" if plat_dir(plan["platform"]) == "pc98" else "DOS"
        what = {"game-dir": "遊戲目錄", "game-zip": "遊戲 zip",
                "image": "磁碟映像", "game-file": "遊戲主程式"}[plan["kind"]]
        known = plan["code"] if plan["matched"] else plan["code"] + "（未對應 GameDB、沒有引擎，尚不能玩，不會匯入，input 複本保留）"
        line = f"發現{what} {name}，判定 {plat}（{known}）→ {plan['dest']}"
        if plan.get("extract_zips"):
            line += ("；目錄內 zip（"
                     + "、".join(Path(r).name
                                 for r in plan["extract_zips"])
                     + "）解開匯入，zip 本身不留在遊戲目錄")
        if plan.get("extract_images"):
            if plan.get("error"):
                line += f"；{plan['error']}"
            else:
                line += (f"；映像解出 {plan['files']} 檔"
                         f"（約 {_mb(plan.get('extracted_size', 0))}），"
                         f"不保留整顆映像省空間")
        return line
    if plan["kind"] in ("mt32", "bios", "font", "support-zip"):
        label = {"mt32": "MT-32 ROM", "bios": "PC-98 BIOS/字型 ROM",
                 "font": "DOS/V 字型", "support-zip": "ROM/字型 zip"}[plan["kind"]]
        if plan["kind"] == "font" and "pc98" in plan["dest"]:
            label = "PC-98 字型"
        return f"發現 {label} {name}，認識 → {plan['dest']}"
    return f"認不得 {name}，用不到，不會匯入；F1 關閉後刪除 input 複本"

def status_lines(m, tail):
    lines = [describe(it["plan"]) for it in m["items"] if it.get("plan")]
    return lines + tail

def unique_input_name(name):
    cand, i = name, 2
    while (INPUT_DIR / cand).exists():
        stem, suf = Path(name).stem, Path(name).suffix
        cand = f"{stem} ({i}){suf}"; i += 1
    return cand

def stage_paths(paths):
    """Copy dropped items into input/ work area, plan, auto-import."""
    INPUT_DIR.mkdir(parents=True, exist_ok=True)
    m = load_manifest()
    write_status("staging", ["正在複製到 input 工作區…"]); log_event("stage start: " + ", ".join(str(x) for x in paths))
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
        if src.is_dir():
            try: preplan=plan_path(src,load_db())
            except Exception: preplan=None
            if preplan and preplan.get("kind")=="old-root":
                token="__external__"+re.sub(r"[^A-Za-z0-9_-]+","_",src.name)+"-"+hashlib.sha256(str(src.resolve()).encode()).hexdigest()[:8]
                if not any(it.get("staged")==token for it in m["items"]):
                    m["items"].append({"staged":token,"original":str(src),"src_path":str(src),"external":True,"state":"awaiting-confirm","plan":preplan})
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
            try:
                it["plan"] = plan_path(it.get("src_path") or (INPUT_DIR / it["staged"]), db)
            except Exception as e:
                log_event(f"ERROR plan {it['staged']}: {e} input retained for retry")
                it["plan"] = {"src": str(it.get("src_path") or (INPUT_DIR / it["staged"])),
                              "kind": "encrypted-zip", "code": None,
                              "platform": "?", "matched": False, "files": 0,
                              "dest": "(not imported)", "media_kind": "unknown",
                              "error": f"辨識失敗：{e}"}
            it["state"] = "unknown" if it["plan"]["kind"] == "unknown" else "awaiting-confirm"
    save_manifest(m)
    # Auto-import (Chang 2026-12-17): recognised items import right
    # away, no Enter.  Retained error items retry too (the player may
    # have fixed the cause since).  If a build is already running,
    # confirm_import() returns at once and the running build picks
    # these up in its queue loop; status stays "building".
    if any(it["state"] in ("awaiting-confirm", "error")
           for it in m["items"]):
        if LOCK_PATH.exists():
            write_status("building", status_lines(m, [
                "已收到，排隊自動匯入中…可按 F1 關閉，背景繼續。"]),
                [it["plan"] for it in m["items"]])
        confirm_import()
        return load_manifest()
    if m["items"]:
        write_status("error", status_lines(m, [
            "沒有認識的東西，不會匯入。按 F1 關閉，用不到的 input 複本會刪除。"]),
            [it["plan"] for it in m["items"]])
    else:
        write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來，辨識到會自動匯入。"])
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
    if any(it["state"] in ("staged", "awaiting-confirm", "error")
           for it in m["items"]):
        # New manual drops plan + auto-import; retained failures
        # auto-retry on F1 open (no Enter needed).
        return plan_manifest(m)
    if not m["items"]:
        write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來，辨識到會自動匯入。",
                              "也可以先把檔案放進 input 資料夾，再按 F1。"])
    return m

def delete_staged(it):
    if it.get("external"): return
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
    """Background build: import recognised items, clean input copies.

    Loops while new recognised items arrive during the build, so a
    drop made mid-import is queued and imported by this same run."""
    if LOCK_PATH.exists():
        print("aux already running"); return 0
    LOCK_PATH.parent.mkdir(parents=True, exist_ok=True)
    LOCK_PATH.write_text(str(os.getpid()), encoding="utf-8")
    try:
        delay = float(os.environ.get("AUX_TEST_DELAY_SEC", "0") or 0)
        # Re-plan before importing (in the loop below): a retry after
        # fixing/replacing the input copy must not replay a stale plan.
        t0 = time.time(); done = []; first_pass = True
        while True:
          m = load_manifest(); db = load_db()
          for it in m["items"]:
            if it["state"] in ("awaiting-confirm", "error") and it.get("staged"):
                try:
                    it["plan"] = plan_path(it.get("src_path") or (INPUT_DIR / it["staged"]), db)
                except Exception as e:
                    it["plan"] = {"src": str(it.get("src_path") or (INPUT_DIR / it["staged"])),
                                  "kind": "encrypted-zip", "code": None,
                                  "platform": "?", "matched": False,
                                  "files": 0, "dest": "(not imported)",
                                  "media_kind": "unknown",
                                  "error": f"辨識失敗：{e}"}
          # First pass retries retained errors; later passes only
          # take newly dropped items, never loop on a failure.
          todo = [it for it in m["items"]
                  if it["state"] == "awaiting-confirm"
                  or (first_pass and it["state"] == "error")]
          if not todo:
            break
          first_pass = False
          log_event(f"auto-import start items={len(todo)}")
          write_status("building", status_lines(m, ["自動匯入中…（不用按 Enter，可按 F1 關閉，背景繼續）"]),
                       [it["plan"] for it in m["items"]])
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
              except Exception as e:  # keep copy for retry, log it
                  it["state"] = "error"; done.append(f"失敗 {it['staged']}: {e}（input 複本保留，修正後重新拖入或重開 F1 會自動重試）")
                  log_event(f"ERROR {it['staged']}: {e} input retained for retry")
              # Merge items staged by a concurrent drop so saving
              # here never clobbers the queue.
              known = {x.get("staged") for x in m["items"]}
              for x in load_manifest()["items"]:
                  if x.get("staged") not in known:
                      m["items"].append(x)
              save_manifest(m); save_db(db)
        unknown = [it for it in m["items"] if it["state"] == "unknown"]
        elapsed = time.time() - t0
        errors = [it for it in m["items"] if it["state"] == "error"]
        tail = [f"status: {'error' if errors else 'done'}", f"耗時 {elapsed:.2f} 秒"] + done
        log_event(f"auto-import finish state={'error' if errors else 'done'} elapsed={elapsed:.2f}s")
        if unknown:
            tail.append("用不到的還在 input，按 F1 關閉後刪除。")
        write_status("error" if errors else "done", status_lines(m, tail),
                     [it["plan"] for it in m["items"]])
        if CLOSE_FLAG.exists():
            CLOSE_FLAG.unlink()
            close_input(after_build=True)
    finally:
        LOCK_PATH.unlink(missing_ok=True)
    # A drop that landed between the queue loop's last check and the
    # lock release saw the lock and queued; pick it up now.
    m = load_manifest()
    if any(it["state"] == "awaiting-confirm" for it in m["items"]):
        return confirm_import()
    return 0

def close_input(after_build=False):
    """F1 closed: delete unknown input copies; never stop a build."""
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
            kept.append(it)  # queued/failed: keep, auto-retry on F1 open
        elif it["state"] == "error":
            kept.append(it)
    m["items"] = kept
    save_manifest(m)
    if kept:
        write_status("error", status_lines(m, [
            "失敗的 input 複本保留：修正後重開 F1 會自動重試，或按 Backspace 取消並刪除複本。"]),
            [it["plan"] for it in kept])
    else:
        if after_build:
            prev = []
            if STATUS_TXT.exists():
                prev = [l for l in STATUS_TXT.read_text(encoding="utf-8").splitlines()[1:]
                        if l and not l.startswith("用不到的還在 input")]
            write_status("done", prev + ["input 工作區已清理，複本已刪除。"])
        else:
            write_status("idle", ["把遊戲目錄、zip、映像、ROM 或字型拖進來，辨識到會自動匯入。"])
    return 0

def cancel_input():
    if LOCK_PATH.exists():
        print("build running; cannot cancel"); return 0
    m = load_manifest()
    for it in m["items"]:
        delete_staged(it)
    save_manifest({"items": []})
    write_status("idle", ["已取消，input 複本已刪除。",
                          "把遊戲目錄、zip、映像、ROM 或字型拖進來，辨識到會自動匯入。"])
    return 0

def main(argv):
    if "--support-list" in argv:
        sup = update_readme_support()
        print(f"README support list regenerated from gamedb.json + engine pool: "
              f"DOS {len(sup['DOS'])}, PC-98 {len(sup['PC98'])}")
        for plat in ("DOS", "PC98"):
            print(plat + ": " + ", ".join(
                f"{g['code']} {g.get('title_cht') or ''}".strip() for g in sup[plat]))
        return 0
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
        print("Usage: aux_area.py [--dry-run] <folder|zip|image|rom|font> ...")
        print("F1 page: --stage <paths> / --plan-input / --confirm / --close")
        print("README support list: --support-list (generated from gamedb.json + engine pool)")
        print("Windows: press F1 輔助 in RetroDOS and drop files there")
        return 0
    db = load_db()
    plans = [plan_path(p, db) for p in paths]
    print("== 輔助匯入 plan ==")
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
    try:
        sys.exit(main(sys.argv[1:]))
    except Exception as e:  # report the failure in the F1 status, never silent
        try:
            write_status("error", [f"輔助匯入失敗：{e}",
                                   "檔案沒有匯入；按 F1 返回選單，或修正後重開 F1。"])
            log_event(f"ERROR aux main: {e}")
        except Exception:
            pass
        print(f"aux error: {e}", file=sys.stderr)
        sys.exit(1)
