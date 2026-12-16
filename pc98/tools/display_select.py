#!/usr/bin/env python3
"""PC-98 display-select common component (RetroPC98, 2026-12-15).

KOEI PC-98 titles stop on a display-select screen (アナログ / 8階調液晶)
early in OPEN/MAIN/PREOPEN.  This tool drives a headless engine through
that screen the same way for every title, from a small per-title profile
(display_select_profiles.json): recognise = the frame at click time,
act = scripted mouse move/press/release on the chosen option centre,
verify = the frame afterwards differs and the expected log markers
appear.  It never skips or bypasses the original screen; it clicks it.

The other half of the component lives in runtime/bios.c (INT 33h):
two KOEI mouse-driver variants exist -- KOEI semantics (LIBERTY
MOUSE.COM: AL03 AX=btnA FFFFh/0, AL07/08 = btnB press/release) and
Microsoft semantics (TAIKOU2 MMOUSE.COM: AL03 BX=button bitmask,
AL07/08 = set X/Y range).  bios.c auto-detects the Microsoft variant
from the AL07/08 range-set pair and logs "mouse-api: ms";
RETRO_MOUSE_API=ms|koei forces one.  KOUKAI1 passed its display
select by keyboard (direction + Enter, see BUILD_REPORT_KOUKAI1);
LIBERTY/TAIKOU2 ignore Enter/arrows/space there and need the click.

Usage:
  display_select.py CODE [--choice analog|lcd] [--frames N]
                    [--out DIR] [--mouse-api auto|ms|koei]
Writes <CODE>-1-display-select.png, <CODE>-2-after-<choice>.png,
<CODE>-display-select.log and a Builder-log fragment
<CODE>-display-select.md/.json into --out (default ./display-select-out).
Exit 0 = passed to the next milestone, 2 = E-DISPLAY-SELECT.
No game assets are read by this script beyond what the engine itself
loads from the user's own game folder.
"""
import argparse, hashlib, json, os, struct, subprocess, sys, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent  # intake20261215/


