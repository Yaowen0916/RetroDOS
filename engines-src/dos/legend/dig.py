#!/usr/bin/env python3
"""AIL DIG (digital sample) support for the Legend HLE.

Pure host-side helpers, no game assets:
- parse_dig_ini(): Miles AIL DIG.INI / MDI.INI key/value format.
- parse_wav(): RIFF/WAVE PCM parser (8/16-bit, mono/stereo).
- SampleMixer: polyphonic sample playback queue rendered against the
  guest virtual clock; headless output is a stereo 16-bit WAV file so
  playback can be verified without a sound device.  On Windows the same
  queue is the feed point for a future WinMM waveOut backend.
"""
import array, math, struct, wave

# AIL sample status values, confirmed from the guest library code:
# init_sample stores 2, start_sample stores 4 (and refuses 1),
# stop_sample 4->8, resume_sample 8->4, end_sample stores 2,
# release_sample_handle stores 1, active_sample_count counts 4.
SMP_FREE, SMP_DONE, SMP_PLAYING, SMP_STOPPED = 1, 2, 4, 8

# AIL set_sample_type format codes (DIG_F_*).
DIG_F_MONO_8, DIG_F_MONO_16, DIG_F_STEREO_8, DIG_F_STEREO_16 = 0, 1, 2, 3


def parse_dig_ini(text):
    """Miles INI: 'KEY   value' lines, ';' comments. Returns dict with
    lower-case keys; numeric fields (io_addr/irq/dma_*) as ints when
    parseable ('220h' hex suffix understood)."""
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith(';'):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        key, val = parts[0].lower(), parts[1].strip()
        if key in ('io_addr', 'irq', 'dma_8_bit', 'dma_16_bit'):
            try:
                out[key] = int(val[:-1], 16) if val.lower().endswith('h') else int(val, 0)
                continue
            except ValueError:
                pass
        out[key] = val
    return out


class WavData:
    __slots__ = ('channels', 'bits', 'rate', 'frames', 'mono16', 'raw_len')

    def __init__(self, channels, bits, rate, frames, mono16, raw_len):
        self.channels, self.bits, self.rate = channels, bits, rate
        self.frames, self.mono16, self.raw_len = frames, mono16, raw_len

    @property
    def duration(self):
        return self.frames / self.rate if self.rate else 0.0


