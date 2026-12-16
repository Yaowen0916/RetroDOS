#!/usr/bin/env python3
"""金庸群俠傳 M3 Windows 前端 (pygame/SDL2).

設計原則 (RetroDOS 一致性):
- 嚴格 4:3: 320x200 VGA 以 4:3 顯示 (DOS 非方形像素), 視窗預設
  960x720; 全螢幕/任意視窗尺寸時中央最大 4:3, 兩側/上下補咖啡純色
  RGB 26,17,11 (#1a110b), 不裁切、不加字、不拉伸。
- F11 濾鏡循環 (RetroDOS 統一, 非全螢幕); Alt+Enter 全螢幕切換。
- 系統訊息走視窗 Title, 不疊在遊戲畫面上。
- CAPS LOCK 無敵 (HP 鎖滿) / F12 錢+經驗 MAX / RT / LT 同 F12。
  位址由存檔結構定位+guest RAM 簽名驗證 (見 LegendCheat)。

原版鍵位 (操作手冊, 見 M3 報告引用):
- 九宮格 7/9/1/3 = 左上(西)/右上(北)/左下(南)/右下(東) 斜向移動,
  戰鬥移動與招式方向同; 方向鍵亦可走動, 選單上下/物品左右選擇。
- 空白鍵 = 對話/調查/推進對話/確定; Enter = 確定; Esc = 叫出選單/
  取消/跳過片頭; Ctrl+空白 = 注音/英數切換; 倒退鍵刪字;
  Y/N 提示; PageUp/PageDown 物品翻頁; 字母數字 = 注音輸入。
- 手冊未載滑鼠操作, M2 log 亦無 INT33 呼叫: 滑鼠只更新 INT33
  狀態供 guest 若有輪詢, 不合成按鍵 (不發明語意)。

搖桿 (依原版鍵位頻率/語意對應, 非原版功能):
- 十字鍵 = 方向鍵 (選單+走動皆通); 左搖桿斜向四扇區 = 九宮格
  7/9/1/3 (等角移動車道), 按住連發。
- A = 空白 (對話/確定, 最高頻); B = Esc (選單/取消);
  Y = Enter (確定); X = Y 鍵 (屬性/Y-N 提示接受, 前端便利);
  LB/RB = PageUp/PageDown; Start = Enter; Back/Select = Esc;
  LT/RT = 銀兩+經驗 MAX (同 F12)。
"""
import math
import os
import re
import struct
import time

COFFEE = (26, 17, 11)
SRC_W, SRC_H = 320, 200
DEFAULT_WIN = (960, 720)          # 嚴格 4:3
FILTERS = ('off', 'smooth', 'scanline', 'crt')
FILTER_LABEL = {'off': '關 (nearest)', 'smooth': '平滑',
                'scanline': '掃描線', 'crt': 'CRT (掃描線+磷光罩+暗角)'}
CRT_SCAN = 0.60                   # Retro CRT 規格預設 60%

# (scancode, ascii) -- DOS BIOS INT16 格式
KEY = {
    'esc': (0x01, 0x1b), 'enter': (0x1c, 0x0d), 'space': (0x39, 0x20),
    'ctrl_space': (0x39, 0x00), 'backspace': (0x0e, 0x08), 'tab': (0x0f, 0x09),
    'up': (0x48, 0), 'down': (0x50, 0), 'left': (0x4b, 0), 'right': (0x4d, 0),
    'pgup': (0x49, 0), 'pgdn': (0x51, 0), 'home': (0x47, 0), 'end': (0x4f, 0),
    'kp7': (0x47, ord('7')), 'kp9': (0x49, ord('9')),
    'kp1': (0x4f, ord('1')), 'kp3': (0x51, ord('3')),
    'kp8': (0x48, ord('8')), 'kp2': (0x50, ord('2')),
    'kp4': (0x4b, ord('4')), 'kp6': (0x4d, ord('6')),
    'kp5': (0x4c, ord('5')), 'kp0': (0x52, ord('0')),
    'kp_enter': (0x1c, 0x0d),
}
for _row, _base in [('1234567890', 0x02), ('qwertyuiop', 0x10),
                    ('asdfghjkl', 0x1e), ('zxcvbnm', 0x2c)]:
    for _i, _ch in enumerate(_row):
        KEY[_ch] = (_base + _i, ord(_ch))
