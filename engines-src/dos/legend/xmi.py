#!/usr/bin/env python3
"""XMIDI (Miles AIL .XMI) parser -> timed MIDI events / SMF.

XMIDI notes carry a duration instead of explicit note-offs; tempo is
meta FF 51. Division is 120 ticks per quarter note (AIL XMIDI standard).
No game data in this tool; it parses player-supplied files at runtime.
"""
import struct

PPQN = 120

def _chunks(data, start, end):
    pos = start
    while pos + 8 <= end:
        cid = data[pos:pos+4]
        size = struct.unpack_from('>I', data, pos+4)[0]
        yield cid, pos+8, min(pos+8+size, end)
        pos += 8 + size + (size & 1)

def find_evnt(data):
    """Return EVNT chunk bytes from an XMI IFF container (possibly nested)."""
    def walk(start, end, depth=0):
        for cid, s, e in _chunks(data, start, end):
            if cid == b'EVNT':
                return data[s:e]
            if cid in (b'FORM', b'CAT ') and depth < 4:
                r = walk(s+4, e, depth+1)
                if r is not None:
                    return r
        return None
    if data[:4] in (b'FORM', b'CAT '):
        return walk(0, len(data))
    return data  # raw EVNT stream

def _vlq(data, pos):
    """XMIDI delta/duration: sum of bytes < 0x80, terminated by byte >= 0x80
    belonging to the next event (delta only) -- durations use standard VLQ.
    Caller distinguishes: delta encoding is a run of 7-bit values summed."""
    val = 0
    while pos < len(data) and data[pos] < 0x80:
        val += data[pos]
        pos += 1
    return val, pos

def _std_vlq(data, pos):
    val = 0
    while True:
        b = data[pos]; pos += 1
        val = (val << 7) | (b & 0x7f)
        if not (b & 0x80):
            return val, pos

def parse_xmi(data):
    """Return (events, stats). events: list of (tick, bytes) MIDI messages,
    sorted, with generated note-offs. Tempo metas kept as FF51 messages."""
    evnt = find_evnt(data)
    if evnt is None:
        raise ValueError('no EVNT chunk')
    events = []
    tick = 0
    pos = 0
    running = None
    stats = dict(note_on=0, note_off=0, program=0, control=0, pitch=0,
                 tempo=[], channels=set(), max_tick=0)
    while pos < len(evnt):
        delta, pos = _vlq(evnt, pos)
        tick += delta
        if pos >= len(evnt):
            break
        status = evnt[pos]
        if status < 0x80:
            if running is None:
                raise ValueError(f'running status without status at {pos}')
            status = running
        else:
            pos += 1
            if status < 0xf0:
                running = status
        hi = status & 0xf0
        ch = status & 0x0f
        if status == 0xff:
            meta = evnt[pos]; pos += 1
            ln, pos = _std_vlq(evnt, pos)
            payload = evnt[pos:pos+ln]; pos += ln
            if meta == 0x51 and ln == 3:
                us = int.from_bytes(payload, 'big')
                stats['tempo'].append((tick, us))
                events.append((tick, b'\xff\x51\x03' + payload))
            elif meta == 0x2f:
                break
            continue
        if status in (0xf0, 0xf7):
            ln, pos = _std_vlq(evnt, pos)
            payload = evnt[pos:pos+ln]; pos += ln
            events.append((tick, bytes([status]) + payload))
            continue
        if hi in (0xc0, 0xd0):
            d1 = evnt[pos]; pos += 1
            events.append((tick, bytes([status, d1])))
            if hi == 0xc0:
                stats['program'] += 1
            stats['channels'].add(ch)
        elif hi in (0x80, 0x90, 0xa0, 0xb0, 0xe0):
            d1, d2 = evnt[pos], evnt[pos+1]; pos += 2
            stats['channels'].add(ch)
            if hi == 0x90 and d2 > 0:
                dur, pos = _std_vlq(evnt, pos)
                events.append((tick, bytes([status, d1, d2])))
                events.append((tick + dur, bytes([0x80 | ch, d1, 0x40])))
                stats['note_on'] += 1
                stats['note_off'] += 1
            else:
                events.append((tick, bytes([status, d1, d2])))
                if hi == 0xb0:
                    stats['control'] += 1
                elif hi == 0xe0:
                    stats['pitch'] += 1
        else:
            raise ValueError(f'unknown status {status:#x} at {pos}')
    events.sort(key=lambda e: e[0])
    stats['max_tick'] = max([t for t, _ in events], default=0)
    stats['channels'] = sorted(stats['channels'])
    return events, stats

def events_to_seconds(events):
    """Apply tempo map; return [(seconds, message)] and total duration."""
    tempo = 500000
    last_tick = 0
    sec = 0.0
    out = []
    for tick, msg in events:
        sec += (tick - last_tick) * tempo / 1e6 / PPQN
        last_tick = tick
        if msg[:2] == b'\xff\x51':
            tempo = int.from_bytes(msg[3:6], 'big')
            continue
        out.append((sec, msg))
    return out, sec

def write_smf(events, path):
    """Write format-0 SMF (for verification; derived from player files)."""
    track = bytearray()
    last = 0
    for tick, msg in events:
        delta = tick - last
        last = tick
        # standard VLQ
        buf = [delta & 0x7f]
        delta >>= 7
        while delta:
            buf.append((delta & 0x7f) | 0x80)
            delta >>= 7
        track += bytes(reversed(buf))
        if msg[0] == 0xff:
            track += msg[:2] + bytes([len(msg) - 3]) + msg[3:]
        elif msg[0] in (0xf0, 0xf7):
            track += msg[:1] + bytes([len(msg) - 1]) + msg[1:]
        else:
            track += msg
    track += b'\x00\xff\x2f\x00'
    with open(path, 'wb') as f:
        f.write(b'MThd' + struct.pack('>IHHH', 6, 0, 1, PPQN))
        f.write(b'MTrk' + struct.pack('>I', len(track)) + track)

if __name__ == '__main__':
    import glob, os, sys
    for path in sorted(glob.glob(sys.argv[1] if len(sys.argv) > 1 else '*.XMI')):
        data = open(path, 'rb').read()
        events, stats = parse_xmi(data)
        timed, dur = events_to_seconds(events)
        tempos = [round(60e6 / us, 1) for _, us in stats['tempo']]
        print(f"{os.path.basename(path):12s} {len(data):6d}B notes={stats['note_on']:5d} "
              f"prog={stats['program']:3d} ctrl={stats['control']:4d} "
              f"ch={stats['channels']} bpm={tempos} dur={dur:.1f}s")