def _pcm_to_mono16(data, channels, bits):
    """Convert interleaved PCM bytes to mono signed-16 array('h')."""
    out = array.array('h')
    if bits == 8:  # unsigned
        step = channels
        vals = [((data[i] - 128) << 8) for i in range(0, len(data) - step + 1, step)]
        if channels == 2:
            vals = [(((data[i] - 128) + (data[i + 1] - 128)) << 7)
                    for i in range(0, len(data) - 1, 2)]
        out.extend(max(-32768, min(32767, v)) for v in vals)
    elif bits == 16:
        src = array.array('h')
        src.frombytes(data[:len(data) & ~1])
        if channels == 2:
            out.extend((src[i] + src[i + 1]) // 2 for i in range(0, len(src) - 1, 2))
        else:
            out.extend(src)
    else:
        raise ValueError(f'unsupported WAV bit depth {bits}')
    return out


def parse_wav(data):
    """Parse a RIFF/WAVE image held in guest memory. Raises ValueError
    with a short reason on anything that is not PCM WAVE."""
    if len(data) < 44 or data[:4] != b'RIFF' or data[8:12] != b'WAVE':
        raise ValueError(f'not RIFF/WAVE (head={data[:12]!r})')
    riff_size = struct.unpack_from('<I', data, 4)[0]
    total = min(len(data), riff_size + 8)
    fmt = None
    pcm = None
    pos = 12
    while pos + 8 <= total:
        cid = data[pos:pos + 4]
        csize = struct.unpack_from('<I', data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + csize]
        if cid == b'fmt ' and len(body) >= 16:
            fmt = struct.unpack_from('<HHIIHH', body, 0)
        elif cid == b'data':
            pcm = body
        pos += 8 + csize + (csize & 1)
    if fmt is None or pcm is None:
        raise ValueError(f'missing fmt/data chunk (fmt={fmt is not None} data={pcm is not None})')
    audio_fmt, channels, rate, _byterate, _align, bits = fmt
    if audio_fmt != 1:
        raise ValueError(f'non-PCM WAV format {audio_fmt}')
    if channels not in (1, 2) or bits not in (8, 16) or rate <= 0:
        raise ValueError(f'unsupported WAV {channels}ch {bits}bit {rate}Hz')
    mono = _pcm_to_mono16(pcm, channels, bits)
    return WavData(channels, bits, rate, len(mono), mono, total)


def raw_pcm_to_mono16(data, fmt_code):
    """AIL set_sample_address raw buffer -> mono16 per DIG_F_* code."""
    channels = 2 if fmt_code in (DIG_F_STEREO_8, DIG_F_STEREO_16) else 1
    bits = 16 if fmt_code in (DIG_F_MONO_16, DIG_F_STEREO_16) else 8
    return _pcm_to_mono16(data, channels, bits)


class _Voice:
    __slots__ = ('sample', 'pos', 'loops_left')

    def __init__(self, sample):
        self.sample = sample          # dict owned by the HLE
        self.pos = float(sample.get('position', 0))
        loop = sample.get('loop_count', 1)
        self.loops_left = loop        # 0 = forever, N = play N times


class SampleMixer:
    """Playback queue + offline renderer.

    Voices are started/stopped by the HLE at guest virtual times;
    render_until(vtime) mixes everything due into an in-memory stereo
    16-bit buffer at out_rate.  The buffer is capped (default 10 min)
    so a long window session cannot grow without bound; truncation is
    reported in stats().
    """

    def __init__(self, out_rate=22050, max_seconds=600):
        self.out_rate = out_rate
        self.max_frames = out_rate * max_seconds
        self.buf = array.array('h')   # interleaved stereo
        self.rendered_until = 0.0
        self.voices = {}              # sample handle -> _Voice
        self.master_volume = 127
        self.played = []              # (vtime, name, seconds) event log
        self.truncated = False
        self.ever_played = False
        self._drained = 0  # frames already handed to live playback

    def start(self, handle, sample, vtime, name=''):
        self.render_until(vtime)
        self.voices[handle] = _Voice(sample)
        dur = (len(sample['mono16']) / sample['rate']) if sample.get('mono16') else 0.0
        self.played.append((vtime, name or sample.get('name', ''), dur))
        self.ever_played = True

    def stop(self, handle, vtime):
        self.render_until(vtime)
        v = self.voices.pop(handle, None)
        if v is not None:
            v.sample['position'] = int(v.pos)
        return v

    def render_until(self, vtime):
        if vtime <= self.rendered_until:
            return
        frames = int(round((vtime - self.rendered_until) * self.out_rate))
        self.rendered_until = vtime
        if not self.ever_played:
            return  # don't accumulate leading silence
        if frames <= 0:
            return
        if len(self.buf) // 2 + frames > self.max_frames:
            frames = max(0, self.max_frames - len(self.buf) // 2)
            self.truncated = True
            if frames == 0:
                self._advance_voices(frames)
                return
        seg = [0] * (frames * 2)
        master = self.master_volume / 127.0
        finished = []
        for handle, v in self.voices.items():
            s = v.sample
            data = s.get('mono16')
            if not data:
                finished.append(handle)
                continue
            step = s['rate'] / self.out_rate
            vol = master * (s.get('volume', 127) / 127.0)
            pan = s.get('pan', 64) if s.get('pan_set') else 64
            # constant-power-ish linear pan, 0=left 64=centre 127=right
            gl = vol * (1.0 if pan <= 64 else (127 - pan) / 63.0)
            gr = vol * (1.0 if pan >= 64 else pan / 64.0)
            n = len(data)
            pos = v.pos
            for i in range(frames):
                if pos >= n:
                    if v.loops_left == 0:
                        pos -= n
                    elif v.loops_left > 1:
                        v.loops_left -= 1
                        pos -= n
                    else:
                        break
                idx = int(pos)
                frac = pos - idx
                a = data[idx]
                b = data[idx + 1] if idx + 1 < n else a
                val = a + (b - a) * frac
                seg[i * 2] += int(val * gl)
                seg[i * 2 + 1] += int(val * gr)
                pos += step
            v.pos = pos
            if pos >= n and v.loops_left == 1:
                finished.append(handle)
                s['status'] = SMP_DONE
                s['position'] = n
        for handle in finished:
            self.voices.pop(handle, None)
        self.buf.extend(max(-32768, min(32767, x)) for x in seg)

    def _advance_voices(self, frames):
        pass  # buffer full: voices keep state, render resumes capped

    def stats(self):
        if not self.buf:
            return dict(frames=0, seconds=0.0, peak=0, rms=0.0, nonzero=0,
                        played=len(self.played), truncated=self.truncated)
        peak = max(max(self.buf), -min(self.buf))
        nonzero = sum(1 for x in self.buf if x)
        rms = math.sqrt(sum(x * x for x in self.buf) / len(self.buf))
        return dict(frames=len(self.buf) // 2,
                    seconds=(len(self.buf) // 2) / self.out_rate,
                    peak=peak, rms=round(rms, 1), nonzero=nonzero,
                    played=len(self.played), truncated=self.truncated)

    def drain_new(self):
        """Stereo 16-bit bytes rendered since last drain (live playback)."""
        total = len(self.buf) // 2
        if total <= self._drained:
            return b''
        out = self.buf[self._drained * 2:total * 2].tobytes()
        self._drained = total
        return out

    def write_wav(self, path):
        with wave.open(path, 'wb') as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(self.out_rate)
            w.writeframes(self.buf.tobytes())
        return self.stats()