KEY['-'] = (0x0c, ord('-')); KEY['='] = (0x0d, ord('='))
KEY[','] = (0x33, ord(',')); KEY['.'] = (0x34, ord('.'))
KEY['/'] = (0x35, ord('/')); KEY[';'] = (0x27, ord(';'))
KEY["'"] = (0x28, ord("'")); KEY['['] = (0x1a, ord('['))
KEY[']'] = (0x1b, ord(']')); KEY['\\'] = (0x2b, ord('\\'))
KEY['`'] = (0x29, ord('`'))

REPEAT_KEYS = {'up', 'down', 'left', 'right',
               'kp7', 'kp9', 'kp1', 'kp3', 'kp8', 'kp2', 'kp4', 'kp6'}
REPEAT_DELAY, REPEAT_RATE = 0.35, 0.12

# pygame joystick button index (Xbox 佈局, SDL 慣例) -> guest key / action
PAD_BUTTON = {0: 'space',        # A 對話/確定
              1: 'esc',          # B 選單/取消
              2: 'y',            # X 接受 Y/N 提示
              3: 'enter',        # Y 確定
              4: 'pgup',         # LB
              5: 'pgdn',         # RB
              6: 'esc',          # Back/Select
              7: 'enter'}        # Start
PAD_CHEAT_BUTTON = {8: 'lt', 9: 'rt'}   # 若驅動回報為按鈕; 軸另處理


