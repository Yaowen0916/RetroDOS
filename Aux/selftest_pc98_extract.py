#!/usr/bin/env python3
"""Synthetic self-test: PC-98 FDI/HDI/HDM/D88 extraction in 輔助.

Builds tiny FAT images in a temp Retro root (no game assets), runs the
real F4 flow (stage -> auto-import, no Enter) and checks: files extracted to
GAME/pc98/<CODE>/, whole image NOT kept, A/B first-copy-wins,
GameDB media kind=dir with source image name/size/extracted size,
non-FAT image fails honestly with log + input retained + retry works.
Run: python3 selftest_pc98_extract.py   (exit 0 = PASS)"""
import json, shutil, struct, subprocess, sys, tempfile, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent

def fat_image(files, bps=1024, spc=1, root_entries=192, total=1232,
              spf=2, media=0xFE, bpb=True):
    """files: [(name, bytes)] root only, plus ('DIR/', None) + ('DIR/F', b)"""
    reserved, fats = 1, 2
    root_sectors = (root_entries * 32 + bps - 1) // bps
    data_start = reserved + fats * spf + root_sectors
    img = bytearray(total * bps)
    if bpb:
        img[0:3] = b"\xeb\x1c\x90"; img[3:11] = b"NEC 2.00"
        struct.pack_into("<HBHBHHBH", img, 0x0B, bps, spc, reserved, fats,
                         root_entries, total, media, spf)
    else:
        img[0:4] = b"\x33\xc0\x8e\xc0"  # IPL code, no BPB (KOEI boot disk)
    fat = bytearray(spf * bps)
    fat[0:3] = bytes([media, 0xFF, 0xFF])
    def set_fat(cluster, value):  # FAT12
        pos = cluster + cluster // 2
        cur = struct.unpack_from("<H", fat, pos)[0]
        if cluster & 1:
            cur = (cur & 0x000F) | (value << 4)
        else:
            cur = (cur & 0xF000) | value
        struct.pack_into("<H", fat, pos, cur)
    next_cluster = [2]
    def alloc(data):
        clusters = max(1, (len(data) + bps * spc - 1) // (bps * spc))
        first = next_cluster[0]
        for i in range(clusters):
            set_fat(first + i, first + i + 1 if i + 1 < clusters else 0xFFF)
            start = (data_start + (first + i - 2) * spc) * bps
            img[start:start + bps * spc] = \
                data[i * bps * spc:(i + 1) * bps * spc].ljust(bps * spc, b"\0")
        next_cluster[0] += clusters
        return first
    def entry(name, attr, first, size):
        base, _, ext = name.partition(".")
        raw = bytearray(32)
        raw[0:8] = base.encode().ljust(8, b" ")[:8]
        raw[8:11] = ext.encode().ljust(3, b" ")[:3]
        raw[11] = attr
        struct.pack_into("<HI", raw, 26, first, size)
        return bytes(raw)
    root = bytearray(root_sectors * bps)
    dirs = {}
    slot = [0]
    for name, data in files:
        if name.endswith("/"):
            dirs[name[:-1]] = bytearray(bps * spc)
            continue
        if "/" in name:
            d, f = name.split("/", 1)
            dirs.setdefault(d, bytearray(bps * spc))
            first = alloc(data)
            table = dirs[d]
            pos = next(i for i in range(0, len(table), 32) if table[i] == 0)
            table[pos:pos + 32] = entry(f, 0x20, first, len(data))
        else:
            first = alloc(data) if data else 0
            root[slot[0] * 32:slot[0] * 32 + 32] = \
                entry(name, 0x20, first, len(data))
            slot[0] += 1
    for d, table in dirs.items():
        first = alloc(bytes(table))
        root[slot[0] * 32:slot[0] * 32 + 32] = entry(d, 0x10, first, 0)
        slot[0] += 1
    for i in range(fats):
        start = (reserved + i * spf) * bps
        img[start:start + len(fat)] = fat
    start = (reserved + fats * spf) * bps
    img[start:start + len(root)] = root
    return bytes(img)

def wrap_fdi(body):
    head = bytearray(4096)
    struct.pack_into("<5I", head, 8, 4096, len(body), 1024, 8, 2)
    struct.pack_into("<I", head, 28, 77)
    return bytes(head) + body

def wrap_d88(body, bps=1024, per_track=8, tracks=154):
    offsets, blob = [], bytearray()
    base = 0x2B0
    for t in range(tracks):
        offsets.append(base + len(blob))
        for s in range(per_track):
            chunk = body[(t * per_track + s) * bps:(t * per_track + s + 1) * bps]
            blob += struct.pack("<4BH3B5xH", t // 2, t % 2, s + 1, 3,
                                per_track, 0, 0, 0, bps)
            blob += chunk.ljust(bps, b"\0")
    head = bytearray(base)
    struct.pack_into("<I", head, 0x1C, base + len(blob))
    struct.pack_into("<164I", head, 0x20, *(offsets + [0] * (164 - tracks)))
    return bytes(head) + bytes(blob)

def wrap_hdi(volume):
    sector, sectors, heads = 512, 17, 4
    part_lba = (1 * heads + 0) * sectors + 1
    body = bytearray(part_lba * sector + len(volume))
    table = bytearray(512)
    table[0] = 1
    struct.pack_into("<BBH", table, 8, 1, 0, 1)
    table[16:32] = b"MS-DOS 6.20".ljust(16, b" ")
    body[sector:sector + 512] = table
    body[part_lba * sector:] = volume
    head = bytearray(4096)
    struct.pack_into("<5I", head, 8, 4096, len(body), sector, sectors, heads)
    return bytes(head) + bytes(body)

def main():
    tmp = Path(tempfile.mkdtemp(prefix="pc98-extract-selftest-"))
    root = tmp / "RetroDOS"
    (root / "Aux").mkdir(parents=True)
    shutil.copy2(HERE / "aux_area.py", root / "Aux" / "aux_area.py")
    games = []
    for code, detect, engine in (
            ("KHAN", "AOKI.COM", "khan.exe"), ("KOUKAI1", "KOEI.COM", "koukai1.exe"),
            ("TEK", "RENMAIN.EXE", "tek.exe"), ("RUSTY", "BOOT.COM", "rusty.exe"),
            ("BANDIT", "KOEI.COM", "bandit.exe"), ("MACROSS", "SKULL_CD.EXE", "macross.exe")):
        games.append({"platform": "PC98", "code": code, "title_cht": code,
                      "status": "active",
                      "identity": {"detect_file": detect},
                      "engine_path": f"engines/pc98/{engine}"})
        eng = root / "engines" / "pc98" / engine
        eng.parent.mkdir(parents=True, exist_ok=True)
        eng.write_bytes(b"MZ dummy engine")
    (root / "gamedb.json").write_text(
        json.dumps({"games": games}, ensure_ascii=False), encoding="utf-8")
    drop = tmp / "drop"; drop.mkdir()
    aux = [sys.executable, str(root / "Aux" / "aux_area.py")]
    def run(*args):
        r = subprocess.run(aux + list(args), capture_output=True,
                           text=True, cwd=root)
        assert r.returncode == 0, (args, r.stdout, r.stderr)
        return r
    def status():
        return (root / "Aux" / "status.txt").read_text(encoding="utf-8")
    def media(code):
        db = json.loads((root / "gamedb.json").read_text(encoding="utf-8"))
        return next(g for g in db["games"] if g["code"] == code)["media"]

    # 1. FDI A/B (IPL, no BPB): extract, first copy wins, no image kept
    a = wrap_fdi(fat_image([("AOKI.COM", b"A" * 513), ("OPEN.DAT", b"disk-A"),
                            ("DOS.SYS", b"same")], bpb=False))
    b = wrap_fdi(fat_image([("OPEN.DAT", b"disk-B-different"),
                            ("DOS.SYS", b"same"), ("MDATA.CIM", b"B" * 2000)],
                           bpb=False))
    (drop / "KHAN_A.FDI").write_bytes(a); (drop / "KHAN_B.FDI").write_bytes(b)
    # old whole-image copy sitting in the game folder must be replaced
    old = root / "GAME" / "pc98" / "KHAN"; old.mkdir(parents=True)
    (old / "KHAN_A.FDI").write_bytes(a)
    run("--stage", str(drop / "KHAN_A.FDI"), str(drop / "KHAN_B.FDI"))
    # auto-import: no --confirm / Enter step; already done after stage
    assert "映像解出" in status() and "不保留整顆映像" in status(), status()
    assert "status: done" in status(), status()
    dest = root / "GAME" / "pc98" / "KHAN"
    assert (dest / "AOKI.COM").read_bytes() == b"A" * 513
    assert (dest / "OPEN.DAT").read_bytes() == b"disk-A"      # A wins
    assert (dest / "MDATA.CIM").exists()
    assert not list(dest.glob("*.FDI")), "whole image must not be kept"
    assert not list((root / "input").glob("*.FDI")), "input copies deleted"
    m = media("KHAN")
    assert m["kind"] == "dir" and len(m["source_images"]) == 2, m
    assert m["source_size"] == len(a) + len(b) and m["saved_size"] > 0, m
    assert m["source_images"][0]["name"] == "KHAN_A.FDI", m
    assert "status: done" in status(), status()
    print("1 FDI A/B extract + first-wins + GameDB media OK", m)

    # 2. HDM raw with BPB
    (drop / "KOUKAI_A.hdm").write_bytes(fat_image(
        [("KOEI.COM", b"K" * 100), ("MAIN.EXE", b"M" * 5000)]))
    run("--stage", str(drop / "KOUKAI_A.hdm"))  # stage auto-imports, no Enter
    assert (root / "GAME/pc98/KOUKAI1/MAIN.EXE").exists()
    assert not list((root / "GAME/pc98/KOUKAI1").glob("*.hdm"))
    print("2 HDM extract OK", media("KOUKAI1"))

    # 3. D88
    (drop / "TEK_A.d88").write_bytes(wrap_d88(fat_image(
        [("RENMAIN.EXE", b"T" * 3000)])))
    run("--stage", str(drop / "TEK_A.d88"))  # stage auto-imports, no Enter
    assert (root / "GAME/pc98/TEK/RENMAIN.EXE").read_bytes() == b"T" * 3000
    print("3 D88 extract OK", media("TEK"))

    # 4. HDI (partition + subdir): extracted much smaller than image
    vol = fat_image([("BOOT.COM", b"B" * 100), ("RUSTY/", None),
                     ("RUSTY/JO.EXE", b"J" * 4000)],
                    bps=512, root_entries=256, total=3000, spf=6, media=0xF8)
    hdi = wrap_hdi(vol)
    (drop / "Rusty.hdi").write_bytes(hdi)
    run("--stage", str(drop / "Rusty.hdi"))  # stage auto-imports, no Enter
    assert (root / "GAME/pc98/RUSTY/RUSTY/JO.EXE").exists()
    assert not list((root / "GAME/pc98/RUSTY").glob("*.hdi"))
    m = media("RUSTY")
    assert m["extracted_size"] < m["source_size"] // 10, m
    print("4 HDI extract OK", m)

    # 5. zip containing an FDI + loose file
    with zipfile.ZipFile(drop / "bandit.zip", "w") as z:
        z.writestr("BANDIT_A.FDI", wrap_fdi(fat_image(
            [("KOEI.COM", b"K"), ("MAIN.EXE", b"M" * 999)], bpb=False)))
        z.writestr("readme.txt", "hi")
    run("--stage", str(drop / "bandit.zip"))  # stage auto-imports, no Enter
    dest = root / "GAME/pc98/BANDIT"
    assert (dest / "MAIN.EXE").exists() and (dest / "readme.txt").exists()
    assert not list(dest.glob("*.FDI"))
    print("5 zip-with-FDI extract OK", media("BANDIT"))

    # 6. folder containing an HDI
    folder = drop / "macross-folder"; folder.mkdir()
    (folder / "MACROSS.hdi").write_bytes(wrap_hdi(fat_image(
        [("SKULL_CD.EXE", b"S" * 777)],
        bps=512, root_entries=256, total=3000, spf=6, media=0xF8)))
    run("--stage", str(folder))  # stage auto-imports, no Enter
    dest = root / "GAME/pc98/MACROSS"
    assert (dest / "SKULL_CD.EXE").exists() and not list(dest.glob("*.hdi"))
    print("6 folder-with-HDI extract OK", media("MACROSS"))

    # 7. non-FAT image: honest error, log, input retained, retry works
    (drop / "KHAN_X.FDI").write_bytes(wrap_fdi(b"\x00" * (1232 * 1024)))
    run("--stage", str(drop / "KHAN_X.FDI"))  # stage auto-imports, no Enter
    assert "status: error" in status(), status()
    assert (root / "input/KHAN_X.FDI").exists(), "input retained for retry"
    logs = list((root / "logs").glob("update-*.log"))
    assert logs and "ERROR KHAN_X.FDI" in logs[0].read_text(encoding="utf-8")
    (root / "input/KHAN_X.FDI").write_bytes(wrap_fdi(fat_image(
        [("AOKI.COM", b"A" * 513), ("EXTRA.DAT", b"fixed")], bpb=False)))
    run("--plan-input")  # reopening F4 auto-retries, no Enter
    assert "status: done" in status(), status()
    assert (root / "GAME/pc98/KHAN/EXTRA.DAT").exists()
    assert not (root / "input/KHAN_X.FDI").exists()
    print("7 non-FAT honest error + log + input retry OK")

    # 8. unknown game image: no engine, honest error, nothing imported
    (drop / "MYSTERY.FDI").write_bytes(wrap_fdi(fat_image(
        [("WHATEVER.EXE", b"W")], bpb=False)))
    run("--stage", str(drop / "MYSTERY.FDI"))  # stage auto-imports, no Enter
    assert "status: error" in status(), status()
    assert (root / "input/MYSTERY.FDI").exists()
    assert not (root / "GAME/pc98/UNKNOWN-MYSTERY").exists()
    run("--cancel")
    print("8 unknown image honest error OK")
    print("SELFTEST PASS (synthetic images only, no game assets)")
    shutil.rmtree(tmp, ignore_errors=True)
    return 0

if __name__ == "__main__":
    sys.exit(main())
