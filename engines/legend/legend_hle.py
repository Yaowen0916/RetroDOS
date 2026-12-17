#!/usr/bin/env python3
"""金庸群俠傳 DOS/4GW M3: LE loader + HLE + pygame Windows 前端 (frontend.py).

Player-supplied Z.DAT only; no game assets in this tool.
Execution: Unicorn x86-32 (interpreter/JIT) as M1 proving ground;
native Win32 execution is the M2+ packaging route.
"""
import fnmatch, hashlib, os, pickle, shutil, struct, sys, time, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from xmi import parse_xmi, events_to_seconds
from dig import (parse_dig_ini, parse_wav, raw_pcm_to_mono16, SampleMixer,
                 SMP_FREE, SMP_DONE, SMP_PLAYING, SMP_STOPPED)
from unicorn import *
from unicorn.x86_const import *

GAME_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'game', 'LEGEND')
OVERLAY = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'saves')
MEM_SIZE = 32 * 1024 * 1024
PSP_ADDR = 0x10000          # fake PSP / env block area (below obj2 base 0x20000... obj1 there; use 0x8000)
PSP_ADDR = 0x1f08000
ENV_ADDR = 0x9000
CMDTAIL_ADDR = PSP_ADDR + 0x80

class LE:
    def __init__(self, path):
        d = open(path, 'rb').read()
        assert d[:2] == b'MZ'
        le = struct.unpack_from('<I', d, 0x3c)[0]
        assert d[le:le+2] == b'LE'
        g = lambda o: struct.unpack_from('<I', d, le+o)[0]
        self.d, self.le = d, le
        self.pages, self.eipobj, self.eip = g(20), g(24), g(28)
        self.espobj, self.esp, self.pagesize = g(32), g(36), g(40)
        self.lastpagesize, self.datapage = g(44), g(128)
        objtbl, objcnt, pagemap = le+g(64), g(68), le+g(72)
        self.fixuppagetbl, self.fixuprectbl = le+g(104), le+g(108)
        self.objects = []
        for i in range(objcnt):
            vsize, base, flags, pmidx, pcnt, _ = struct.unpack_from('<IIIIII', d, objtbl+i*24)
            self.objects.append(dict(vsize=vsize, base=base, flags=flags,
                                     firstpage=pmidx, pages=pcnt))
        # page map: 3-byte page number (big-endian-ish stored) + 1 flag byte
        self.pagemap = []
        for i in range(self.pages):
            raw = d[pagemap+i*4:pagemap+i*4+4]
            num = (raw[0] << 16) | (raw[1] << 8) | raw[2]
            self.pagemap.append((num, raw[3]))

    def page_data(self, pagenum):
        """pagenum is 1-based physical page number in file."""
        off = self.datapage + (pagenum-1)*self.pagesize
        size = self.pagesize
        if pagenum == self.pages:
            size = self.lastpagesize
        return self.d[off:off+size].ljust(self.pagesize, b'\0')

    def load(self, uc):
        """Map flat memory, load objects at preferred bases, apply fixups."""
        uc.mem_map(0, MEM_SIZE)
        for oi, obj in enumerate(self.objects):
            for p in range(obj['pages']):
                pagenum, flags = self.pagemap[obj['firstpage']-1+p]
                if pagenum == 0:
                    continue
                data = self.page_data(pagenum)
                uc.mem_write(obj['base'] + p*self.pagesize, data)
        n = self.apply_fixups(uc)
        return n

    def apply_fixups(self, uc):
        d = self.d
        count = 0
        kinds = {}
        for page in range(self.pages):
            start = struct.unpack_from('<I', d, self.fixuppagetbl+page*4)[0]
            end = struct.unpack_from('<I', d, self.fixuppagetbl+(page+1)*4)[0]
            pos = self.fixuprectbl + start
            limit = self.fixuprectbl + end
            # find which object this page belongs to
            page_base = None
            for obj in self.objects:
                if obj['firstpage'] <= page+1 < obj['firstpage']+obj['pages']:
                    page_base = obj['base'] + (page+1-obj['firstpage'])*self.pagesize
                    break
            if page_base is None:
                continue
            while pos < limit:
                src = d[pos]; flags = d[pos+1]; pos += 2
                srctype = src & 0x0f
                list_flag = src & 0x20
                additive = flags & 0x04
                # LE order: src, flags, source offset(s), target, [additive]
                if list_flag:
                    nsrc = d[pos]; pos += 1
                    srcoffs = [struct.unpack_from('<h', d, pos+i*2)[0] for i in range(nsrc)]
                    pos += nsrc*2
                else:
                    srcoffs = [struct.unpack_from('<h', d, pos)[0]]; pos += 2
                if flags & 0x03 == 0:      # internal fixup
                    if flags & 0x40:
                        tobj = struct.unpack_from('<H', d, pos)[0]; pos += 2
                    else:
                        tobj = d[pos]; pos += 1
                    if srctype != 2:       # not selector-only: target offset
                        if flags & 0x10:
                            toff = struct.unpack_from('<I', d, pos)[0]; pos += 4
                        else:
                            toff = struct.unpack_from('<H', d, pos)[0]; pos += 2
                    else:
                        toff = 0
                    target = self.objects[tobj-1]['base'] + toff
                    selector = 0x2c if tobj == 2 else 0x24
                else:
                    raise RuntimeError(f'import fixup flags={flags:#x} page={page+1}')
                addval = 0
                if additive:
                    if flags & 0x20:
                        addval = struct.unpack_from('<I', d, pos)[0]; pos += 4
                    else:
                        addval = struct.unpack_from('<H', d, pos)[0]; pos += 2
                for so in srcoffs:
                    addr = page_base + so
                    val = (target + addval) & 0xffffffff
                    if srctype == 0:    # byte
                        uc.mem_write(addr, bytes([val & 0xff]))
                    elif srctype == 2:  # selector 16
                        uc.mem_write(addr, struct.pack('<H', selector))
                    elif srctype == 3:  # ptr 16:32
                        uc.mem_write(addr, struct.pack('<IH', val, selector))
                    elif srctype == 5:  # offset 16
                        uc.mem_write(addr, struct.pack('<H', val & 0xffff))
                    elif srctype == 6:  # ptr 16:48
                        uc.mem_write(addr, struct.pack('<IH', val, selector) + b'\0\0')
                    elif srctype == 7:  # offset 32
                        uc.mem_write(addr, struct.pack('<I', val))
                    elif srctype == 8:  # offset 32 relative
                        uc.mem_write(addr, struct.pack('<I', (val - (addr+4)) & 0xffffffff))
                    else:
                        raise RuntimeError(f'fixup srctype {srctype} page {page+1}')
                    count += 1
                    kinds[srctype] = kinds.get(srctype, 0) + 1
        self.fixup_kinds = kinds
        return count

class MidiOut:
    """WinMM MIDI output by device-name substring (default USB MIDI).
    Headless/non-Windows: counts and optionally logs messages."""
    def __init__(self, log):
        self.log = log
        self.sent = 0
        self.handle = None
        self.name = None
        want = os.environ.get('LEGEND_MIDI_DEVICE', 'USB MIDI')
        if sys.platform.startswith('win'):
            try:
                import ctypes
                self.winmm = ctypes.windll.winmm
                class Caps(ctypes.Structure):
                    _fields_ = [('mid', ctypes.c_ushort), ('pid', ctypes.c_ushort),
                                ('ver', ctypes.c_uint), ('name', ctypes.c_wchar*32),
                                ('tech', ctypes.c_ushort), ('voices', ctypes.c_ushort),
                                ('notes', ctypes.c_ushort), ('chanmask', ctypes.c_ushort),
                                ('support', ctypes.c_uint)]
                chosen = None
                for i in range(self.winmm.midiOutGetNumDevs()):
                    caps = Caps()
                    if self.winmm.midiOutGetDevCapsW(i, ctypes.byref(caps), ctypes.sizeof(caps)) == 0:
                        log(f'MIDI device {i}: {caps.name}')
                        if want.lower() in caps.name.lower():
                            chosen = i; self.name = caps.name
                if chosen is None:
                    log(f'MIDI device matching {want!r} not found; MIDI muted '
                        f'(set LEGEND_MIDI_DEVICE to a listed name)')
                else:
                    h = ctypes.c_void_p()
                    if self.winmm.midiOutOpen(ctypes.byref(h), chosen, 0, 0, 0) == 0:
                        self.handle = h
                        log(f'MIDI out open: {self.name}')
                        reset = os.environ.get('LEGEND_MIDI_RESET','none').lower()
                        if reset == 'gm':
                            self.send_long(bytes.fromhex('f07e7f0901f7'))
                        elif reset == 'gs':
                            self.send_long(bytes.fromhex('f04110421240007f0041f7'))
            except Exception as e:
                log(f'MIDI out unavailable: {e}')
    def send(self, msg):
        self.sent += 1
        if os.environ.get('LEGEND_MIDI_LOG') and self.sent <= 40:
            self.log(f'MIDI {msg.hex()}')
        if self.handle is not None and len(msg) <= 3:
            packed = msg[0] | (msg[1] << 8 if len(msg) > 1 else 0) | (msg[2] << 16 if len(msg) > 2 else 0)
            self.winmm.midiOutShortMsg(self.handle, packed)
    def send_long(self, msg):
        # SysEx via midiOutLongMsg; header must stay alive during call.
        self.sent += 1
        if self.handle is None:
            return
        import ctypes
        class Hdr(ctypes.Structure):
            _fields_ = [('data', ctypes.c_char_p), ('len', ctypes.c_uint),
                        ('recorded', ctypes.c_uint), ('user', ctypes.c_void_p),
                        ('flags', ctypes.c_uint), ('next', ctypes.c_void_p),
                        ('reserved', ctypes.c_void_p), ('offset', ctypes.c_uint),
                        ('reserved2', ctypes.c_void_p*8)]
        buf = ctypes.create_string_buffer(bytes(msg), len(msg))
        hdr = Hdr(ctypes.cast(buf, ctypes.c_char_p), len(msg), len(msg))
        if self.winmm.midiOutPrepareHeader(self.handle, ctypes.byref(hdr), ctypes.sizeof(hdr)) == 0:
            self.winmm.midiOutLongMsg(self.handle, ctypes.byref(hdr), ctypes.sizeof(hdr))
            self.winmm.midiOutUnprepareHeader(self.handle, ctypes.byref(hdr), ctypes.sizeof(hdr))
    def all_notes_off(self):
        for ch in range(16):
            self.send(bytes([0xb0|ch, 123, 0]))