def viewport(win_w, win_h):
    """中央最大嚴格 4:3 矩形 (x, y, w, h); 其餘為咖啡側邊。"""
    w = min(win_w, win_h * 4 // 3)
    h = w * 3 // 4
    if h > win_h:
        h = win_h
        w = h * 4 // 3
    return ((win_w - w) // 2, (win_h - h) // 2, w, h)


def mouse_to_guest(mx, my, rect):
    """視窗座標 -> INT33 座標 (0..639, 0..399, DOS 滑鼠慣例 2x)。"""
    x, y, w, h = rect
    gx = (mx - x) * 640 // max(w, 1)
    gy = (my - y) * 400 // max(h, 1)
    return (max(0, min(639, gx)), max(0, min(399, gy)))


def stick_sector(ax, ay, dead=0.45):
    """左搖桿 -> 九宮格斜向鍵名或 None。螢幕座標 ay 向下為正:
    右上=kp9(北) 左上=kp7(西) 左下=kp1(南) 右下=kp3(東)。"""
    if math.hypot(ax, ay) < dead:
        return None
    if abs(ax) < 0.35 or abs(ay) < 0.35:
        return None                     # 正向扇區不發鍵, 避免誤觸車道
    if ax > 0:
        return 'kp9' if ay < 0 else 'kp3'
    return 'kp7' if ay < 0 else 'kp1'


class TitleBar:
    """Title 訊息佇列: 訊息顯示數秒後回基底標題, 不疊遊戲畫面。"""
    BASE = '金庸群俠傳 (RetroDOS) - Legend M3'

    def __init__(self, clock=time.monotonic):
        self.clock = clock
        self.msg, self.until = '', 0.0
        self.suffix = ''                # 常駐尾綴 (MIDI 裝置/濾鏡)

    def show(self, msg, secs=3.0):
        self.msg, self.until = msg, self.clock() + secs

    def text(self):
        if self.msg and self.clock() < self.until:
            return f'{self.BASE} | {self.msg}'
        return f'{self.BASE}{self.suffix}'


class LegendCheat:
    """金庸金手指 (2026-12-16 定址, 不猜位址)。

    存檔結構證據 (RANGER.GRP/R1.GRP 本機比對):
    - Basic 836B: team[6] int16 @+24, inventory 200 組 (id,count)
      int16 對 @+36; 銀兩是物品 id=174 (物品表名), R1 存檔
      count=9999 為上限證據 -> F12 設 9999 (無此格時用第一空格)。
    - Role 182B/人: Level int16 @+30, Exp @+32, HP @+34,
      MaxHP @+36, Hurt @+38, Poison @+40 (胡斐 Lv3/Exp150/
      HP56、程靈素 Lv2/Exp50/HP26 與結構吻合; R1 主角
      HP/MaxHP=650/650)。
    - Guest RAM 靜態緩衝 (menu snapshot 簽名唯一命中):
      Basic 0xC0834, Roles 0x9014C。寫入前逐項結構驗證,
      驗證失敗改全 RAM 簽名掃描, 找不到就不寫 (Title 提示)。
    F12/LT/RT: 銀兩 9999 + 隊伍全員 Exp 9999。
    CAPS: 隊伍 HP 鎖 MaxHP, Hurt/Poison 清零 (每 chunk 回寫)。
    """
    BASIC_ADDR = 0xC0834
    ROLES_ADDR = 0x9014C
    ROLE_SIZE = 182
    MONEY_ITEM = 174
    MONEY_MAX = 9999
    EXP_MAX = 9999

    def __init__(self, title, log=None):
        self.title = title
        self.log = log or (lambda msg: None)
        self.caps_on = False
        self.f12_count = 0
        self.rt_count = 0
        self.lt_count = 0
        self._pending_f12 = False
        self.basic_addr = None
        self.roles_addr = None
        self.last_result = None

    def toggle_caps(self):
        self.caps_on = not self.caps_on
        self.title.show(f'CAPS 無敵 HP 鎖滿: {"開" if self.caps_on else "關"}')
        return self.caps_on

    def press_f12(self):
        self.f12_count += 1
        self._pending_f12 = True
        self.title.show('F12 銀兩+經驗 MAX')

    def press_trigger(self, which):
        if which == 'rt':
            self.rt_count += 1
        else:
            self.lt_count += 1
        self._pending_f12 = True
        self.title.show(f'{which.upper()} 銀兩+經驗 MAX')

    @staticmethod
    def _h(uc, addr):
        return struct.unpack('<h', bytes(uc.mem_read(addr, 2)))[0]

    @staticmethod
    def _put_h(uc, addr, val):
        uc.mem_write(addr, struct.pack('<h', val))

    def _valid_basic(self, uc, addr):
        try:
            team = [self._h(uc, addr + 24 + i * 2) for i in range(6)]
            if not (0 <= team[0] < 320):
                return False
            if any(not (t == -1 or 0 <= t < 320) for t in team):
                return False
            seen = 0
            for i in range(200):
                iid = self._h(uc, addr + 36 + i * 4)
                cnt = self._h(uc, addr + 38 + i * 4)
                if iid == -1:
                    if cnt != 0:
                        return False
                elif 0 <= iid < 200 and 0 <= cnt <= 9999:
                    seen += 1
                else:
                    return False
            return seen >= 1
        except Exception:
            return False

    def _valid_roles(self, uc, addr):
        try:
            for role in range(10):
                o = addr + role * self.ROLE_SIZE
                if self._h(uc, o) != role:
                    return False
                level, exp = self._h(uc, o + 30), self._h(uc, o + 32)
                hp, maxhp = self._h(uc, o + 34), self._h(uc, o + 36)
                if not (1 <= level <= 99):  # exp int16 可溢位為負 (高階角色)
                    return False
                if not (0 <= hp <= maxhp and 1 <= maxhp <= 9999):
                    return False
            return True
        except Exception:
            return False

    def _locate(self, uc):
        if self.basic_addr is not None and self.roles_addr is not None:
            if (self._valid_basic(uc, self.basic_addr)
                    and self._valid_roles(uc, self.roles_addr)):
                return True
            self.basic_addr = self.roles_addr = None
        if (self._valid_basic(uc, self.BASIC_ADDR)
                and self._valid_roles(uc, self.ROLES_ADDR)):
            self.basic_addr, self.roles_addr = self.BASIC_ADDR, self.ROLES_ADDR
            return True
        # 簽名掃描 fallback: Basic team/inventory 形狀 + Role id 序列
        try:
            ram = bytes(uc.mem_read(0, 32 * 1024 * 1024))
        except Exception:
            return False
        basic_pat = re.compile(
            rb'.{24}(?:[\x00-\x3f]\x01|.{2})(?:\xff\xff|.{2}){5}'
            rb'(?:(?:[\x00-\xc7]\x00|\xff\xff).{2}){8}', re.S)
        basics = [m.start() for m in basic_pat.finditer(ram)
                  if m.start() % 2 == 0 and self._valid_basic(uc, m.start())]
        role_pat = re.compile(b''.join(
            struct.pack('<h', i) + b'.{180}' for i in range(4)), re.S)
        roles = [m.start() for m in role_pat.finditer(ram)
                 if self._valid_roles(uc, m.start())]
        if len(basics) == 1 and len(roles) == 1:
            self.basic_addr, self.roles_addr = basics[0], roles[0]
            self.log(f'cheat located basic={basics[0]:#x} roles={roles[0]:#x}')
            return True
        self.log(f'cheat locate failed basics={basics} roles={roles}')
        return False

    def _team(self, uc):
        return [t for t in (self._h(uc, self.basic_addr + 24 + i * 2)
                            for i in range(6)) if t >= 0]

    def read_state(self, uc):
        """回傳 (銀兩, [(role, level, exp, hp, maxhp), ...]) 或 None。"""
        if uc is None or not self._locate(uc):
            return None
        money = 0
        for i in range(200):
            if self._h(uc, self.basic_addr + 36 + i * 4) == self.MONEY_ITEM:
                money = self._h(uc, self.basic_addr + 38 + i * 4)
                break
        team = []
        for role in self._team(uc):
            o = self.roles_addr + role * self.ROLE_SIZE
            team.append((role, self._h(uc, o + 30), self._h(uc, o + 32),
                         self._h(uc, o + 34), self._h(uc, o + 36)))
        return money, team

    def apply(self, uc):
        if uc is None or not (self._pending_f12 or self.caps_on):
            return None
        if not self._locate(uc):
            if self._pending_f12:
                self.title.show('金手指: 尚未進遊戲, 未寫入')
            self._pending_f12 = False
            return None
        result = {}
        if self._pending_f12:
            self._pending_f12 = False
            slot = empty = None
            for i in range(200):
                iid = self._h(uc, self.basic_addr + 36 + i * 4)
                if iid == self.MONEY_ITEM:
                    slot = i
                    break
                if iid == -1 and empty is None:
                    empty = i
            if slot is None:
                slot = empty
                if slot is not None:
                    self._put_h(uc, self.basic_addr + 36 + slot * 4,
                                self.MONEY_ITEM)
            if slot is not None:
                self._put_h(uc, self.basic_addr + 38 + slot * 4,
                            self.MONEY_MAX)
            for role in self._team(uc):
                self._put_h(uc, self.roles_addr + role * self.ROLE_SIZE + 32,
                            self.EXP_MAX)
            result['f12'] = self.read_state(uc)
            self.log(f'cheat F12 money/exp -> {result["f12"]}')
        if self.caps_on:
            for role in self._team(uc):
                o = self.roles_addr + role * self.ROLE_SIZE
                self._put_h(uc, o + 34, self._h(uc, o + 36))  # HP=MaxHP
                self._put_h(uc, o + 38, 0)                    # Hurt
                self._put_h(uc, o + 40, 0)                    # Poison
            result['caps'] = self.read_state(uc)
        self.last_result = result
        return result


CheatReserve = LegendCheat  # 相容舊名

class Repeat:
    """移動鍵按住連發 (DOS typematic 近似): 延遲後等距重送。"""
    def __init__(self):
        self.held = {}                  # keyname -> 下次重送時刻

    def press(self, name, now):
        if name in REPEAT_KEYS:
            self.held[name] = now + REPEAT_DELAY

    def release(self, name):
        self.held.pop(name, None)

    def due(self, now):
        out = []
        for name, t in list(self.held.items()):
            if now >= t:
                out.append(name)
                self.held[name] = now + REPEAT_RATE
        return out


class PygameFrontend:
    """SDL 視窗前端。poll() 回傳 guest 按鍵名清單與事件旗標;
    present(rgb_bytes_320x200) 依 4:3+咖啡邊+濾鏡呈現。"""

    def __init__(self, log, title, cheat, fullscreen=False):
        import pygame
        self.pg = pygame
        self.log, self.title, self.cheat = log, title, cheat
        pygame.init()
        pygame.joystick.init()
        self._dig_channel = None
        try:
            pygame.mixer.init(frequency=22050, size=-16, channels=2, buffer=1024)
            self._dig_channel = pygame.mixer.Channel(0)
        except Exception as e:
            log(f'DIG audio unavailable: {e}')
        self.fullscreen = fullscreen
        from pygame._sdl2 import video
        self.win = video.Window(title.text(), size=DEFAULT_WIN, resizable=True)
        if fullscreen:
            self.win.set_fullscreen(desktop=True)
        self.filter_idx = FILTERS.index(
            os.environ.get('LEGEND_FILTER', 'off')
            if os.environ.get('LEGEND_FILTER') in FILTERS else 'off')
        self.repeat = Repeat()
        self.quit = False
        self.focus_lost = False
        self.mouse = dict(x=320, y=200, buttons=0)
        self.shift_flags = 0            # INT16 AH=02 格式
        self._overlay_cache = {}
        self._pads = []
        self._open_pads()
        self._last_title = ''
        self._trig_held = {'lt': False, 'rt': False}
        self._renderer = None
        self._texture = None
        self._overlay_tex = {}
        self._make_renderer()

    def play_dig(self, pcm_bytes):
        """Queue rendered DIG stereo PCM (22050 Hz 16-bit) for playback."""
        if not pcm_bytes or self._dig_channel is None:
            return
        try:
            snd = self.pg.mixer.Sound(buffer=pcm_bytes)
            if self._dig_channel.get_busy():
                self._dig_channel.queue(snd)
            else:
                self._dig_channel.play(snd)
        except Exception as e:
            self.log(f'DIG playback failed: {e}')
            self._dig_channel = None

    def _make_renderer(self):
        # SDL Renderer 紋理路徑 (Windows 硬體加速縮放); 失敗退回 surface。
        try:
            from pygame._sdl2 import video
            kind = FILTERS[self.filter_idx]
            os.environ['SDL_RENDER_SCALE_QUALITY'] = '0' if kind == 'off' else '1'
            if self._renderer is None:
                self._renderer = video.Renderer(self.win)
            blank = self.pg.Surface((SRC_W, SRC_H))
            self._texture = video.Texture.from_surface(self._renderer, blank)
            self._overlay_tex = {}
        except Exception as e:
            self.log(f'SDL renderer unavailable, surface fallback: {e}')
            self._renderer = None

    # -- 裝置
    def _open_pads(self):
        pg = self.pg
        self._pads = []
        for i in range(pg.joystick.get_count()):
            try:
                pad = pg.joystick.Joystick(i)
                pad.init()
                self._pads.append(pad)
                self.log(f'gamepad {i}: {pad.get_name()} '
                         f'buttons={pad.get_numbuttons()} axes={pad.get_numaxes()} hats={pad.get_numhats()}')
                self.title.show(f'搖桿已連接: {pad.get_name()}')
            except Exception as e:
                self.log(f'gamepad {i} open failed: {e}')

    def _toggle_fullscreen(self):
        self.fullscreen = not self.fullscreen
        if self.fullscreen:
            self.win.set_fullscreen(desktop=True)
        else:
            self.win.set_windowed()
            self.win.size = DEFAULT_WIN
        self.title.show('全螢幕' if self.fullscreen else '視窗模式')

    def win_size(self):
        return self.win.size

    def cycle_filter(self):
        self.filter_idx = (self.filter_idx + 1) % len(FILTERS)
        name = FILTERS[self.filter_idx]
        self.title.show(f'F11 濾鏡: {FILTER_LABEL[name]}')
        self._make_renderer()           # nearest/linear 需重建紋理
        return name

    # -- 輸入
    def poll(self, now=None):
        """回傳 (guest_key_names, focus_lost_bool)。"""
        pg = self.pg
        now = time.monotonic() if now is None else now
        keys = []
        self.focus_lost = False
        for ev in pg.event.get():
            if ev.type == pg.QUIT:
                self.quit = True
            elif ev.type == pg.WINDOWFOCUSLOST:
                self.focus_lost = True
            elif ev.type == pg.JOYDEVICEADDED:
                self._open_pads()
            elif ev.type == pg.KEYDOWN:
                keys += self._keydown(ev, now)
            elif ev.type == pg.KEYUP:
                name = self._key_name(ev.key)
                if name:
                    self.repeat.release(name)
            elif ev.type == pg.MOUSEMOTION:
                rect = viewport(*self.win.size)
                self.mouse['x'], self.mouse['y'] = mouse_to_guest(ev.pos[0], ev.pos[1], rect)
            elif ev.type in (pg.MOUSEBUTTONDOWN, pg.MOUSEBUTTONUP):
                bit = {1: 1, 3: 2}.get(ev.button, 0)
                if bit:
                    if ev.type == pg.MOUSEBUTTONDOWN:
                        self.mouse['buttons'] |= bit
                    else:
                        self.mouse['buttons'] &= ~bit
            elif ev.type == pg.JOYBUTTONDOWN:
                if ev.button in PAD_BUTTON:
                    name = PAD_BUTTON[ev.button]
                    keys.append(name)
                    self.repeat.press(name, now)
                elif ev.button in PAD_CHEAT_BUTTON:
                    self.cheat.press_trigger(PAD_CHEAT_BUTTON[ev.button])
            elif ev.type == pg.JOYBUTTONUP:
                if ev.button in PAD_BUTTON:
                    self.repeat.release(PAD_BUTTON[ev.button])
            elif ev.type == pg.JOYHATMOTION:
                hx, hy = ev.value
                for name in ('up', 'down', 'left', 'right'):
                    self.repeat.release(name)
                if hy == 1:
                    keys.append('up'); self.repeat.press('up', now)
                elif hy == -1:
                    keys.append('down'); self.repeat.press('down', now)
                if hx == -1:
                    keys.append('left'); self.repeat.press('left', now)
                elif hx == 1:
                    keys.append('right'); self.repeat.press('right', now)
        # 左搖桿斜向 + LT/RT 軸 (Xbox: 軸 4/5, -1..1)
        for pad in self._pads:
            try:
                if pad.get_numaxes() >= 2:
                    sector = stick_sector(pad.get_axis(0), pad.get_axis(1))
                    for name in ('kp7', 'kp9', 'kp1', 'kp3'):
                        if name != sector:
                            self.repeat.release(name)
                    if sector and sector not in self.repeat.held:
                        keys.append(sector)
                        self.repeat.press(sector, now)
                for which, axis in (('lt', 4), ('rt', 5)):
                    if pad.get_numaxes() > axis:
                        down = pad.get_axis(axis) > 0.5
                        if down and not self._trig_held[which]:
                            self.cheat.press_trigger(which)
                        self._trig_held[which] = down
            except Exception:
                pass
        keys += self.repeat.due(now)
        mods = pg.key.get_mods()
        self.shift_flags = ((0x04 if mods & pg.KMOD_CTRL else 0) |
                            (0x08 if mods & pg.KMOD_ALT else 0) |
                            (0x03 if mods & pg.KMOD_SHIFT else 0) |
                            (0x40 if mods & pg.KMOD_CAPS else 0))
        return keys, self.focus_lost

    def _key_name(self, k):
        pg = self.pg
        table = {pg.K_ESCAPE: 'esc', pg.K_RETURN: 'enter', pg.K_SPACE: 'space',
                 pg.K_BACKSPACE: 'backspace', pg.K_TAB: 'tab',
                 pg.K_UP: 'up', pg.K_DOWN: 'down', pg.K_LEFT: 'left',
                 pg.K_RIGHT: 'right', pg.K_PAGEUP: 'pgup', pg.K_PAGEDOWN: 'pgdn',
                 pg.K_HOME: 'home', pg.K_END: 'end',
                 pg.K_KP7: 'kp7', pg.K_KP9: 'kp9', pg.K_KP1: 'kp1',
                 pg.K_KP3: 'kp3', pg.K_KP8: 'kp8', pg.K_KP2: 'kp2',
                 pg.K_KP4: 'kp4', pg.K_KP6: 'kp6', pg.K_KP5: 'kp5',
                 pg.K_KP0: 'kp0', pg.K_KP_ENTER: 'kp_enter'}
        if k in table:
            return table[k]
        if 32 < k < 127:
            ch = chr(k).lower()
            if ch in KEY:
                return ch
        return None

    def _keydown(self, ev, now):
        pg = self.pg
        if ev.key == pg.K_F11:
            self.cycle_filter()
            return []
        if ev.key == pg.K_F12:
            self.cheat.press_f12()
            return []
        if ev.key == pg.K_CAPSLOCK:
            self.cheat.toggle_caps()
            return []                   # 不送 guest, 避免干擾注音
        if ev.key == pg.K_RETURN and (ev.mod & pg.KMOD_ALT):
            self._toggle_fullscreen()
            return []
        if ev.key == pg.K_SPACE and (ev.mod & pg.KMOD_CTRL):
            return ['ctrl_space']       # 注音/英數切換
        name = self._key_name(ev.key)
        if name:
            self.repeat.press(name, now)
            return [name]
        return []

    # -- 呈現
    def _overlay(self, w, h, kind):
        key = (w, h, kind)
        if key in self._overlay_cache:
            return self._overlay_cache[key]
        pg = self.pg
        surf = pg.Surface((w, h), pg.SRCALPHA)
        if kind in ('scanline', 'crt'):
            alpha = int(255 * CRT_SCAN)
            step = max(2, round(h / SRC_H))
            for yy in range(step - 1, h, step):
                pg.draw.line(surf, (0, 0, 0, alpha), (0, yy), (w, yy))
        if kind == 'crt':
            for xx in range(0, w, 3):   # 磷光罩近似: RGB 直條微暗
                pg.draw.line(surf, (0, 0, 0, 36), (xx, 0), (xx, h))
            # 暗角: 同心矩形漸暗 (一次性預算, 快取)
            for i in range(24):
                a = int(90 * (1 - i / 24) ** 2)
                pg.draw.rect(surf, (0, 0, 0, a),
                             (i * w // 96, i * h // 96,
                              w - 2 * i * w // 96, h - 2 * i * h // 96), 2)
        self._overlay_cache[key] = surf
        return surf

    def present(self, rgb):
        """rgb: 320x200x3 bytes。咖啡底 + 中央 4:3 + 濾鏡 + Title。"""
        pg = self.pg
        win = self.win.size
        rect = viewport(*win)
        kind = FILTERS[self.filter_idx]
        if self._renderer is not None:
            img = pg.image.frombuffer(rgb, (SRC_W, SRC_H), 'RGB')
            self._texture.update(img)
            ren = self._renderer
            ren.draw_color = (*COFFEE, 255)
            ren.clear()
            self._texture.draw(dstrect=pg.Rect(*rect))
            if kind in ('scanline', 'crt'):
                key = (rect[2], rect[3], kind)
                if key not in self._overlay_tex:
                    from pygame._sdl2 import video
                    tex = video.Texture.from_surface(
                        ren, self._overlay(rect[2], rect[3], kind))
                    tex.blend_mode = 1   # SDL_BLENDMODE_BLEND
                    self._overlay_tex[key] = tex
                self._overlay_tex[key].draw(dstrect=pg.Rect(*rect))
            ren.present()
            text = self.title.text()
            if text != self._last_title:
                self.win.title = text
                self._last_title = text
            return rect
        screen = self.win.get_surface()
        screen.fill(COFFEE)
        img = pg.image.frombuffer(rgb, (SRC_W, SRC_H), 'RGB')
        if kind == 'off':
            scaled = pg.transform.scale(img, (rect[2], rect[3]))
        else:
            scaled = pg.transform.smoothscale(img, (rect[2], rect[3]))
        screen.blit(scaled, (rect[0], rect[1]))
        if kind in ('scanline', 'crt'):
            screen.blit(self._overlay(rect[2], rect[3], kind),
                        (rect[0], rect[1]))
        text = self.title.text()
        if text != self._last_title:
            self.win.title = text
            self._last_title = text
        self.win.flip()
        return rect

    def read_pixel(self, x, y):
        """自驗用: 讀呈現後像素 (renderer 或 surface 路徑皆可)。"""
        if self._renderer is not None:
            return self._renderer.to_surface().get_at((x, y))[:3]
        return self.win.get_surface().get_at((x, y))[:3]

    def close(self):
        self.pg.quit()