def ppm_to_png(ppm: Path, png: Path) -> str:
    data = ppm.read_bytes()
    # P6 header: magic, width, height, maxval, single whitespace
    parts, idx = [], 0
    while len(parts) < 4:
        while data[idx:idx+1].isspace():
            idx += 1
        if data[idx:idx+1] == b'#':
            while data[idx:idx+1] not in b'\n\r':
                idx += 1
            continue
        start = idx
        while not data[idx:idx+1].isspace():
            idx += 1
        parts.append(data[start:idx])
    idx += 1
    assert parts[0] == b'P6', parts
    w, h = int(parts[1]), int(parts[2])
    raw = data[idx:idx + w * h * 3]
    scan = b''.join(b'\x00' + raw[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, payload):
        c = struct.pack('>I', len(payload)) + tag + payload
        return c + struct.pack('>I', zlib.crc32(tag + payload) & 0xffffffff)

    png_bytes = (b'\x89PNG\r\n\x1a\n'
                 + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                 + chunk(b'IDAT', zlib.compress(scan, 6))
                 + chunk(b'IEND', b''))
    png.write_bytes(png_bytes)
    return hashlib.sha256(raw).hexdigest()[:16]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('code')
    ap.add_argument('--choice', choices=['analog', 'lcd'], default='analog')
    ap.add_argument('--frames', type=int, default=4000)
    ap.add_argument('--out', default=str(ROOT / 'display-select-out'))
    ap.add_argument('--followup', action='store_true', help='also apply profile followup_clicks')
    ap.add_argument('--mouse-api', choices=['auto', 'ms', 'koei'], default='auto')
    args = ap.parse_args()

    profiles = json.loads((ROOT / 'tools/display_select_profiles.json').read_text())
    if args.code not in profiles:
        print(f'no profile for {args.code}; add one entry to tools/display_select_profiles.json')
        return 2
    p = profiles[args.code]
    out = Path(args.out); out.mkdir(parents=True, exist_ok=True)
    dump = out / f'.dump-{args.code}'; dump.mkdir(exist_ok=True)
    for f in dump.glob('*.ppm'):
        f.unlink()

    x, y = p[args.choice]
    click = p['click_frame']
    env = dict(os.environ,
               RUSTY_HEADLESS='1', RUSTY_FAST='1',
               RUSTY_MAX_FRAMES=str(args.frames),
               RETRO_GAME_ID=args.code, RETRO_GAME_TITLE=args.code,
               RUSTY_FONT_ROM=str(Path.home() / 'workspace/user/files/FONT.ROM'),
               RUSTY_RHYTHM_ROM=str(Path.home() / 'workspace/user/files/ym2608_adpcm_rom.bin'),
               RUSTY_DUMP_DIR=str(dump), RUSTY_DUMP_EVERY='500',
               # move, press btnA, release: edge-triggered, counts generated
               KOUKAI_MOUSE=f'{click-100}:{x},{y},0;{click}:{x},{y},1;{click+60}:{x},{y},0')
    if args.followup:
        extra = ''.join(f';{f-50}:{fx},{fy},0;{f}:{fx},{fy},1;{f+60}:{fx},{fy},0'
                        for f, fx, fy in p.get('followup_clicks', []))
        env['KOUKAI_MOUSE'] += extra
    if args.mouse_api != 'auto':
        env['RETRO_MOUSE_API'] = args.mouse_api
    log_path = out / f'{args.code}-display-select.log'
    with open(log_path, 'w') as log:
        rc = subprocess.run([str(ROOT / p['binary']), str(ROOT / p['entry'])],
                            env=env, stdout=log, stderr=subprocess.STDOUT,
                            timeout=600).returncode
    log_text = log_path.read_text(errors='replace')

    before_ppm = dump / 'frame_000500.ppm'
    after_frame = (args.frames // 500) * 500
    after_ppm = dump / f'frame_{after_frame:06d}.ppm'
    before_png = out / f'{args.code}-1-display-select.png'
    after_png = out / f'{args.code}-2-after-{args.choice}.png'
    before_hash = ppm_to_png(before_ppm, before_png) if before_ppm.exists() else None
    after_hash = ppm_to_png(after_ppm, after_png) if after_ppm.exists() else None

    markers = {m: (m in log_text) for m in p.get('log_markers', [])}
    screen_changed = bool(before_hash and after_hash and before_hash != after_hash)
    passed = screen_changed and all(markers.values())
    result = {
        'code': args.code, 'title': p['title'], 'choice': args.choice,
        'click': {'x': x, 'y': y, 'press_frame': click, 'release_frame': click + 60},
        'mouse_api_profile': p['mouse_api'], 'mouse_api_forced': args.mouse_api,
        'mouse_api_detected_ms': 'mouse-api: ms' in log_text,
        'before_frame': 500, 'after_frame': after_frame,
        'before_hash': before_hash, 'after_hash': after_hash,
        'screen_changed': screen_changed, 'log_markers': markers,
        'next_milestone': p['next_milestone'],
        'passed': passed,
        'error_code': None if passed else 'E-DISPLAY-SELECT',
        'engine_exit': rc,
    }
    (out / f'{args.code}-display-select.json').write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    (out / f'{args.code}-display-select.md').write_text(
        f"# Builder 診斷片段：{args.code} 顯示器選擇\n\n"
        f"- 遊戲：{p['title']}\n"
        f"- 選擇：{args.choice}，點擊 guest 座標 ({x},{y})，"
        f"press frame {click} / release frame {click+60}（btnA）\n"
        f"- 滑鼠 API：profile={p['mouse_api']}，forced={args.mouse_api}，"
        f"log 偵測到 ms={result['mouse_api_detected_ms']}\n"
        f"- 畫面：frame 500 hash {before_hash} → frame {after_frame} hash {after_hash}，"
        f"已變化={screen_changed}\n"
        f"- log markers：{markers}\n"
        f"- 下一里程碑：{p['next_milestone']}\n"
        f"- 結果：{'通過' if passed else '未通過，錯誤碼 E-DISPLAY-SELECT'}\n")
    print(json.dumps(result, ensure_ascii=False))
    return 0 if passed else 2


if __name__ == '__main__':
    sys.exit(main())