BLIT_ADDR = 0x20039
AIL_HOOKS = {0x4bebc:'init_sequence', 0x4c230:'start_sequence',
             0x4c264:'stop_sequence', 0x4c308:'resume_sequence',
             0x4c368:'end_sequence', 0x4c46c:'sequence_status',
             0x4c38c:'set_loop_count', 0x4c39c:'set_tempo',
             0x4c400:'set_volume',
             0x48e94:'install_DIG_INI', 0x48f0c:'uninstall_DIG_driver',
             0x48f44:'allocate_sample_handle',
             0x499d7:'allocate_file_sample', 0x48fb0:'release_sample_handle',
             0x48fc0:'init_sample',
             0x49ae6:'set_sample_file', 0x49094:'set_sample_address',
             0x490bc:'set_sample_type',
             0x491c4:'start_sample', 0x49238:'stop_sample',
             0x49250:'resume_sample',
             0x492a8:'end_sample', 0x49084:'sample_status',
             0x49100:'set_sample_playback_rate', 0x490f0:'sample_playback_rate',
             0x49120:'set_sample_volume', 0x49110:'sample_volume',
             0x49150:'set_sample_pan', 0x49140:'sample_pan',
             0x491b4:'set_sample_loop_count', 0x491a0:'sample_loop_count',
             0x49184:'set_sample_position', 0x49170:'sample_position',
             0x49390:'set_digital_master_volume',
             0x493cc:'digital_master_volume',
             0x493e4:'minimum_sample_buffer_size',
             0x49504:'sample_buffer_ready', 0x49480:'load_sample_buffer',
             0x4934c:'set_sample_user_data', 0x49370:'sample_user_data',
             0x48f1c:'active_sample_count'}

class HLE:
    def __init__(self, uc, log):
        self.uc, self.log = uc, log
        self.handles = {}   # guest handle -> host file obj
        self.handle_names = {}
        self.next_handle = 5
        self.opened = []
        self.int_counts = {}
        self.unimpl = []
        self.exit_code = None
        self.heap_top = 0x800000
        self.dos_pool = 0xF0000
        self.selectors = {}
        self.next_selector = 0x84  # LDT index16+
        self.vtime = 0.0  # virtual seconds, advances per time poll
        self.vectors = {}        # intno -> (selector, offset) protected-mode handler
        self.rm_vectors = {}
        self.pit_divisor = 65536
        self.pit_latch = None
        self.key_queue = []      # (scancode, ascii)
        self.shift_flags = 0     # INT16 AH=02 (ctrl 0x04 alt 0x08 shift 0x03 caps 0x40)
        self.mouse = dict(x=160, y=100, buttons=0, visible=False,
                          xmin=0, xmax=639, ymin=0, ymax=399)
        self.irq_counts = {}
        self.sequences = {}   # handle -> dict(events, dur, status, start, loop)
        self.midi = MidiOut(log)
        self.samples = {}     # HSAMPLE -> sample state dict (dig.py)
        self.dig_driver = None
        self.dig_ini = {}
        self.mixer = SampleMixer()
        self.next_sample = 0x1e10000
        self._wav_index = None
        self.dta_addr = PSP_ADDR + 0x80
        self.find_state = None
        self.handle_written = {}
        self.handle_paths = {}
        self.handle_modes = {}

    # -- helpers
    def read_cstr(self, addr, maxlen=260):
        data = self.uc.mem_read(addr, maxlen)
        end = data.find(b'\0')
        return bytes(data[:end if end >= 0 else maxlen])

    def set_cf(self, on):
        efl = self.uc.reg_read(UC_X86_REG_EFLAGS)
        self.uc.reg_write(UC_X86_REG_EFLAGS, (efl | 1) if on else (efl & ~1))

    def _guest_name(self, raw):
        name = raw.decode('cp950', 'replace').replace('\\', '/')
        return name.rstrip('/').split('/')[-1]

    def find_existing(self, name):
        """Overlay first (saves shadow originals), then game dir."""
        for root in (OVERLAY, GAME_DIR):
            if not os.path.isdir(root):
                continue
            for f in os.listdir(root):
                if f.lower() == name.lower():
                    return os.path.join(root, f)
        return None

    def guest_path(self, raw):
        name = self._guest_name(raw)
        return self.find_existing(name) or os.path.join(OVERLAY, name), name

    def overlay_path_for_write(self, name):
        """Copy-on-write: a file the game writes must never be the
        player's original.  Seed the overlay copy from the game dir
        once, then all writes land in the overlay."""
        os.makedirs(OVERLAY, exist_ok=True)
        dst = os.path.join(OVERLAY, name)
        if not os.path.exists(dst):
            src = self.find_existing(name)
            if src and os.path.abspath(src) != os.path.abspath(dst):
                shutil.copyfile(src, dst)
                self.log(f'overlay copy-on-write seed {name} ({os.path.getsize(dst)} bytes)')
        return dst

    # -- INT dispatch
    def handle_int(self, intno):
        uc = self.uc
        eax = uc.reg_read(UC_X86_REG_EAX); ah = (eax >> 8) & 0xff; al = eax & 0xff
        ax = eax & 0xffff
        eip = uc.reg_read(UC_X86_REG_EIP)
        self.int_counts[(intno, ah)] = self.int_counts.get((intno, ah), 0) + 1
        if intno == 0x21:
            self.int21(ah, al)
        elif intno == 0x31:
            self.int31(ax)
        elif intno == 0x10:
            self.log(f'INT10 AH={ah:#04x} AL={al:#04x} @ {eip:#x} (VGA stub)')
            if ah == 0x00:
                self.video_mode = al
            elif ah == 0x0f:
                uc.reg_write(UC_X86_REG_EAX, (eax & ~0xffff) | (80 << 8) | getattr(self, 'video_mode', 3))
        elif intno == 0x16:
            if ah in (0x00, 0x10):
                scan, asc = self.key_queue.pop(0) if self.key_queue else (0x1c, 0x0d)
                uc.reg_write(UC_X86_REG_EAX, (eax & ~0xffff) | (scan << 8) | asc)
            elif ah in (0x01, 0x11):
                efl = uc.reg_read(UC_X86_REG_EFLAGS)
                if self.key_queue:
                    scan, asc = self.key_queue[0]
                    uc.reg_write(UC_X86_REG_EAX, (eax & ~0xffff) | (scan << 8) | asc)
                    uc.reg_write(UC_X86_REG_EFLAGS, efl & ~0x40)
                else:
                    uc.reg_write(UC_X86_REG_EFLAGS, efl | 0x40)
            elif ah in (0x02, 0x12):
                uc.reg_write(UC_X86_REG_EAX, (eax & ~0xffff) | self.shift_flags)
            else:
                self.unimpl.append(f'INT16 AH={ah:#x} @{eip:#x}')
        elif intno == 0x33:
            self.int33(ax)
        elif intno == 0x1a:
            if ah == 0x00:
                self.vtime += 0.05; ticks = int(self.vtime * 18.2) & 0xffffffff
                uc.reg_write(UC_X86_REG_ECX, ticks >> 16)
                uc.reg_write(UC_X86_REG_EDX, ticks & 0xffff)
                uc.reg_write(UC_X86_REG_EAX, eax & ~0xff)
            else:
                self.unimpl.append(f'INT1A AH={ah:#x} @{eip:#x}')
        elif intno == 0x2f:
            if ax == 0x1687:  # DPMI detection: AX=0 present, BX bit0=32-bit
                uc.reg_write(UC_X86_REG_EAX, eax & ~0xffff)
                uc.reg_write(UC_X86_REG_EBX, 1)
                uc.reg_write(UC_X86_REG_ECX, 4)
                uc.reg_write(UC_X86_REG_EDX, 0x005a)
                uc.reg_write(UC_X86_REG_ESI, 0)
                self.log(f'INT2F DPMI detect @ {eip:#x} -> present')
            else:
                uc.reg_write(UC_X86_REG_EAX, eax & ~0xff)
        else:
            self.unimpl.append(f'INT{intno:#x} AH={ah:#x} @{eip:#x}')
            regs = {n: uc.reg_read(r) for n, r in [
                ('eax', UC_X86_REG_EAX), ('ebx', UC_X86_REG_EBX),
                ('ecx', UC_X86_REG_ECX), ('edx', UC_X86_REG_EDX),
                ('esi', UC_X86_REG_ESI), ('edi', UC_X86_REG_EDI),
                ('esp', UC_X86_REG_ESP), ('ebp', UC_X86_REG_EBP),
                ('ds', UC_X86_REG_DS), ('es', UC_X86_REG_ES),
                ('ss', UC_X86_REG_SS), ('cs', UC_X86_REG_CS)]}
            esp = regs['esp']
            stack = [struct.unpack_from('<I', bytes(uc.mem_read(esp+i*4, 4)))[0]
                     for i in range(8)]
            self.log(f'UNIMPL INT{intno:#04x} AH={ah:#04x} @ {eip:#x} '
                     f'regs={ {k: hex(v) for k, v in regs.items()} } '
                     f'stack={[hex(x) for x in stack]}')

    def int33(self, ax):
        uc = self.uc; m = self.mouse
        def setreg(r, v): uc.reg_write(r, v & 0xffffffff)
        if ax == 0:      # reset / detect
            setreg(UC_X86_REG_EAX, 0xffff); setreg(UC_X86_REG_EBX, 2)
            m['visible'] = False
        elif ax == 1: m['visible'] = True
        elif ax == 2: m['visible'] = False
        elif ax == 3:
            setreg(UC_X86_REG_EBX, m['buttons'])
            setreg(UC_X86_REG_ECX, m['x']); setreg(UC_X86_REG_EDX, m['y'])
        elif ax == 4:
            m['x'] = uc.reg_read(UC_X86_REG_ECX) & 0xffff
            m['y'] = uc.reg_read(UC_X86_REG_EDX) & 0xffff
        elif ax == 7:
            m['xmin'] = uc.reg_read(UC_X86_REG_ECX) & 0xffff
            m['xmax'] = uc.reg_read(UC_X86_REG_EDX) & 0xffff
        elif ax == 8:
            m['ymin'] = uc.reg_read(UC_X86_REG_ECX) & 0xffff
            m['ymax'] = uc.reg_read(UC_X86_REG_EDX) & 0xffff
        elif ax in (5, 6):
            setreg(UC_X86_REG_EAX, m['buttons']); setreg(UC_X86_REG_EBX, 0)
            setreg(UC_X86_REG_ECX, m['x']); setreg(UC_X86_REG_EDX, m['y'])
        elif ax == 0x0b:
            setreg(UC_X86_REG_ECX, 0); setreg(UC_X86_REG_EDX, 0)
        # others: no-op success

    def hook_ail(self, addr):
        """Intercept AIL sequence API; return True if handled (ret simulated)."""
        name = AIL_HOOKS.get(addr)
        if not name:
            return False
        uc = self.uc
        esp = uc.reg_read(UC_X86_REG_ESP)
        args = [struct.unpack_from('<I', bytes(uc.mem_read(esp+4+i*4,4)))[0]
                for i in range(4)]
        ret = struct.unpack_from('<I', bytes(uc.mem_read(esp,4)))[0]
        handle = args[0]
        result = 1
        if name == 'init_sequence':
            ptr, seqno = args[1], args[2]
            try:
                head = bytes(uc.mem_read(ptr, 16))
                self.log(f'AIL init ptr bytes {head.hex()}')
                # XMI = FORM XDIR + CAT XMID; outer size does not cover file.
                data = bytes(uc.mem_read(ptr, 262144))
                events, stats = parse_xmi(data)
                timed, dur = events_to_seconds(events)
                self.sequences[handle] = dict(timed=timed, dur=dur, status=3,
                    start=None, idx=0, loop=1, tempo=100, volume=127,
                    notes=stats['note_on'])
                self.log(f'AIL init_sequence handle={handle:#x} ptr={ptr:#x} '
                         f'seq={seqno} notes={stats["note_on"]} dur={dur:.1f}s')
            except Exception as e:
                self.log(f'AIL init_sequence FAILED ptr={ptr:#x}: {e}')
                result = 0
        elif name in ('start_sequence', 'resume_sequence'):
            seq = self.sequences.get(handle)
            if seq:
                seq['status'] = 2; seq['start'] = self.vtime; seq['idx'] = 0
                self.log(f'AIL {name} handle={handle:#x} at vtime {self.vtime:.2f}')
        elif name in ('stop_sequence', 'end_sequence'):
            seq = self.sequences.get(handle)
            if seq:
                seq['status'] = 3 if name == 'stop_sequence' else 1
            self.midi.all_notes_off()
            self.log(f'AIL {name} handle={handle:#x}')
        elif name == 'sequence_status':
            seq = self.sequences.get(handle)
            result = seq['status'] if seq else 0
        elif name == 'set_loop_count':
            seq = self.sequences.get(handle)
            if seq: seq['loop'] = args[1]
            self.log(f'AIL set_loop_count handle={handle:#x} loop={args[1]}')
        elif name == 'set_tempo':
            seq = self.sequences.get(handle)
            if seq: seq['tempo'] = args[1]
        elif name == 'install_DIG_INI':
            # AIL_install_DIG_INI(HDIGDRIVER *driver) -> 0 ok / 2 fail;
            # the real one opens DIG.INI itself, so parse it host-side.
            ini_path = self.find_existing('DIG.INI')
            if ini_path:
                self.dig_ini = parse_dig_ini(open(ini_path, 'r', errors='replace').read())
            self.dig_driver = 0x1e00000
            uc.mem_write(self.dig_driver, b'\0' * 4096)
            if handle and handle < MEM_SIZE - 4:
                uc.mem_write(handle, struct.pack('<I', self.dig_driver))
            result = 0
            self.log(f'AIL install_DIG_INI -> driver {self.dig_driver:#x} ini={self.dig_ini}')
        elif name == 'uninstall_DIG_driver':
            self.log(f'AIL uninstall_DIG_driver {handle:#x}')
            result = 0
        elif name in ('allocate_sample_handle', 'allocate_file_sample'):
            self.next_sample += 0x1000
            result = self.next_sample
            uc.mem_write(result, b'\0' * 1024)
            self.samples[result] = self._new_sample()
            self.log(f'AIL {name} driver={handle:#x} -> {result:#x}')
            if name == 'allocate_file_sample':
                self._set_sample_file(result, args[1], args[2])
        elif name == 'release_sample_handle':
            smp = self.samples.get(handle)
            if smp:
                self.mixer.stop(handle, self.vtime)
                smp['status'] = SMP_FREE
            self.log(f'AIL release_sample_handle {handle:#x}')
        elif name == 'init_sample':
            self.mixer.stop(handle, self.vtime)
            self.samples[handle] = self._new_sample()
            self.log(f'AIL init_sample {handle:#x}')
        elif name == 'set_sample_file':
            result = self._set_sample_file(handle, args[1], args[2])
        elif name == 'set_sample_address':
            smp = self.samples.setdefault(handle, self._new_sample())
            smp['raw_addr'], smp['raw_len'] = args[1], args[2]
            smp['mono16'] = None
            smp['name'] = f'raw@{args[1]:#x}+{args[2]}'
            self.log(f'AIL set_sample_address {handle:#x} addr={args[1]:#x} len={args[2]}')
        elif name == 'set_sample_type':
            smp = self.samples.setdefault(handle, self._new_sample())
            smp['type'], smp['type_flags'] = args[1], args[2]
            self.log(f'AIL set_sample_type {handle:#x} fmt={args[1]} flags={args[2]:#x}')
        elif name == 'start_sample':
            smp = self.samples.get(handle)
            if smp and smp['status'] != SMP_FREE:
                if smp.get('mono16') is None and smp.get('raw_addr'):
                    raw = bytes(uc.mem_read(smp['raw_addr'],
                                            min(smp['raw_len'], 1 << 20)))
                    smp['mono16'] = raw_pcm_to_mono16(raw, smp.get('type', 0))
                if smp.get('mono16'):
                    smp['status'] = SMP_PLAYING
                    smp['position'] = 0
                    self.mixer.start(handle, smp, self.vtime)
                    self.log(f"AIL start_sample {handle:#x} {smp.get('name','')} "
                             f"{len(smp['mono16'])/smp['rate']:.2f}s rate={smp['rate']} "
                             f"vol={smp['volume']} pan={smp['pan']} loop={smp['loop_count']} "
                             f"at vtime {self.vtime:.2f}")
                else:
                    self.log(f'AIL start_sample {handle:#x} NO DATA (ignored)')
            result = 1
        elif name == 'stop_sample':
            smp = self.samples.get(handle)
            if smp and smp['status'] == SMP_PLAYING:
                self.mixer.stop(handle, self.vtime)
                smp['status'] = SMP_STOPPED
            self.log(f'AIL stop_sample {handle:#x}')
        elif name == 'resume_sample':
            smp = self.samples.get(handle)
            if smp and smp['status'] == SMP_STOPPED and smp.get('mono16'):
                smp['status'] = SMP_PLAYING
                self.mixer.start(handle, smp, self.vtime)
            self.log(f'AIL resume_sample {handle:#x}')
        elif name == 'end_sample':
            smp = self.samples.get(handle)
            if smp and smp['status'] not in (SMP_FREE, SMP_DONE):
                self.mixer.stop(handle, self.vtime)
                smp['status'] = SMP_DONE
            self.log(f'AIL end_sample {handle:#x}')
        elif name == 'sample_status':
            self.mixer.render_until(self.vtime)
            smp = self.samples.get(handle)
            result = smp['status'] if smp else SMP_FREE
        elif name == 'active_sample_count':
            self.mixer.render_until(self.vtime)
            result = sum(1 for v in self.samples.values()
                         if v['status'] == SMP_PLAYING)
        elif name in ('set_sample_playback_rate', 'set_sample_volume',
                      'set_sample_pan', 'set_sample_loop_count',
                      'set_sample_position'):
            smp = self.samples.setdefault(handle, self._new_sample())
            key = {'set_sample_playback_rate': 'rate',
                   'set_sample_volume': 'volume',
                   'set_sample_pan': 'pan',
                   'set_sample_loop_count': 'loop_count',
                   'set_sample_position': 'position'}[name]
            smp[key] = args[1]
            if key == 'pan':
                smp['pan_set'] = True
            self.log(f'AIL {name} {handle:#x} = {args[1]}')
        elif name in ('sample_playback_rate', 'sample_volume', 'sample_pan',
                      'sample_loop_count', 'sample_position'):
            smp = self.samples.get(handle, self._new_sample())
            key = {'sample_playback_rate': 'rate', 'sample_volume': 'volume',
                   'sample_pan': 'pan', 'sample_loop_count': 'loop_count',
                   'sample_position': 'position'}[name]
            result = smp.get(key, 0)
        elif name == 'set_digital_master_volume':
            self.mixer.master_volume = max(0, min(127, args[1]))
            self.log(f'AIL set_digital_master_volume = {args[1]}')
        elif name == 'digital_master_volume':
            result = self.mixer.master_volume
        elif name == 'minimum_sample_buffer_size':
            result = 4096
            self.log(f'AIL minimum_sample_buffer_size rate={args[1]} fmt={args[2]} -> {result}')
        elif name == 'sample_buffer_ready':
            result = 1
            self.log(f'AIL sample_buffer_ready {handle:#x} -> 1')
        elif name == 'load_sample_buffer':
            smp = self.samples.setdefault(handle, self._new_sample())
            smp['raw_addr'], smp['raw_len'] = args[2], args[3]
            smp['mono16'] = None
            self.log(f'AIL load_sample_buffer {handle:#x} buf={args[1]} '
                     f'addr={args[2]:#x} len={args[3]} (treated as set_address)')
            result = 1
        elif name == 'set_sample_user_data':
            smp = self.samples.setdefault(handle, self._new_sample())
            smp.setdefault('user', {})[args[1]] = args[2]
        elif name == 'sample_user_data':
            smp = self.samples.get(handle, {})
            result = smp.get('user', {}).get(args[1], 0)
        elif name == 'set_volume':
            seq = self.sequences.get(handle)
            if seq: seq['volume'] = args[1]
        uc.reg_write(UC_X86_REG_EAX, result)
        uc.reg_write(UC_X86_REG_ESP, esp + 4)
        uc.reg_write(UC_X86_REG_EIP, ret)
        return True

    def _new_sample(self):
        # defaults mirror guest init_sample: DONE, rate 11025, loop 1
        return dict(status=SMP_DONE, mono16=None, rate=11025, volume=127,
                    pan=64, pan_set=False, loop_count=1, type=0,
                    type_flags=0, position=0, name='', raw_addr=0, raw_len=0)

    def _identify_wav(self, image):
        """Name a guest WAV image by exact hash against GAME_DIR *.WAV
        (log identification only; playback uses the guest bytes)."""
        if self._wav_index is None:
            self._wav_index = {}
            if os.path.isdir(GAME_DIR):
                for f in os.listdir(GAME_DIR):
                    if f.lower().endswith('.wav'):
                        p = os.path.join(GAME_DIR, f)
                        self._wav_index[hashlib.md5(open(p, 'rb').read()).hexdigest()] = f
        return self._wav_index.get(hashlib.md5(image).hexdigest(), '?')

    def _set_sample_file(self, handle, ptr, block):
        smp = self.samples.setdefault(handle, self._new_sample())
        try:
            head = bytes(self.uc.mem_read(ptr, 12))
            if head[:4] != b'RIFF':
                raise ValueError(f'not RIFF (head={head!r})')
            total = struct.unpack_from('<I', head, 4)[0] + 8
            image = bytes(self.uc.mem_read(ptr, min(total, 1 << 20)))
            wav = parse_wav(image)
        except Exception as e:
            self.log(f'AIL set_sample_file {handle:#x} ptr={ptr:#x} FAILED: {e}')
            return 0
        smp['mono16'] = wav.mono16
        smp['rate'] = wav.rate
        smp['name'] = self._identify_wav(image[:wav.raw_len])
        smp['position'] = 0
        self.log(f"AIL set_sample_file {handle:#x} {smp['name']} block={block} "
                 f"{wav.channels}ch {wav.bits}bit {wav.rate}Hz "
                 f"{wav.frames} frames {wav.duration:.2f}s")
        return 1

    def pump_samples(self):
        self.mixer.render_until(self.vtime)

    def pump_midi(self):
        for seq in self.sequences.values():
            if seq['status'] != 2 or seq['start'] is None:
                continue
            elapsed = self.vtime - seq['start']
            if elapsed >= seq['dur']:
                if seq['loop'] == 0 or seq['loop'] > 1:
                    if seq['loop'] > 1: seq['loop'] -= 1
                    seq['start'] = self.vtime; seq['idx'] = 0; elapsed = 0
                else:
                    seq['status'] = 1
                    self.midi.all_notes_off()
                    self.log('AIL sequence done')
                    continue
            while seq['idx'] < len(seq['timed']) and seq['timed'][seq['idx']][0] <= elapsed:
                self.midi.send(seq['timed'][seq['idx']][1])
                seq['idx'] += 1

    def inject_irq(self, intno):
        """Deliver a hardware IRQ to the guest PM handler, if one is installed.
        Returns True if delivered. BIOS tick/keyboard defaults handled by caller."""
        vec = self.vectors.get(intno)
        self.irq_counts[intno] = self.irq_counts.get(intno, 0) + 1
        if not vec or vec[1] == 0:
            return False
        uc = self.uc
        esp = uc.reg_read(UC_X86_REG_ESP)
        eflags = uc.reg_read(UC_X86_REG_EFLAGS)
        cs = uc.reg_read(UC_X86_REG_CS)
        eip = uc.reg_read(UC_X86_REG_EIP)
        esp -= 12
        uc.mem_write(esp, struct.pack('<III', eip, cs, eflags))
        uc.reg_write(UC_X86_REG_ESP, esp)
        uc.reg_write(UC_X86_REG_EFLAGS, eflags & ~0x300)  # clear IF+TF
        uc.reg_write(UC_X86_REG_CS, 0x08)
        uc.reg_write(UC_X86_REG_EIP, vec[1])
        return True

    def int21(self, ah, al):
        uc = self.uc
        eax = uc.reg_read(UC_X86_REG_EAX)
        edx = uc.reg_read(UC_X86_REG_EDX)
        eip = uc.reg_read(UC_X86_REG_EIP)
        def set_eax(v): uc.reg_write(UC_X86_REG_EAX, v & 0xffffffff)
        if ah == 0x30:      # DOS version; DOS/4GW signature 'DX' in EAX high
            set_eax(0x44580000 | (22 << 8) | 6)
            uc.reg_write(UC_X86_REG_EBX, 0); uc.reg_write(UC_X86_REG_ECX, 0)
        elif ah == 0x25:    # set interrupt vector DS:EDX
            sel = uc.reg_read(UC_X86_REG_DS)
            self.vectors[al] = (sel, edx)
            self.log(f'INT21 set vector {al:#04x} -> {sel:#x}:{edx:#x} @{eip:#x}')
        elif ah == 0x35:    # get interrupt vector
            sel, off = self.vectors.get(al, (0x08, 0x1f03200))
            uc.reg_write(UC_X86_REG_EBX, off)
            uc.reg_write(UC_X86_REG_ES, sel)
        elif ah == 0x3c or ah == 0x3d or ah == 0x5b:  # create/open
            raw = self.read_cstr(edx)
            if raw.lower() in (b'con', b'con:', b'aux', b'prn', b'nul'):
                h = next(i for i in range(5, 255) if i not in self.handles)
                self.handles[h] = open(os.devnull, 'r+b')
                set_eax(h); self.set_cf(False)
                return
            name = self._guest_name(raw)
            access = al & 7 if ah == 0x3d else 2
            if ah == 0x5b and self.find_existing(name) and \
                    os.path.exists(os.path.join(OVERLAY, name)):
                set_eax(80); self.set_cf(True)
                self.log(f'INT21 create-new {name} -> EXISTS')
                return
            if ah == 0x3d and access == 0:
                path = self.find_existing(name)
                if not path:
                    set_eax(2); self.set_cf(True)
                    self.log(f'INT21 open {name} -> NOT FOUND @{eip:#x}')
                    return
                mode = 'rb'
            elif ah == 0x3d:
                if not self.find_existing(name):
                    set_eax(2); self.set_cf(True)
                    self.log(f'INT21 open {name} -> NOT FOUND @{eip:#x}')
                    return
                path = self.overlay_path_for_write(name)
                mode = 'r+b'
            else:  # create/truncate: always overlay, never the original
                os.makedirs(OVERLAY, exist_ok=True)
                path = os.path.join(OVERLAY, name)
                mode = 'w+b'
            try:
                f = open(path, mode)
            except OSError:
                set_eax(5); self.set_cf(True); return
            h = next(i for i in range(5, 255) if i not in self.handles)
            self.handles[h] = f
            self.handle_names[h] = name
            self.handle_paths[h] = path
            self.handle_modes[h] = mode
            self.handle_written[h] = 0
            self.opened.append(name)
            set_eax(h); self.set_cf(False)
            self.log(f'INT21 {"create" if ah!=0x3d else "open"} {name} mode={al:#x} '
                     f'-> handle {h} {"[overlay]" if path.startswith(OVERLAY) else "[game]"} @{eip:#x}')
        elif ah == 0x3e:    # close
            h = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            f = self.handles.pop(h, None)
            if f:
                f.close()
                if self.handle_written.get(h):
                    self.log(f'INT21 close {self.handle_names.get(h)} '
                             f'written={self.handle_written[h]} bytes')
            self.set_cf(False)
        elif ah == 0x3f:    # read
            h = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            count = uc.reg_read(UC_X86_REG_ECX)
            f = self.handles.get(h)
            if f is None:
                set_eax(6); self.set_cf(True); return
            data = f.read(count)
            if count >= 256 or 'xmi' in self.handle_names.get(h,'').lower():
                self.log(f'INT21 read {self.handle_names.get(h)} h={h} {len(data)}/{count} -> {edx:#x}')
            uc.mem_write(edx, data)
            set_eax(len(data)); self.set_cf(False)
        elif ah == 0x40:    # write
            h = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            count = uc.reg_read(UC_X86_REG_ECX)
            if h in (1, 2):
                data = bytes(uc.mem_read(edx, count))
                self.log(f'INT21 write stdout: {data!r}')
                set_eax(count); self.set_cf(False); return
            f = self.handles.get(h)
            if f is None:
                set_eax(6); self.set_cf(True); return
            data = bytes(uc.mem_read(edx, count))
            f.write(data); f.flush()
            self.handle_written[h] = self.handle_written.get(h, 0) + count
            if count and self.handle_written[h] == count:
                self.log(f'INT21 write {self.handle_names.get(h)} first {count} bytes @{eip:#x}')
            set_eax(count); self.set_cf(False)
        elif ah == 0x42:    # seek
            h = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            off = ((uc.reg_read(UC_X86_REG_ECX) & 0xffff) << 16) | (edx & 0xffff)
            if off & 0x80000000: off -= 1 << 32
            f = self.handles.get(h)
            if f is None:
                set_eax(6); self.set_cf(True); return
            try:
                f.seek(off, al)
            except (OSError, ValueError):
                # DOS 允許 seek 到負位置時回錯誤, 不可讓 host 例外殺引擎
                self.log(f'INT21 seek {self.handle_names.get(h)} off={off} whence={al} INVALID')
                set_eax(1); self.set_cf(True); return
            pos = f.tell()
            self.log(f'INT21 seek {self.handle_names.get(h)} off={off} whence={al} -> {pos}')
            set_eax(pos & 0xffff)
            uc.reg_write(UC_X86_REG_EDX, (pos >> 16) & 0xffff)
            self.set_cf(False)
        elif ah == 0x41:    # delete (overlay only)
            raw = self.read_cstr(edx); path, name = self.guest_path(raw)
            if path.startswith(OVERLAY) and os.path.exists(path):
                os.remove(path); self.set_cf(False)
            else:
                set_eax(2); self.set_cf(True)
        elif ah == 0x43:    # get/set attr
            if al == 0 and not self.find_existing(self._guest_name(self.read_cstr(edx))):
                set_eax(2); self.set_cf(True)
            else:
                uc.reg_write(UC_X86_REG_ECX, 0x20); self.set_cf(False)
        elif ah == 0x44:    # IOCTL: regular file, not EOF, seekable
            set_eax(0); self.set_cf(False)
            uc.reg_write(UC_X86_REG_EDX, 0x0042)  # drive C, file (bit7=0)
        elif ah == 0x47:    # get current dir
            uc.mem_write(uc.reg_read(UC_X86_REG_ESI), b'\0')
            self.set_cf(False)
        elif ah == 0x48:    # alloc memory (paragraphs in BX)
            paras = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            addr = self.heap_top; self.heap_top += max(paras*16, 0x1000)
            set_eax(addr >> 4); self.set_cf(False)
        elif ah == 0x49 or ah == 0x4a:
            self.set_cf(False)
        elif ah == 0x4c:    # exit
            self.exit_code = al
            self.log(f'INT21 exit({al}) @{eip:#x}')
            uc.emu_stop()
        elif ah == 0x4e or ah == 0x4f:  # find first/next (overlay+game union)
            if ah == 0x4e:
                pat = self._guest_name(self.read_cstr(edx)).lower()
                names = {}
                for root in (GAME_DIR, OVERLAY):  # overlay wins on size
                    if os.path.isdir(root):
                        for f in os.listdir(root):
                            if fnmatch.fnmatch(f.lower(), pat):
                                names[f.lower()] = (f, os.path.join(root, f))
                self.find_state = sorted(names.values())
                self.log(f'INT21 findfirst {pat} -> {len(self.find_state)} match(es)')
            if self.find_state:
                fname, fpath = self.find_state.pop(0)
                dta = bytearray(43)
                dta[21] = 0x20
                struct.pack_into('<I', dta, 26, os.path.getsize(fpath))
                dta[30:30+len(fname[:12])] = fname[:12].upper().encode()
                uc.mem_write(self.dta_addr, bytes(dta))
                self.set_cf(False)
            else:
                set_eax(18); self.set_cf(True)
        elif ah == 0x09:    # print $-string
            data = bytes(uc.mem_read(edx, 512))
            end = data.find(b'$')
            self.log(f'INT21 print: {data[:end if end>=0 else 512]!r}')
        elif ah == 0x02 or ah == 0x06:
            pass
        elif ah == 0x2a:    # date
            t = time.localtime()
            uc.reg_write(UC_X86_REG_ECX, t.tm_year)
            uc.reg_write(UC_X86_REG_EDX, (t.tm_mon << 8) | t.tm_mday)
            set_eax((eax & ~0xff) | (t.tm_wday + 1) % 7)
        elif ah == 0x2c:    # time (virtual clock, +20ms per poll)
            self.vtime += 0.02
            sec = int(self.vtime) % 60
            uc.reg_write(UC_X86_REG_ECX, (12 << 8) | (int(self.vtime)//60 % 60))
            uc.reg_write(UC_X86_REG_EDX, (sec << 8) | int(self.vtime*100) % 100)
        elif ah == 0x19:    # current drive C:
            set_eax((eax & ~0xff) | 2)
        elif ah == 0x0e:    # select drive
            set_eax((eax & ~0xff) | 26)
        elif ah == 0x1a:    # set DTA
            self.dta_addr = edx
        elif ah == 0x2f:    # get DTA
            uc.reg_write(UC_X86_REG_EBX, self.dta_addr)
        elif ah == 0x51 or ah == 0x62:
            uc.reg_write(UC_X86_REG_EBX, PSP_ADDR >> 4)
        elif ah == 0x36:    # get disk free space: plenty
            set_eax(64)     # sectors/cluster
            uc.reg_write(UC_X86_REG_EBX, 0x7fff)   # avail clusters
            uc.reg_write(UC_X86_REG_ECX, 512)      # bytes/sector
            uc.reg_write(UC_X86_REG_EDX, 0x7fff)   # total clusters
        elif ah == 0x57:    # get/set file date/time
            if al == 0:
                uc.reg_write(UC_X86_REG_ECX, 0)
                uc.reg_write(UC_X86_REG_EDX, 0x5801)  # 2024-01-01-ish
            self.set_cf(False)
        elif ah == 0x45:    # dup handle
            h = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            if h in self.handles:
                nh = next(i for i in range(5, 255) if i not in self.handles)
                self.handles[nh] = self.handles[h]
                self.handle_names[nh] = self.handle_names.get(h, '')
                set_eax(nh); self.set_cf(False)
            else:
                set_eax(6); self.set_cf(True)
        elif ah in (0x39, 0x3a, 0x3b):  # mkdir/rmdir/chdir: flat overlay
            self.set_cf(False)
        elif ah == 0x56:    # rename (overlay only)
            src = self._guest_name(self.read_cstr(edx))
            dst = self._guest_name(self.read_cstr(uc.reg_read(UC_X86_REG_EDI)))
            sp, dp = os.path.join(OVERLAY, src), os.path.join(OVERLAY, dst)
            if os.path.exists(sp):
                os.replace(sp, dp); self.set_cf(False)
                self.log(f'INT21 rename {src} -> {dst} [overlay]')
            else:
                set_eax(2); self.set_cf(True)
        elif ah == 0x59:    # extended error
            set_eax(0)
        elif ah == 0x68:    # commit file
            self.set_cf(False)
        else:
            self.unimpl.append(f'INT21 AH={ah:#x} @{eip:#x}')
            self.log(f'UNIMPL INT21 AH={ah:#04x} AL={al:#04x} EDX={edx:#x} @{eip:#x}')
            self.set_cf(True); set_eax(1)

    def int31(self, ax):
        uc = self.uc
        eip = uc.reg_read(UC_X86_REG_EIP)
        def set_eax(v): uc.reg_write(UC_X86_REG_EAX, v & 0xffffffff)
        if ax == 0x0000:    # alloc descriptors
            n = uc.reg_read(UC_X86_REG_ECX) & 0xffff
            sel = self.next_selector; self.next_selector += 8*max(n, 1)
            set_eax(sel); self.set_cf(False)
        elif ax == 0x0001:  # free descriptor
            self.set_cf(False)
        elif ax == 0x0002:  # segment to descriptor: build LDT entry base=seg<<4
            seg = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            sel = self.next_selector; self.next_selector += 8
            base = seg << 4
            desc = struct.pack('<Q', 0xffff | ((base & 0xffffff) << 16) |
                               (0x92 << 40) | (0xf << 48) | (0xc << 52) |
                               ((base >> 24) << 56))
            uc.mem_write(0x1f02800 + (sel >> 3) * 8, desc)
            self.selectors[sel] = base
            set_eax(sel); self.set_cf(False)
            self.log(f'INT31 0002 seg {seg:#x} -> sel {sel:#x} base {base:#x}')
        elif ax == 0x0003:  # selector increment
            set_eax(8); self.set_cf(False)
        elif ax == 0x0006:  # get segment base
            sel = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            base = self.selectors.get(sel, 0)
            uc.reg_write(UC_X86_REG_ECX, base >> 16)
            uc.reg_write(UC_X86_REG_EDX, base & 0xffff)
            self.set_cf(False)
        elif ax == 0x0007:  # set segment base
            sel = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            base = (uc.reg_read(UC_X86_REG_ECX) << 16) | (uc.reg_read(UC_X86_REG_EDX) & 0xffff)
            self.selectors[sel] = base
            desc = struct.pack('<Q', 0xffff | ((base & 0xffffff) << 16) |
                               (0x92 << 40) | (0xf << 48) | (0xc << 52) |
                               ((base >> 24) << 56))
            if sel & 4:
                uc.mem_write(0x1f02800 + (sel >> 3) * 8, desc)
            self.set_cf(False)
        elif ax == 0x0008:  # set segment limit
            self.set_cf(False)
        elif ax == 0x0009:  # set access rights
            self.set_cf(False)
        elif ax == 0x000a:  # create alias
            set_eax(0x2c); self.set_cf(False)
        elif ax == 0x0100:  # alloc DOS memory: unique selector w/ real LDT base
            paras = uc.reg_read(UC_X86_REG_EBX) & 0xffff
            addr = self.dos_pool; self.dos_pool += max(paras*16, 0x1000)
            sel = self.next_selector; self.next_selector += 8
            limit = max(paras*16 - 1, 0xfff)
            desc = struct.pack('<Q', (limit & 0xffff) | ((addr & 0xffffff) << 16) |
                               (0x92 << 40) | (((limit >> 16) & 0xf) << 48) |
                               (0xc << 52) | ((addr >> 24) << 56))
            uc.mem_write(0x1f02800 + (sel >> 3) * 8, desc)
            self.selectors[sel] = addr
            set_eax(addr >> 4)
            uc.reg_write(UC_X86_REG_EDX, sel)
            self.set_cf(False)
            self.log(f'INT31 0100 alloc DOS paras={paras} -> seg={addr>>4:#x} sel={sel:#x} @{eip:#x}')
        elif ax == 0x0101 or ax == 0x0102:
            self.set_cf(False)
        elif ax == 0x0200:  # get real-mode vector
            bl = uc.reg_read(UC_X86_REG_EBX) & 0xff
            sel, off = self.rm_vectors.get(bl, (0xf000, 0xfff0))
            uc.reg_write(UC_X86_REG_ECX, sel); uc.reg_write(UC_X86_REG_EDX, off)
            self.set_cf(False)
        elif ax == 0x0201:  # set real-mode vector
            bl = uc.reg_read(UC_X86_REG_EBX) & 0xff
            self.rm_vectors[bl] = (uc.reg_read(UC_X86_REG_ECX) & 0xffff,
                                   uc.reg_read(UC_X86_REG_EDX) & 0xffff)
            self.set_cf(False)
        elif ax == 0x0204:  # get protected-mode vector
            bl = uc.reg_read(UC_X86_REG_EBX) & 0xff
            sel, off = self.vectors.get(bl, (0x08, 0x1f03200))
            uc.reg_write(UC_X86_REG_ECX, sel); uc.reg_write(UC_X86_REG_EDX, off)
            self.set_cf(False)
        elif ax == 0x0205:  # set protected-mode vector
            bl = uc.reg_read(UC_X86_REG_EBX) & 0xff
            self.vectors[bl] = (uc.reg_read(UC_X86_REG_ECX) & 0xffff,
                                uc.reg_read(UC_X86_REG_EDX))
            self.log(f'INT31 set PM vector {bl:#04x} -> {self.vectors[bl]} @{eip:#x}')
            self.set_cf(False)
        elif ax == 0x0202:  # get exception vector
            uc.reg_write(UC_X86_REG_ECX, 0x08); uc.reg_write(UC_X86_REG_EDX, 0x1f03200)
            self.set_cf(False)
        elif ax == 0x0203:
            self.set_cf(False)
        elif ax == 0x0300 or ax == 0x0301 or ax == 0x0302:  # real-mode call
            self.log(f'INT31 real-mode call AX={ax:#x} @{eip:#x} (stub ok)')
            self.set_cf(False)
        elif ax == 0x0303:  # alloc real-mode callback
            uc.reg_write(UC_X86_REG_ECX, 0x1000); uc.reg_write(UC_X86_REG_EDX, 0)
            self.set_cf(False)
        elif ax == 0x0304:
            self.set_cf(False)
        elif ax == 0x0305:  # state save/restore addr
            uc.reg_write(UC_X86_REG_EBX, 0); uc.reg_write(UC_X86_REG_ECX, 0)
            uc.reg_write(UC_X86_REG_ESI, 0); uc.reg_write(UC_X86_REG_EDI, 0)
            self.set_cf(False)
        elif ax == 0x0306:  # raw mode switch addr
            uc.reg_write(UC_X86_REG_EBX, 0); uc.reg_write(UC_X86_REG_ECX, 0)
            uc.reg_write(UC_X86_REG_ESI, 0); uc.reg_write(UC_X86_REG_EDI, 0)
            self.set_cf(False)
        elif ax == 0x0400:  # DPMI version
            set_eax(0x005a)  # 0.90
            uc.reg_write(UC_X86_REG_EBX, 0x0005)  # 32-bit, virtual mem
            uc.reg_write(UC_X86_REG_ECX, 4)       # CPU 486
            uc.reg_write(UC_X86_REG_EDX, 0x0870); uc.reg_write(UC_X86_REG_ESI, 0)
            self.set_cf(False)
        elif ax == 0x0500:  # free memory info -> ES:EDI buffer
            edi = uc.reg_read(UC_X86_REG_EDI)
            uc.mem_write(edi, struct.pack('<12I', 0x800000, 0x800000, 0x200000,
                                           0x200000, 0x200000, 0x200000,
                                           0x200000, 0x200000, 0x200000,
                                           0x200000, 0x200000, 0x200000))
            self.set_cf(False)
        elif ax == 0x0501:  # alloc memory block
            size = (uc.reg_read(UC_X86_REG_EBX) << 16) | (uc.reg_read(UC_X86_REG_ECX) & 0xffff)
            addr = self.heap_top; self.heap_top += (size + 0xfff) & ~0xfff
            uc.reg_write(UC_X86_REG_EBX, addr >> 16)
            uc.reg_write(UC_X86_REG_ECX, addr & 0xffff)
            uc.reg_write(UC_X86_REG_ESI, addr >> 16)
            uc.reg_write(UC_X86_REG_EDI, addr & 0xffff)
            self.set_cf(False)
        elif ax == 0x0502 or ax == 0x0503:
            self.set_cf(False)
        elif ax == 0x0600 or ax == 0x0601 or ax == 0x0602 or ax == 0x0603:
            self.set_cf(False)
        elif ax == 0x0702 or ax == 0x0703:
            self.set_cf(False)
        elif ax == 0x0800:  # physical address mapping
            self.set_cf(False)
        elif ax == 0x0900 or ax == 0x0901:  # interrupt flag state
            set_eax(0); self.set_cf(False)
        elif ax == 0x0a00:  # vendor API
            self.set_cf(True)
        elif ax == 0x0e00:  # coprocessor status
            set_eax(0); self.set_cf(False)
        else:
            self.unimpl.append(f'INT31 AX={ax:#x} @{eip:#x}')
            self.log(f'UNIMPL INT31 AX={ax:#06x} @{eip:#x}')
            self.set_cf(True)

def dump_frame(uc, palette, name):
    vga = bytes(uc.mem_read(0xa0000, 320*200))
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    try:
        from PIL import Image
        img = Image.new('RGB', (320,200))
        img.putdata([(palette[p*3]*4, palette[p*3+1]*4, palette[p*3+2]*4) for p in vga])
        img.resize((640,400), Image.NEAREST).save(path)
    except Exception:
        with open(path.replace('.png','.ppm'),'wb') as f:
            f.write(b'P6\n320 200\n255\n')
            for px in vga:
                r,g,b = palette[px*3:px*3+3]
                f.write(bytes([r*4,g*4,b*4]))
    return path


_SNAP_REGS = [('eax', UC_X86_REG_EAX), ('ebx', UC_X86_REG_EBX),
              ('ecx', UC_X86_REG_ECX), ('edx', UC_X86_REG_EDX),
              ('esi', UC_X86_REG_ESI), ('edi', UC_X86_REG_EDI),
              ('ebp', UC_X86_REG_EBP), ('esp', UC_X86_REG_ESP),
              ('eip', UC_X86_REG_EIP), ('eflags', UC_X86_REG_EFLAGS),
              ('cs', UC_X86_REG_CS), ('ds', UC_X86_REG_DS),
              ('es', UC_X86_REG_ES), ('ss', UC_X86_REG_SS),
              ('fs', UC_X86_REG_FS), ('gs', UC_X86_REG_GS)]

def save_snapshot(path, uc, hle, palette, sched):
    """Scripted-verification snapshot (guest RAM + HLE state).
    Contains game memory: private local file, never package it."""
    handles = {}
    for h, f in hle.handles.items():
        handles[h] = (hle.handle_names.get(h, ''), hle.handle_paths.get(h, ''),
                      hle.handle_modes.get(h, 'rb'), f.tell())
    state = dict(
        ram=zlib.compress(bytes(uc.mem_read(0, MEM_SIZE)), 1),
        regs={n: uc.reg_read(r) for n, r in _SNAP_REGS},
        gdtr=uc.reg_read(UC_X86_REG_GDTR), idtr=uc.reg_read(UC_X86_REG_IDTR),
        ldtr=uc.reg_read(UC_X86_REG_LDTR), tr=uc.reg_read(UC_X86_REG_TR),
        palette=bytes(palette), sched=sched,
        vectors=hle.vectors, rm_vectors=hle.rm_vectors,
        pit_divisor=hle.pit_divisor, key_queue=hle.key_queue,
        scan_queue=getattr(hle, 'scan_queue', []), mouse=hle.mouse,
        sequences=hle.sequences, samples=hle.samples,
        dig_ini=hle.dig_ini, dig_driver=hle.dig_driver,
        next_sample=hle.next_sample, heap_top=hle.heap_top,
        dos_pool=hle.dos_pool, selectors=hle.selectors,
        next_selector=hle.next_selector, opened=hle.opened,
        int_counts=hle.int_counts, irq_counts=hle.irq_counts,
        dta_addr=hle.dta_addr, handles=handles,
        mixer=dict(buf=hle.mixer.buf, played=hle.mixer.played,
                   master=hle.mixer.master_volume,
                   rendered_until=hle.mixer.rendered_until,
                   ever_played=hle.mixer.ever_played,
                   voices={h: (v.pos, v.loops_left)
                           for h, v in hle.mixer.voices.items()}),
        midi_sent=hle.midi.sent)
    with open(path, 'wb') as f:
        pickle.dump(state, f, protocol=4)
    return os.path.getsize(path)

def load_snapshot(path, uc, hle, palette):
    from dig import _Voice
    with open(path, 'rb') as f:
        st = pickle.load(f)
    uc.mem_write(0, zlib.decompress(st['ram']))
    palette[:] = st['palette']
    for k in ('vectors', 'rm_vectors', 'pit_divisor', 'key_queue',
              'scan_queue', 'mouse', 'sequences', 'samples', 'dig_ini',
              'dig_driver', 'next_sample', 'heap_top', 'dos_pool',
              'selectors', 'next_selector', 'opened', 'int_counts',
              'irq_counts', 'dta_addr'):
        setattr(hle, k, st[k])
    hle.vtime = st['sched']
    hle.midi.sent = st['midi_sent']
    mx = st['mixer']
    hle.mixer.buf, hle.mixer.played = mx['buf'], mx['played']
    hle.mixer.master_volume = mx['master']
    hle.mixer.rendered_until = mx['rendered_until']
    hle.mixer.ever_played = mx['ever_played']
    for h, (pos, loops) in mx['voices'].items():
        if h in hle.samples:
            v = _Voice(hle.samples[h]); v.pos, v.loops_left = pos, loops
            hle.mixer.voices[h] = v
    for h, (name, fpath, mode, pos) in st['handles'].items():
        try:
            f = open(fpath, mode) if fpath else open(os.devnull, 'r+b')
            f.seek(pos)
        except OSError:
            f = open(os.devnull, 'r+b')
        hle.handles[h] = f
        hle.handle_names[h] = name
        hle.handle_paths[h] = fpath
        hle.handle_modes[h] = mode
        hle.handle_written[h] = 0
    # descriptor tables first, then segments, then general regs
    uc.reg_write(UC_X86_REG_GDTR, st.get('gdtr', (0, 0x1f02000, 0xff, 0)))
    uc.reg_write(UC_X86_REG_IDTR, st.get('idtr', (0, 0, 0x3ff, 0)))
    uc.reg_write(UC_X86_REG_LDTR, st.get('ldtr', (0x38, 0x1f02800, 0xff, 0x82)))
    if st.get('tr'):
        uc.reg_write(UC_X86_REG_TR, st['tr'])
    regmap = dict(_SNAP_REGS)
    for n in ('ds', 'es', 'fs', 'gs', 'ss', 'cs',
              'eax', 'ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp', 'esp',
              'eflags', 'eip'):
        uc.reg_write(regmap[n], st['regs'][n])
    return st['sched']

def main():
    global GAME_DIR, OVERLAY
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    max_insns = int(args[0]) if args else 20_000_000
    window = '--window' in sys.argv
    for a in sys.argv[1:]:
        if a.startswith('--game-dir='):
            GAME_DIR = a.split('=',1)[1]
        elif a.startswith('--overlay='):
            OVERLAY = a.split('=',1)[1]
    if window and not args:
        max_insns = 1 << 62
    logs = []
    def log(s):
        logs.append(s)
        if len(logs) <= 300 or s.startswith(('[','AIL','input','DIG','overlay')) or 'write' in s or 'close' in s or 'findfirst' in s or 'create' in s:
            print(s)
    le = LE(os.path.join(GAME_DIR, 'Z.DAT'))
    for i, o in enumerate(le.objects):
        log(f"obj{i+1} vsize={o['vsize']} base={o['base']:#x} flags={o['flags']:#x} pages={o['pages']}")
    uc = Uc(UC_ARCH_X86, UC_MODE_32)
    nfix = le.load(uc)
    log(f'fixups applied: {nfix} kinds={le.fixup_kinds}')
    # fake PSP + environment
    env = b'COMSPEC=C:\\COMMAND.COM\x00PATH=C:\\\x00\x00\x01\x00Z.DAT\x00'
    uc.mem_write(ENV_ADDR, env)
    psp = bytearray(256)
    struct.pack_into('<H', psp, 0x00, 0x20cd)          # INT20
    struct.pack_into('<H', psp, 0x02, 0x9fff)          # top of memory para
    struct.pack_into('<H', psp, 0x2c, ENV_ADDR >> 4)   # env segment
    struct.pack_into('<I', psp, 0x5c, 0x1000000)       # DOS/4GW heap top (16MB)
    psp[0x80] = 0                                       # cmd tail len
    psp[0x81] = 0x0d
    uc.mem_write(PSP_ADDR, bytes(psp))
    uc.mem_write(0, bytes(psp))  # flat ES:[psp offset] reads land here in Unicorn
    # BIOS data area (40:xx)
    uc.mem_write(0x449, bytes([3]))                    # video mode
    uc.mem_write(0x44a, struct.pack('<H', 80))         # columns
    uc.mem_write(0x463, struct.pack('<H', 0x3d4))      # CRT controller port
    uc.mem_write(0x484, bytes([24]))                   # rows-1
    uc.mem_write(0x410, struct.pack('<H', 0x0021))     # equipment
    hle = HLE(uc, log)
    insn_count = [0]
    last_eips = []
    def hook_code(uc, address, size, data):
        insn_count[0] += 1
        last_eips.append(address)
        if len(last_eips) > 16: last_eips.pop(0)
    def hook_intr(uc, intno, data):
        hle.handle_int(intno)
    def hook_invalid(uc, access, address, size, value, data):
        log(f'INVALID MEM access={access} addr={address:#x} size={size} '
            f'eip={uc.reg_read(UC_X86_REG_EIP):#x}')
        return False
    ports_seen = {}
    palette = bytearray(768)
    pal_idx = [0]
    def hook_in(uc, port, size, data):
        ports_seen[port] = ports_seen.get(port, 0) + 1
        if ports_seen[port] == 1:
            log(f'IN port {port:#x} size {size}')
        if port == 0x3da:
            return 0x09 if ports_seen[port] % 2 else 0x01  # retrace toggling
        if 0x220 <= port <= 0x22f:
            return 0xaa          # SB DSP ready
        if port == 0x388 or port == 0x389:
            return 0x00          # OPL timer flags clear
        if port == 0x40:
            cnt = hle.pit_divisor - int(hle.vtime * 1193182) % max(hle.pit_divisor,1)
            return cnt & 0xff
        if port == 0x60:
            return hle.scan_queue.pop(0) if getattr(hle,'scan_queue',None) else 0x00
        if port == 0x64:
            return 0x01 if getattr(hle,'scan_queue',None) else 0x00
        return 0xff
    hle.scan_queue = []
    def hook_out(uc, port, size, value, data):
        if port == 0x43:
            hle.pit_control = value & 0xff
            hle.pit_latch = None
            log(f'PIT control {value:#04x}')
        elif port == 0x40:
            if hle.pit_latch is None:
                hle.pit_latch = value & 0xff
            else:
                div = hle.pit_latch | ((value & 0xff) << 8)
                hle.pit_divisor = div if div else 65536
                hle.pit_latch = None
                log(f'PIT divisor {hle.pit_divisor} -> {1193182/hle.pit_divisor:.2f} Hz')
        elif port == 0x20:
            pass  # PIC EOI
        if port == 0x3c8:
            pal_idx[0] = value & 0xff
            ports_seen['pal_phase'] = 0
        elif port == 0x3c9:
            palette[(pal_idx[0] % 256) * 3 + (ports_seen.get('pal_phase', 0) % 3)] = value & 0x3f
            ports_seen['pal_phase'] = ports_seen.get('pal_phase', 0) + 1
            if ports_seen['pal_phase'] % 3 == 0:
                pal_idx[0] += 1
        key = ('out', port)
        ports_seen[key] = ports_seen.get(key, 0) + 1
        if ports_seen[key] == 1:
            log(f'OUT port {port:#x} size {size} val {value:#x}')
    # code hook omitted: too slow; insn count via emu count limit
    # Idle quarantine (SR lift 過渡, 2026-12-17): 相同幀 blit 跳過 +
    # 等鍵自旋停 chunk, scheduler 睡到 realtime。LEGEND_IDLE=off 關閉。
    idle_mode = os.environ.get('LEGEND_IDLE', 'sleep').lower()
    blit_state = {'hash': None, 'stable': 0, 'idle_stop': False, 'cooldown': 0,
                  'blit': 0, 'skip': 0, 'waitkey': 0}
    def hook_blit(uc, address, size, data):
        blit_state['blit'] += 1
        if os.environ.get('LEGEND_BLIT_LOG') and blit_state['blit'] % 50 == 0:
            log(f"blit #{blit_state['blit']} skip={blit_state['skip']}")
        if idle_mode == 'off':
            return
        if blit_state['cooldown'] > 0:
            blit_state['cooldown'] -= 1
            return
        src = struct.unpack('<I', bytes(uc.mem_read(0x51c7f,4)))[0]
        if src >= 0x2000000:
            blit_state['stable'] = 0; blit_state['hash'] = None
            return
        h = zlib.crc32(uc.mem_read(src, 64000))
        if h != blit_state['hash'] or hle.key_queue or hle.scan_queue or hle.mouse['buttons']:
            blit_state['hash'] = h; blit_state['stable'] = 0
            return
        if zlib.crc32(uc.mem_read(0xa0000, 64000)) != h:
            blit_state['stable'] = 0; blit_state['cooldown'] = 60
            return
        blit_state['stable'] += 1; blit_state['skip'] += 1
        esp = uc.reg_read(UC_X86_REG_ESP)
        ret = struct.unpack('<I', bytes(uc.mem_read(esp,4)))[0]
        uc.reg_write(UC_X86_REG_ESP, esp + 4)
        uc.reg_write(UC_X86_REG_EFLAGS, uc.reg_read(UC_X86_REG_EFLAGS) & ~0x400)
        uc.reg_write(UC_X86_REG_EIP, ret)
        if blit_state['stable'] >= 8:
            blit_state['idle_stop'] = True
            uc.emu_stop()
    def hook_waitkey(uc, address, size, data):
        if hle.key_queue or hle.scan_queue or uc.mem_read(0x51b6b, 1)[0]:
            return
        blit_state['idle_stop'] = True; blit_state['waitkey'] += 1
        uc.emu_stop()
    def hook_ail_code(uc, address, size, data):
        hle.hook_ail(address)
    for a in AIL_HOOKS:
        uc.hook_add(UC_HOOK_CODE, hook_ail_code, None, a, a)
    uc.hook_add(UC_HOOK_CODE, hook_blit, None, BLIT_ADDR, BLIT_ADDR)
    if idle_mode != 'off':
        uc.hook_add(UC_HOOK_CODE, hook_waitkey, None, 0x20c3b, 0x20c3b)
    uc.hook_add(UC_HOOK_INTR, hook_intr)
    uc.hook_add(UC_HOOK_INSN, hook_in, None, 1, 0, UC_X86_INS_IN)
    uc.hook_add(UC_HOOK_INSN, hook_out, None, 1, 0, UC_X86_INS_OUT)
    uc.hook_add(UC_HOOK_MEM_INVALID, hook_invalid)
    entry = le.objects[le.eipobj-1]['base'] + le.eip
    esp = le.objects[le.espobj-1]['base'] + le.esp
    log(f'entry={entry:#x} esp={esp:#x}')
    # Flat GDT: index1 code, rest data, all base 0 limit 4GB.
    # Selectors the startup uses (0x24 PSP, 0x2c data) must be valid.
    def desc(access):
        return struct.pack('<Q', 0xffff | (access << 40) | (0xf << 48) | (0xc << 52))
    gdt = bytearray(b'\0' * 8 + desc(0x9a) + desc(0x92) * 30)
    # GDT index7 (0x38): LDT descriptor, base 0x2800 (DOS/4GW 0x24/0x2c are LDT)
    ldt_desc = struct.pack('<Q', 0xff | ((0x1f02800 & 0xffffff) << 16) | (0x82 << 40) | ((0x1f02800 >> 24) << 56))
    gdt[7*8:8*8] = ldt_desc
    gdt[8*8:9*8] = struct.pack('<Q', 0xffff | (0x400 << 16) | (0x92 << 40) | (0xf << 48) | (0xc << 52))
    uc.mem_write(0x1f02000, bytes(gdt))
    ldt = bytearray(b'\0' * 8 + desc(0x9a) + desc(0x92) * 30)
    ldt[8*8:9*8] = struct.pack('<Q', 0xffff | (0x400 << 16) | (0x92 << 40) | (0xf << 48) | (0xc << 52))
    uc.mem_write(0x1f02800, bytes(ldt))
    uc.mem_write(0x1f03100, struct.pack('<HI', len(gdt) - 1, 0x1f02000))
    # Bootstrap stub: lgdt + lldt + load segment regs.
    stub = (b'\x0f\x01\x15\x00\x31\xf0\x01'  # lgdt [0x1f03100]
            b'\x66\xb8\x38\x00\x0f\x00\xd0'  # mov ax,0x38; lldt ax
            b'\x66\xb8\x2c\x00'      # mov ax,0x2c
            b'\x8e\xd8\x8e\xd0\x8e\xe0\x8e\xe8'  # ds,ss,fs,gs
            b'\x66\xb8\x24\x00'      # mov ax,0x24
            b'\x8e\xc0'              # es
            b'\xea' + struct.pack('<IH', entry, 0x08))  # jmp far 08:entry
    uc.mem_write(0x1f03000, stub)
    uc.mem_write(0x1f03200, b'\xcf')  # default IRET stub
    for reg, val in [(UC_X86_REG_ESP, esp), (UC_X86_REG_EBP, 0),
                     (UC_X86_REG_EAX, 0x44580000), (UC_X86_REG_EBX, 0),
                     (UC_X86_REG_ECX, 0), (UC_X86_REG_EDX, 0),
                     (UC_X86_REG_ESI, 0), (UC_X86_REG_EDI, 0)]:
        uc.reg_write(reg, val)
    err = None
    # Scripted input: LEGEND_KEYS="sec:key,sec:key" key in enter/space/esc/up/down/left/right/a-z/0-9
    from frontend import KEY as keymap, TitleBar, CheatReserve
    script = []
    for part in os.environ.get('LEGEND_KEYS','').split(','):
        if ':' in part:
            t,k = part.split(':',1)
            k = k.strip().lower()
            if '*' in k:  # key*N[:dt] repeat, default dt=0.35s
                bits = k.split(':')
                k, n = bits[0].split('*',1)
                dt = float(bits[1]) if len(bits) > 1 else 0.35
                for i in range(int(n)):
                    script.append((float(t) + i*dt, k))
            else:
                script.append((float(t), k))
    script.sort()
    # LEGEND_MOUSE="sec:x,y,click;sec:x,y,down;sec:x,y,up;sec:x,y,move"
    # coordinates in guest mouse space (x 0..639, y 0..399 as INT33 sees)
    mouse_script = []
    for part in os.environ.get('LEGEND_MOUSE','').split(';'):
        if ':' in part:
            t, rest = part.split(':',1)
            xy = rest.split(',')
            if len(xy) >= 2:
                mouse_script.append((float(t), int(xy[0]), int(xy[1]),
                                     xy[2].strip().lower() if len(xy) > 2 else 'click'))
    mouse_script.sort()
    # LEGEND_CHEAT_AT="sec:f12,sec:caps" headless 金手指驗證
    cheat_script = []
    for part in os.environ.get('LEGEND_CHEAT_AT','').split(','):
        if ':' in part:
            t,k = part.split(':',1)
            cheat_script.append((float(t), k.strip().lower()))
    cheat_script.sort()
    snap_prefix = os.environ.get('LEGEND_SNAP', 'm3-frame')
    CHUNK = int(os.environ.get('LEGEND_CHUNK', '100000' if window else '500000'))
    VCPU_HZ = int(os.environ.get('LEGEND_VCPU_HZ', '16000000'))
    addr = 0x1f03000
    frontend = None
    title = TitleBar(); cheat = CheatReserve(title, log=log)
    if window:
        try:
            from frontend import PygameFrontend
            frontend = PygameFrontend(log, title, cheat,
                                      fullscreen='--fullscreen' in sys.argv)
            midi_name = hle.midi.name or 'MIDI 未連接 (找不到 USB MIDI)'
            title.suffix = f' | {midi_name} | F11 濾鏡 Alt+Enter 全螢幕'
            title.show(f'MIDI: {midi_name}', secs=5.0)
        except ImportError as e:
            log(f'pygame unavailable ({e}); install: py -m pip install pygame-ce')
            raise SystemExit(2)
    pal_lut = [bytes([min(255, palette[i*3]*255//63),
                      min(255, palette[i*3+1]*255//63),
                      min(255, palette[i*3+2]*255//63)]) for i in range(256)]
    last_present = [0.0]
    black_frame = bytes(320*200*3)
    shown_black = [False]
    def present(force=False):
        if not frontend:
            return
        # 開頭花屏修正 (2026-12-17): guest 物件 base 0x20000 大小約 1MB,
        # 涵蓋 A0000; 第一次 blit 前 A0000 是 guest heap 資料不是畫面,
        # 直接呈現就是整幀噪點。首幀 blit 前呈現黑畫面, 不清記憶體
        # (清了會破壞 guest 資料)。第一次 blit 即標題幀 (實跑驗證)。
        if blit_state['blit'] == 0:
            if not shown_black[0]:
                shown_black[0] = True
                frontend.present(black_frame)
            return
        now = time.monotonic()
        if not force and now - last_present[0] < 1/60:
            return
        last_present[0] = now
        # palette 可能 fade, 每幀重建通道表; translate+切片交錯取代
        # 64K 次 Python join, 降低走路幀呈現成本與抖動。
        rt = bytes(min(255, palette[i*3]*255//63) for i in range(256))
        gt = bytes(min(255, palette[i*3+1]*255//63) for i in range(256))
        bt = bytes(min(255, palette[i*3+2]*255//63) for i in range(256))
        vga = bytes(uc.mem_read(0xa0000, 320*200))
        rgb = bytearray(320*200*3)
        rgb[0::3] = vga.translate(rt)
        rgb[1::3] = vga.translate(gt)
        rgb[2::3] = vga.translate(bt)
        frontend.present(bytes(rgb))
    pending_breaks = []  # (sched, break_scancode) 放開碼, 否則 guest 以為鍵一直按著
    def inject_key(k):
        nonlocal addr
        scan, asc = keymap.get(k, (0x1e, ord(k[0]) if k else 0))
        hle.key_queue.append((scan, asc))
        hle.scan_queue.append(scan)
        pending_breaks.append((sched + 0.12, scan | 0x80))
        if uc.reg_read(UC_X86_REG_EFLAGS) & 0x200:
            hle.inject_irq(9)
            addr = uc.reg_read(UC_X86_REG_EIP)
    done = 0; timer_acc = 0.0; snap_at = 1.0; sched = 0.0
    # Snapshot restore (scripted verification): LEGEND_SNAPSHOT_IN=path
    # replaces the boot state; script times stay absolute sched seconds.
    if os.environ.get('LEGEND_SNAPSHOT_IN'):
        sched = load_snapshot(os.environ['LEGEND_SNAPSHOT_IN'], uc, hle, palette)
        addr = uc.reg_read(UC_X86_REG_EIP)
        snap_at = int(sched) + 1.0
        log(f'snapshot restored at sched {sched:.2f} eip {addr:#x}')
    snap_out_at = float(os.environ.get('LEGEND_SNAP_AT', '0') or 0)
    snap_saved = [False]
    wall0 = time.monotonic()
    try:
        while done < max_insns and hle.exit_code is None:
            blit_state['idle_stop'] = False
            uc.emu_start(addr, 0, timeout=10_000_000, count=CHUNK)
            addr = uc.reg_read(UC_X86_REG_EIP)
            if blit_state['idle_stop'] and idle_mode != 'off':
                dt = hle.pit_divisor / 1193182.0
                nap = wall0 + sched + dt - time.monotonic()
                if nap > 0:
                    time.sleep(min(nap, 0.05))
            else:
                dt = CHUNK / VCPU_HZ
                if window:
                    # Frame pacing 微調 (2026-12-17 走路有點頓):
                    # 每 chunk 睡到 realtime 截止點, 幀間隔均勻;
                    # 落後超過 100ms 重新同步基準, 避免追趕爆發。
                    nap = wall0 + sched + dt - time.monotonic()
                    if nap > 0:
                        time.sleep(min(nap, 0.02))
                    elif nap < -0.1:
                        wall0 = time.monotonic() - sched - dt
            done += int(dt * VCPU_HZ)
            sched += dt; hle.vtime = sched
            if snap_out_at and not snap_saved[0] and sched >= snap_out_at:
                snap_saved[0] = True
                sp = os.environ.get('LEGEND_SNAPSHOT_OUT', 'legend-snap.pkl')
                sz = save_snapshot(sp, uc, hle, palette, sched)
                log(f'snapshot saved {sp} ({sz} bytes) at sched {sched:.2f}')
                if os.environ.get('LEGEND_SNAP_EXIT'):
                    break
            hle.pump_midi()
            hle.pump_samples()
            if frontend:
                frontend.play_dig(hle.mixer.drain_new())
            chunk_eip = uc.reg_read(UC_X86_REG_EIP)
            if frontend:
                live_keys, focus_lost = frontend.poll()
                if focus_lost:
                    hle.midi.all_notes_off()   # 失焦 panic, 防 SC-8850 掛音
                for k in live_keys:
                    inject_key(k)
                hle.shift_flags = frontend.shift_flags
                hle.mouse['x'] = frontend.mouse['x']
                hle.mouse['y'] = frontend.mouse['y']
                hle.mouse['buttons'] = frontend.mouse['buttons']
                if frontend.quit:
                    hle.midi.all_notes_off()
                    break
            while cheat_script and cheat_script[0][0] <= sched:
                _, k = cheat_script.pop(0)
                log(f'input cheat {k} at sched {sched:.2f} before={cheat.read_state(uc)}')
                if k == 'caps':
                    cheat.toggle_caps()
                else:
                    cheat.press_f12()
            cheat.apply(uc)
            present()
            # scripted keys due (headless 驗證用)
            while script and script[0][0] <= sched:
                _, k = script.pop(0)
                log(f'input key {k} at sched {sched:.2f}')
                inject_key(k)
            while pending_breaks and pending_breaks[0][0] <= sched:
                _, bscan = pending_breaks.pop(0)
                hle.scan_queue.append(bscan)
                if uc.reg_read(UC_X86_REG_EFLAGS) & 0x200:
                    hle.inject_irq(9)
                    addr = uc.reg_read(UC_X86_REG_EIP)
            while mouse_script and mouse_script[0][0] <= sched:
                _, mx, my, act = mouse_script.pop(0)
                hle.mouse['x'], hle.mouse['y'] = mx, my
                if act in ('click', 'down'):
                    hle.mouse['buttons'] |= 1
                if act == 'up':
                    hle.mouse['buttons'] &= ~1
                log(f'input mouse {act} ({mx},{my}) at sched {sched:.2f}')
                if act == 'click':
                    mouse_script.append((sched + 0.15, mx, my, 'up'))
                    mouse_script.sort()
            # timer IRQ0
            period = hle.pit_divisor / 1193182.0
            timer_acc += dt
            while timer_acc >= period:
                timer_acc -= period
                tick = struct.unpack('<I', bytes(uc.mem_read(0x46c,4)))[0] + 1
                uc.mem_write(0x46c, struct.pack('<I', tick & 0xffffffff))
                if uc.reg_read(UC_X86_REG_EFLAGS) & 0x200:
                    if hle.inject_irq(8):
                        addr = uc.reg_read(UC_X86_REG_EIP)
                    elif 0x1c in hle.vectors:
                        hle.inject_irq(0x1c)
                        addr = uc.reg_read(UC_X86_REG_EIP)
            if sched >= snap_at:
                snap_at += float(os.environ.get('LEGEND_SNAP_EVERY', '1'))
                vga = bytes(uc.mem_read(0xa0000, 320*200))
                nz = sum(1 for b in vga if b)
                reentry = struct.unpack('<I', bytes(uc.mem_read(0x575d2,4)))[0]
                log(f'[sched {sched:.1f}s insns {done//1000000}M eip {chunk_eip:#x} '
                    f'reentry {reentry} VGA nz {nz} hash {hashlib.md5(vga).hexdigest()[:8]} palnz {sum(1 for b in palette if b)} files {len(hle.opened)} last {hle.opened[-3:]}]')
                dump_frame(uc, palette, f'{snap_prefix}-{int(sched):02d}s.png')
    except UcError as e:
        err = str(e)
    log(f'MIDI sent: {hle.midi.sent}')
    hle.pump_samples()
    dig_stats = hle.mixer.stats()
    log(f'DIG samples played: {dig_stats["played"]} '
        f'{[(round(t,2),n,round(d,2)) for t,n,d in hle.mixer.played]}')
    log(f'DIG mix: {dig_stats}')
    if dig_stats['played']:
        dig_path = os.environ.get('LEGEND_DIG_WAV',
            os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dig-mix.wav'))
        hle.mixer.write_wav(dig_path)
        log(f'wrote DIG mix WAV {dig_path}')
    if os.path.isdir(OVERLAY):
        ov = sorted((f, os.path.getsize(os.path.join(OVERLAY, f)))
                    for f in os.listdir(OVERLAY))
        log(f'overlay files: {ov}')
    log(f'irq counts: {hle.irq_counts} vectors: '
        f'{{ {", ".join(f"{k:#x}:{v[0]:#x}:{v[1]:#x}" for k,v in sorted(hle.vectors.items()))} }}')
    eip = uc.reg_read(UC_X86_REG_EIP)
    log(f'--- stop: insns={insn_count[0]} eip={eip:#x} err={err} exit={hle.exit_code}')
    log(f'last eips: {[hex(x) for x in last_eips]}')
    log(f'opened files ({len(hle.opened)}): {hle.opened[:40]}')
    log(f'int counts: {sorted(((hex(i),hex(a),c) for (i,a),c in hle.int_counts.items()))}')
    log(f'unimplemented ({len(hle.unimpl)}): {hle.unimpl[:20]}')
    # dump VGA-ish memory signature
    try:
        vga = bytes(uc.mem_read(0xa0000, 320*200))
        nz = sum(1 for b in vga if b)
        log(f'VGA A0000 nonzero bytes: {nz}')
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'm3-title.ppm'), 'wb') as f:
            f.write(b'P6\n320 200\n255\n')
            for px in vga:
                r, g, b = palette[px*3:px*3+3]
                f.write(bytes([r*4, g*4, b*4]))
        log('wrote m3-title.ppm')
    except Exception as e:
        log(f'VGA dump failed {e}')
    with open(os.environ.get('LEGEND_LOG', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'm3-run.log')), 'w') as f:
        f.write('\n'.join(logs) + '\n')

if __name__ == '__main__':
    main()
