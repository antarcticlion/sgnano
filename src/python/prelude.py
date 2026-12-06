# sgnano MicroPython の prelude（2026-10-30）。Ruby の Machine / Sound に寄せた薄い層。
# 起動時に __main__ で実行され、M = Machine() と Sound / File を用意する。
import machine, os
import _sheet
import io as _io, errno as _errno

# MicroPython の str には ljust / rjust が無いので、Ruby の String#ljust / #rjust の代わり
def ljust(s, n):
    return s + " " * (n - len(s)) if len(s) < n else s
def rjust(s, n):
    return " " * (n - len(s)) + s if len(s) < n else s

class Machine:
    Music = machine.Music
    Archive = machine.Archive
    MIDI = machine.MIDI
    GPIO = machine.GPIO
    PIO2 = machine.PIO2
    ADC = machine.ADC
    TEXT_FG_TRANSPARENT = machine.TEXT_FG_TRANSPARENT
    TEXT_BG_TRANSPARENT = machine.TEXT_BG_TRANSPARENT
    TEXT_REVERSE = machine.TEXT_REVERSE
    TEXT_BLINK = machine.TEXT_BLINK
    TEXT_UNDER = machine.TEXT_UNDER
    TEXT_STRIKE = machine.TEXT_STRIKE
    TEXT_BOLD = machine.TEXT_BOLD
    TEXT_ROT90 = machine.TEXT_ROT90
    TEXT_ROT180 = machine.TEXT_ROT180
    TEXT_ROT270 = machine.TEXT_ROT270
    TEXT_DW = machine.TEXT_DW
    TEXT_DH = machine.TEXT_DH
    TEXT_CLEAR = machine.TEXT_CLEAR
    # Ruby と同じ名前の別名（2026-11-01、docs/machine_api.md）
    TEXT_UNDERLINE = machine.TEXT_UNDER
    TEXT_OVERLINE = 0x8000
    TEXT_LEFT_LINE = 0x800000
    TEXT_RIGHT_LINE = 0x1000000
    TEXT_DOUBLE_HEIGHT = machine.TEXT_DH
    TEXT_DOUBLE_WIDTH = machine.TEXT_DW
    TEXT_DEFAULT = 0x0F                 # Ruby の RBTERM_DEFAULT_ATTR（明るい白・黒地）
    PAD_X = machine.PAD_X
    PAD_A = machine.PAD_A
    PAD_B = machine.PAD_B
    PAD_Y = machine.PAD_Y
    PAD_LB = machine.PAD_LB
    PAD_RB = machine.PAD_RB
    PAD_LT = machine.PAD_LT
    PAD_RT = machine.PAD_RT
    PAD_BACK = machine.PAD_BACK
    PAD_START = machine.PAD_START
    PAD_LS = machine.PAD_LS
    PAD_RS = machine.PAD_RS
    PAD_UP = machine.PAD_UP
    PAD_DOWN = machine.PAD_DOWN
    PAD_LEFT = machine.PAD_LEFT
    PAD_RIGHT = machine.PAD_RIGHT

    TEXT_BLACK = 0
    TEXT_BLUE = 1
    TEXT_RED = 2
    TEXT_MAGENTA = 3
    TEXT_GREEN = 4
    TEXT_CYAN = 5
    TEXT_YELLOW = 6
    TEXT_WHITE = 7
    TEXT_GRAY = 8
    TEXT_BRIGHT_BLUE = 9
    TEXT_BRIGHT_RED = 10
    TEXT_BRIGHT_MAGENTA = 11
    TEXT_BRIGHT_GREEN = 12
    TEXT_BRIGHT_CYAN = 13
    TEXT_BRIGHT_YELLOW = 14
    TEXT_BRIGHT_WHITE = 15

    KEY_ENTER = 0x0D
    KEY_BS = 0x08
    KEY_TAB = 0x09
    KEY_DEL = 0x7F
    KEY_SPACE = 0x20
    KEY_UP = 0x90
    KEY_DOWN = 0x91
    KEY_LEFT = 0x92
    KEY_RIGHT = 0x93
    KEY_PGUP = 0x94
    KEY_PGDN = 0x95
    KEY_HOME = 0x96
    KEY_END = 0x97
    KEY_INS = 0x98
    KEY_F1 = 0x81
    KEY_F2 = 0x82
    KEY_F3 = 0x83
    KEY_F4 = 0x84
    KEY_F5 = 0x85
    KEY_F6 = 0x86
    KEY_F7 = 0x87
    KEY_F8 = 0x88
    KEY_F9 = 0x89
    KEY_F10 = 0x8A
    KEY_F11 = 0x8B
    KEY_F12 = 0x8C
    KEY_SHIFT = 0x100
    KEY_CTRL = 0x101
    KEY_ALT = 0x102

    @property
    def mode(self): return machine.mode()
    @mode.setter
    def mode(self, m): machine.set_mode(m)
    @property
    def fb_visible(self): return machine.fb_visible()
    @fb_visible.setter
    def fb_visible(self, b): machine.set_fb_visible(b)
    @property
    def text_visible(self): return machine.text_visible()
    @text_visible.setter
    def text_visible(self, b): machine.set_text_visible(b)
    @property
    def lowres_small(self): return machine.lowres_small()
    @lowres_small.setter
    def lowres_small(self, b): machine.set_lowres_small(b)
    @property
    def lowres_planes(self): return machine.lowres_planes()
    @lowres_planes.setter
    def lowres_planes(self, n): machine.set_lowres_planes(n)
    @property
    def fb(self): return _fb
    @property
    def bitmap(self): return _bm
    @property
    def lowres(self): return _lr
    set_mode = machine.set_mode
    ms = machine.ticks_ms
    clock_set = machine.clock_set
    pages = machine.pages
    @property
    def display_page(self): return machine.display_page()
    @display_page.setter
    def display_page(self, p): machine.display_page(p)
    @property
    def write_page(self): return machine.write_page()
    @write_page.setter
    def write_page(self, p): machine.write_page(p)
    @staticmethod
    def key_name(k):
        if k == 0x0D: return "Enter"
        if k == 0x08: return "BS"
        if k == 0x09: return "Tab"
        if k == 0x1B: return "ESC"
        if k == 0x7F: return "Del"
        if k == 0x20: return "Space"
        if 0x01 <= k <= 0x1A: return "Ctrl-" + chr(0x40 + k)
        if 0x20 < k < 0x7F: return chr(k)
        if 0x81 <= k <= 0x8C: return "F%d" % (k - 0x80)
        if 0xA1 <= k <= 0xAC: return "Shift+F%d" % (k - 0xA0)
        if 0x90 <= k <= 0x99: return ("Up", "Down", "Left", "Right", "PgUp", "PgDn", "Home", "End", "Ins", "IME")[k - 0x90]
        if k == 0x100: return "Shift"
        if k == 0x101: return "Ctrl"
        if k == 0x102: return "Alt"
        return "0x%02x" % k
    @staticmethod
    def text_color(fg, bg=None):
        a = (machine.text_attr() & ~(0xF | 0x200)) | (fg & 15)
        if bg is not None:
            a = (a & ~(0xF0 | 0x400)) | ((bg & 15) << 4)
        machine.set_text_attr(a)
    @staticmethod
    def key():
        k = machine.key()
        return None if k < 0 else k
    wait_key = machine.key_wait
    key_down = machine.key_down
    clear_keys = machine.clear_keys
    keyboard = machine.keyboard
    locate = machine.locate
    cursor = machine.cursor
    @staticmethod
    def vsync(n=1):
        machine.vsync(n)
        _pad_snap()
    rgb = machine.rgb
    tattr = machine.tattr
    @staticmethod
    def fb_palette(i, r=None, g=None, b=None):
        return list(machine.fb_palette(i)) if r is None else machine.fb_palette(i, r, g, b)
    @staticmethod
    def text_clear(a=None): machine.text_clear(machine.TEXT_CLEAR if a is None else a)
    @staticmethod
    def text_put(x, y, s, a=None): return machine.text_put(x, y, s, machine.text_attr() if a is None else a)
    text_attr = machine.text_attr
    set_text_attr = machine.set_text_attr
    text_rows = machine.text_rows
    text_cols = machine.text_cols
    text_get = machine.text_get
    text_attr_at = machine.text_attr_at
    video_info = machine.video_info
    core_stat = machine.core_stat
    core_id = machine.core_id
    tasks = machine.tasks
    sys_info = machine.sys_info
    mouse = machine.mouse
    tablet = machine.tablet
    pad = machine.pad
    storage = machine.storage
    @staticmethod
    def pad_update(): _pad_snap()
    @staticmethod
    def pad_button(i, n): return bool(_pad_cur[i] & (1 << (n - 1)))
    @staticmethod
    def pad_pressed(i, n):
        m = 1 << (n - 1)
        return bool((_pad_cur[i] & m) and not (_pad_prev[i] & m))
    @staticmethod
    def pad_released(i, n):
        m = 1 << (n - 1)
        return bool((not (_pad_cur[i] & m)) and (_pad_prev[i] & m))
    @staticmethod
    def pad_dir(i):
        d = _pad_cur[i] >> 28
        return (1 if (d & 8) else -1 if (d & 4) else 0,
                1 if (d & 2) else -1 if (d & 1) else 0)
    @staticmethod
    def pad_axis(i, a, dead=0.15):
        if a < 0 or a > 5: raise ValueError("axis is 0..5")
        return _axis(i, a, dead)
    @staticmethod
    def pad_stick(i, side="left", dead=0.15):
        ax, ay = (0, 1)
        if side == "right":
            p = machine.pad(i)
            zrz = bool(p) and ((p["axes_mask"] & 4) and (p["axes_mask"] & 32))
            ax, ay = (2, 5) if zrz else (3, 4)
        elif side != "left":
            raise ValueError("side must be 'left' or 'right'")
        return (_axis(i, ax, dead), _axis(i, ay, dead))

# パッドの写し（vsync のたびに更新。押した瞬間・離した瞬間は前の写しとの差）
_pad_cur = [0, 0, 0, 0]
_pad_prev = [0, 0, 0, 0]
_hat_dir = (1, 9, 8, 10, 2, 6, 4, 5)
def _pad_bits(i):
    return machine.pad_bits(i)
def _pad_snap():
    for i in range(4):
        _pad_prev[i] = _pad_cur[i]
        _pad_cur[i] = _pad_bits(i)
def _axis(i, a, dead):
    p = machine.pad(i)
    if not p or not (p["axes_mask"] & (1 << a)):
        return 0.0
    x = p["axes"][a] / 127.0
    if x > 1.0: x = 1.0
    if x < -1.0: x = -1.0
    m = -x if x < 0 else x
    if m <= dead: return 0.0
    r = (m - dead) / (1.0 - dead)
    return -r if x < 0 else r


# 2026-10-31: C の関数をそのまま呼ぶだけのメソッドは、包まずに組み込みの関数を置く（利用者のクラスの組み込みの関数は
# staticmethod と同じに振る舞い、self を付けない）。包むと Python の関数の呼び出しが 1 段増え、fb.pset が 4 倍遅かった
# ---- FB のプリミティブ描画（2026-11-13、SPEC_gfx.md）。FrameBuffer・Bitmap・Image が同じメソッドを持つ（名前は Ruby と同じ）。
# 中身は machine._gfx(描く先, 番号, ...)（番号は src/python/modmachine_gfx.c の G_*）。描く・状態のメソッドは self を返す（つなげて書ける）
_g = machine._gfx
class _Gfx:
    _t = 0
    def reset_drawing(self): _g(self._t, 0); return self
    def rgb(self, r, g, b): return _g(self._t, 1, r, g, b)
    def pen(self, c, w=1, s=0): _g(self._t, 2, c, w, s); return self
    def pen_ext(self, cap, join): _g(self._t, 3, cap, join); return self
    def brush(self, c, s=0): _g(self._t, 4, c, s); return self
    def bk(self, mode, c=0): _g(self._t, 5, mode, c); return self
    def rop2(self, r): _g(self._t, 6, r); return self
    def fill_rule(self, r): _g(self._t, 7, r); return self
    def aa(self, on): _g(self._t, 8, on); return self
    def clip(self, l=0, t=0, r=0, b=0): _g(self._t, 9, l, t, r, b); return self
    def matrix(self, a, b, c, d, e, f): _g(self._t, 10, a, b, c, d, e, f); return self
    def concat(self, a, b, c, d, e, f): _g(self._t, 11, a, b, c, d, e, f); return self
    def reset_matrix(self): _g(self._t, 12); return self
    def get_matrix(self): return _g(self._t, 13)
    def move_to(self, x, y): _g(self._t, 20, x, y); return self
    def line_to(self, x, y): _g(self._t, 21, x, y); return self
    def polyline(self, p): _g(self._t, 22, p); return self
    def polyline_to(self, p): _g(self._t, 23, p); return self
    def poly_bezier(self, p): _g(self._t, 24, p); return self
    def poly_bezier_to(self, p): _g(self._t, 25, p); return self
    def arc(self, l, t, r, b, xs, ys, xe, ye): _g(self._t, 26, l, t, r, b, xs, ys, xe, ye); return self
    def arc_to(self, l, t, r, b, xs, ys, xe, ye): _g(self._t, 27, l, t, r, b, xs, ys, xe, ye); return self
    def angle_arc(self, x, y, r, start, sweep): _g(self._t, 28, x, y, r, start, sweep); return self
    def rectangle(self, l, t, r, b): _g(self._t, 30, l, t, r, b); return self
    def round_rect(self, l, t, r, b, ew, eh): _g(self._t, 31, l, t, r, b, ew, eh); return self
    def ellipse(self, l, t, r, b): _g(self._t, 32, l, t, r, b); return self
    def polygon(self, p): _g(self._t, 33, p); return self
    def poly_polygon(self, rings): _g(self._t, 34, rings); return self
    def pie(self, l, t, r, b, xs, ys, xe, ye): _g(self._t, 35, l, t, r, b, xs, ys, xe, ye); return self
    def chord(self, l, t, r, b, xs, ys, xe, ye): _g(self._t, 36, l, t, r, b, xs, ys, xe, ye); return self
    def begin_path(self): _g(self._t, 40); return self
    def end_path(self): _g(self._t, 41); return self
    def path_move_to(self, x, y): _g(self._t, 42, x, y); return self
    def path_line_to(self, x, y): _g(self._t, 43, x, y); return self
    def path_quad_to(self, cx, cy, x, y): _g(self._t, 44, cx, cy, x, y); return self
    def path_cubic_to(self, c1x, c1y, c2x, c2y, x, y): _g(self._t, 45, c1x, c1y, c2x, c2y, x, y); return self
    def path_arc(self, cx, cy, r, a0, a1): _g(self._t, 46, cx, cy, r, a0, a1); return self
    def close_path(self): _g(self._t, 47); return self
    def fill_path(self): _g(self._t, 48); return self
    def stroke_path(self): _g(self._t, 49); return self
    def fill_stroke_path(self): _g(self._t, 50); return self
    def bitblt(self, dx, dy, w, h, src, sx=0, sy=0, rop=0, key=None):
        _g(self._t, 60, dx, dy, w, h, src._t, sx, sy, rop, key); return self
    def stretch_blt(self, dx, dy, dw, dh, src, sx, sy, sw, sh, rop=0, key=None):
        _g(self._t, 61, dx, dy, dw, dh, src._t, sx, sy, sw, sh, rop, key); return self
    def draw_dib(self, dx, dy, dw, dh, bits, fmt, w, h, palette=None, rop=0):
        _g(self._t, 62, dx, dy, dw, dh, bits, fmt, w, h, palette, rop); return self
    def font(self, face=0, height=16, weight=400, flags=0, escapement=0): _g(self._t, 70, face, height, weight, flags, escapement); return self
    def font_file(self, path, height=16, weight=400, flags=0, escapement=0): _g(self._t, 76, path, height, weight, flags, escapement); return self
    def text_color(self, c, align=0, extra=0): _g(self._t, 71, c, align, extra); return self
    def text_alpha(self, body=255, aa=255): _g(self._t, 87, body, aa); return self
    def text_outline(self, c, w=1): _g(self._t, 88, c, w); return self
    def text_shadow(self, c, dx, dy, strength=255): _g(self._t, 89, c, dx, dy, strength); return self
    def text_texture(self, img, scale=100, angle=0): _g(self._t, 90, 0 if img is None else img._t, scale, angle); return self
    def text_rotate(self, a): _g(self._t, 91, a); return self
    def text_out(self, x, y, s): _g(self._t, 72, x, y, s); return self
    def ext_text_out(self, x, y, opt, rect, s, dx=None): _g(self._t, 73, x, y, opt, rect, s, dx); return self
    def draw_text(self, s, l, t, r, b, flags=0): return _g(self._t, 74, s, l, t, r, b, flags)
    def text_extent(self, s): return _g(self._t, 75, s)
    def save(self, path, quality=0, kind=-1): _g(self._t, 92, path, quality, kind); return self

class Image(_Gfx):
    def __init__(self, w=0, h=0, fmt=0, _id=None):
        self._t = _id if _id is not None else _g(0, 80, w, h, fmt)
    @staticmethod
    def load(path, fmt=0): return Image(_id=_g(0, 81, path, fmt))
    @staticmethod
    def create(w, h, fmt=0): return Image(w, h, fmt)
    def free(self): _g(self._t, 82)
    @property
    def width(self): return _g(self._t, 83)[0]
    @property
    def height(self): return _g(self._t, 83)[1]
    @property
    def format(self): return _g(self._t, 83)[2]
    def pset(self, x, y, c): _g(self._t, 84, x, y, c); return self
    def pget(self, x, y): return _g(self._t, 85, x, y)
    def clear(self, c=0): _g(self._t, 86, c); return self
    @staticmethod
    def exif(path): return _g(0, 93, path)
    def _xf(self, op, a=0, b=0, c=0, d=0): return Image(_id=_g(self._t, 94, op, a, b, c, d))
    def rotate(self, deg):
        deg %= 360
        if deg not in (90, 180, 270): raise ValueError("rotate takes 90, 180 or 270")
        return self._xf({90: 0, 180: 1, 270: 2}[deg])
    def flip_h(self): return self._xf(3)
    def flip_v(self): return self._xf(4)
    def crop(self, x, y, w, h): return self._xf(5, x, y, w, h)
    def resize(self, w, h): return self._xf(6, w, h)
    def orient(self, o): return self._xf(7, o)

for _k, _v in (("FMT_RGB555", 0), ("FMT_CLUT8", 1), ("FMT_CLUT4", 2), ("LOAD_NO_ORIENT", 0x100),
               ("SAVE_PNG", 0), ("SAVE_JPEG", 1), ("SAVE_GIF", 2), ("SAVE_TIFF", 3), ("SAVE_WEBP", 4), ("SAVE_BMP", 5),
               ("PS_SOLID", 0), ("PS_DASH", 1), ("PS_DOT", 2), ("PS_DASHDOT", 3), ("PS_DASHDOTDOT", 4), ("PS_NULL", 5),
               ("CAP_ROUND", 0), ("CAP_SQUARE", 1), ("CAP_FLAT", 2), ("JOIN_ROUND", 0), ("JOIN_BEVEL", 1), ("JOIN_MITER", 2),
               ("BS_SOLID", 0), ("BS_NULL", 1), ("BS_HORIZONTAL", 2), ("BS_VERTICAL", 3), ("BS_FDIAGONAL", 4), ("BS_BDIAGONAL", 5),
               ("BS_CROSS", 6), ("BS_DIAGCROSS", 7), ("BK_TRANSPARENT", 0), ("BK_OPAQUE", 1),
               ("R2_COPYPEN", 0), ("R2_XORPEN", 1), ("R2_MERGEPEN", 2), ("R2_MASKPEN", 3), ("R2_NOT", 4), ("R2_NOTCOPYPEN", 5),
               ("FILL_NONZERO", 0), ("FILL_EVENODD", 1),
               ("SRCCOPY", 0), ("SRCPAINT", 1), ("SRCAND", 2), ("SRCINVERT", 3), ("NOTSRCCOPY", 4), ("DSTINVERT", 5), ("BLACKNESS", 6), ("WHITENESS", 7),
               ("DIB_RGB888", 0), ("DIB_RGBA8888", 1), ("DIB_RGB565", 2), ("DIB_RGB555", 3), ("DIB_GRAY8", 4), ("DIB_INDEX8", 5),
               ("DIB_INDEX4", 6), ("DIB_INDEX1", 7), ("DIB_NATIVE", 8),
               ("FONT_ROM", 0), ("FONT_8X8", 1), ("FW_NORMAL", 400), ("FW_BOLD", 700), ("FF_ITALIC", 1), ("FF_UNDERLINE", 2), ("FF_STRIKEOUT", 4),
               ("TA_LEFT", 0), ("TA_CENTER", 1), ("TA_RIGHT", 2), ("TA_TOP", 0), ("TA_BASELINE", 4), ("TA_BOTTOM", 8),
               ("ETO_OPAQUE", 2), ("ETO_CLIPPED", 4),
               ("DT_LEFT", 0), ("DT_CENTER", 1), ("DT_RIGHT", 2), ("DT_TOP", 0), ("DT_VCENTER", 4), ("DT_BOTTOM", 8),
               ("DT_WORDBREAK", 0x10), ("DT_SINGLELINE", 0x20), ("DT_NOCLIP", 0x100), ("DT_CALCRECT", 0x400)):
    setattr(Machine, _k, _v)


class FrameBuffer(_Gfx):
    _t = 0
    @property
    def width(self): return machine.fb_width()
    @property
    def height(self): return machine.fb_height()
    @property
    def bits_per_pixel(self): return machine.fb_bits()
    @property
    def bytes_per_pixel(self): return machine.fb_bytes()
    clear = machine.fb_clear
    pset = machine.fb_pset
    pget = machine.fb_pget
    line = machine.fb_line
    rect = machine.fb_rect
    fill_rect = machine.fb_fill_rect
    triangle = machine.fb_triangle
    fill_triangle = machine.fb_fill_triangle
    blit = machine.fb_blit
    get_block = machine.fb_get_block
    put_block = machine.fb_put_block

class Bitmap(_Gfx):
    _t = 1
    @property
    def ready(self): return machine.bm_ready()
    @property
    def width(self): return machine.bm_width()
    @property
    def height(self): return machine.bm_height()
    clear = machine.bm_clear
    pset = machine.bm_pset
    pget = machine.bm_pget
    line = machine.bm_line
    rect = machine.bm_rect
    fill_rect = machine.bm_fill_rect
    def palette(self, i, r=None, g=None, b=None):
        return list(machine.bm_palette(i)) if r is None else machine.bm_palette(i, r, g, b)
    write = machine.bm_write
    read = machine.bm_read

Machine.Image = Image
_fb = FrameBuffer()
_bm = Bitmap()

def _sound_data(x):
    return os.read_file(x) if isinstance(x, str) else x


class LowRes:
    TRANSPARENT = 128
    M7_WRAP = 0
    M7_TRANSPARENT = 1
    @property
    def ready(self): return machine.lr_ready()
    @property
    def width(self): return machine.lr_width()
    @property
    def height(self): return machine.lr_height()
    @property
    def tiles(self): return machine.lr_tiles()
    @property
    def palettes(self): return machine.lr_palettes()
    @property
    def planes(self): return machine.lr_planes()
    def palette(self, pal, color, r, g, b): machine.lr_palette(pal, color, r, g, b)
    def pattern(self, tile, data): return machine.lr_pattern(tile, data)
    def map(self, plane, tx, ty, tile, pal=0, hflip=False, vflip=False):
        machine.lr_map(plane, tx, ty, tile, pal, hflip, vflip)
    def map_get(self, plane, tx, ty): return machine.lr_map_get(plane, tx, ty)
    def fill_map(self, plane, tile, pal=0): machine.lr_fill_map(plane, tile, pal)
    def scroll(self, plane, x, y): machine.lr_scroll(plane, x, y)
    def bg_visible(self, plane, on): return machine.lr_bg_visible(plane, on)
    @property
    def obj_visible(self): return _lr_obj_visible
    @obj_visible.setter
    def obj_visible(self, on):
        global _lr_obj_visible
        _lr_obj_visible = machine.lr_obj_visible(on)
    def obj(self, i, x, y, tile, w, h, pal=0, pri=0, hflip=False, vflip=False, rot=0, scale=0):
        machine.lr_obj(i, x, y, tile, w, h, pal, pri, hflip, vflip, rot, scale)
    def obj_move(self, i, x, y): machine.lr_obj_move(i, x, y)
    def obj_hide(self, i): machine.lr_obj_hide(i)
    def obj_get(self, i): return machine.lr_obj_get(i)
    def clear(self): machine.lr_clear()
    def raster_clear(self): machine.lr_raster_clear()
    def backdrop(self, y, r, g, b): machine.lr_backdrop(y, r, g, b)
    def raster(self, plane, y, clut, sx, sy): machine.lr_raster(plane, y, clut, sx, sy)
    def raster_wave(self, plane, table, phase): machine.lr_raster_wave(plane, table, phase)
    # M7（画面モード 8・9、2026-11-29）。24.8 固定小数点（1.0 = 256）
    @property
    def m7_active(self): return machine.lr_m7_active()
    def m7_affine(self, a, b, c, d, tx, ty): machine.lr_m7_affine(a, b, c, d, tx, ty)
    def m7_set(self, a, b, c, d, cx, cy, shx, svy): machine.lr_m7_set(a, b, c, d, cx, cy, shx, svy)
    def m7_line(self, l, u0, v0, du, dv): machine.lr_m7_line(l, u0, v0, du, dv)
    def m7_clear(self): machine.lr_m7_clear()
    def m7_begin(self): machine.lr_m7_begin()
    def m7_commit(self): machine.lr_m7_commit()
    @property
    def m7_over(self): return machine.lr_m7_over()
    @m7_over.setter
    def m7_over(self, mode): machine.lr_m7_set_over(mode)
    @property
    def m7_plane(self): return machine.lr_m7_plane()
    @m7_plane.setter
    def m7_plane(self, plane): machine.lr_m7_set_plane(plane)

_lr = LowRes()
_lr_obj_visible = False

class _Sound:
    SINE = machine.SND_WAVE_SINE
    TRIANGLE = machine.SND_WAVE_TRIANGLE
    SAW = machine.SND_WAVE_SAW
    SQUARE = machine.SND_WAVE_SQUARE
    PULSE25 = machine.SND_WAVE_PULSE25
    ORGAN = machine.SND_WAVE_ORGAN
    NOISE = machine.SND_WAVE_NOISE
    WT = machine.SND_MODE_WT
    PCM = machine.SND_MODE_PCM
    STREAM = machine.SND_MODE_STREAM
    NOISE_MODE = machine.SND_MODE_NOISE

    @property
    def channels(self): return machine.snd_channels()
    def note_on(self, ch, note, vel=100): machine.snd_note_on(ch, note, vel)
    def note_off(self, ch): machine.snd_note_off(ch)
    def volume(self, ch, v): machine.snd_volume(ch, v)
    def expression(self, ch, v): machine.snd_expression(ch, v)
    def pan(self, ch, v): machine.snd_pan(ch, v)
    def adsr(self, ch, a, d, s, r): machine.snd_adsr(ch, a, d, s, r)
    def wave(self, ch, w): machine.snd_wave(ch, w)
    def program(self, ch, gm): machine.snd_program(ch, gm)
    def bend(self, ch, b, rng=2): machine.snd_bend(ch, b, rng)
    def freq(self, ch, hz): machine.snd_freq(ch, hz)
    def all_off(self): machine.snd_all_off()
    def master(self, v): machine.snd_master(v)
    def mode(self, ch): return machine.snd_mode(ch)
    def set_mode(self, ch, m): machine.snd_set_mode(ch, m)
    def level(self, ch): return machine.snd_level(ch)
    def phase(self, ch): return machine.snd_phase(ch)
    def pcm(self, ch, data): machine.snd_pcm(ch, data)
    def play(self, data_or_path, loop=False):
        machine.snd_play(_sound_data(data_or_path), loop)
        return True
    def stop(self): machine.snd_stop()
    def pause(self): return machine.snd_pause(True)
    def resume(self): return machine.snd_resume()
    def playing(self): return machine.snd_playing()
    def paused(self): return machine.snd_paused()
    def position(self): return machine.snd_position()
    def length(self): return machine.snd_length()
    def tempo(self, pct): machine.snd_tempo(pct)
    def sfx(self, data, ch): return machine.snd_sfx(ch, _sound_data(data))
    def sfx_stop(self, ch): machine.snd_sfx_stop(ch)
    def sfx_playing(self, ch): return machine.snd_sfx_playing(ch)
    def reserve(self, ch, on): machine.snd_reserve(ch, on)

Sound = _Sound()

# 表計算（SGCALC）のマクロのシート（2026-11-15、SGX ABI 5.10）。セルは "A1" か (row, col)（0 始まり）。
# Sheet["A1"] / Sheet["A1"] = v も使えるよう、型ではなくインスタンス（Music などと同じ）
class _Sheet:
    def cell(self, *a):
        return _sheet.get(*a)
    def set(self, *a):
        _sheet.set(*a)
    def set_formula(self, *a):
        _sheet.set_formula(*a)
    def formula(self, *a):
        return _sheet.formula(*a)
    def clear(self, *a):
        _sheet.clear(*a)
    def bounds(self):
        return _sheet.bounds()
    def cells(self):
        return _sheet.cells()
    def recalc(self):
        _sheet.recalc()
    def ref(self, row, col):
        return _sheet.ref(row, col)
    def active(self):
        return _sheet.active()
    @property
    def name(self):
        return _sheet.name()
    def __getitem__(self, k):
        return _sheet.get(*k) if isinstance(k, tuple) else _sheet.get(k)
    def __setitem__(self, k, v):
        if isinstance(k, tuple):
            _sheet.set(k[0], k[1], v)
        else:
            _sheet.set(k, v)
Sheet = _Sheet()

class File:
    @staticmethod
    def exist(path):
        try:
            os.stat(path)
            return True
        except OSError:
            return False

class Dir:
    @staticmethod
    def pwd(): return os.getcwd()

# open()（2026-11-01）: ファイルを丸ごと読んで StringIO / BytesIO に持ち、書いたものは閉じるとき（with を抜けるとき）に書き戻す。
# 読み書きの下回りは os.read_file / os.write_file（Ruby の File と同じく中身はメモリに持つ）。モードは r w a x と b・+
# io.IOBase の子にして、json.dump / json.load などの C の側のストリームとしても使えるように（readinto・write が呼ばれる）
class _SgFile(_io.IOBase):
    def __init__(self, path, mode="r", encoding=None):
        for c in mode:
            if c not in "rwaxbt+":
                raise ValueError("invalid mode: " + mode)
        self.name = path
        self.mode = mode
        self._bin = "b" in mode
        self._w = ("w" in mode) or ("a" in mode) or ("x" in mode) or ("+" in mode)
        self._r = ("r" in mode) or ("+" in mode)
        exists = File.exist(path)
        if "x" in mode and exists:
            raise OSError(_errno.EEXIST)
        if "r" in mode and not exists:
            raise OSError(_errno.ENOENT)
        data = os.read_file(path) if (exists and ("r" in mode or "a" in mode)) else b""
        self._buf = _io.BytesIO(data) if self._bin else _io.StringIO(data.decode())
        if "a" in mode:
            self._buf.seek(0, 2)
        self._dirty = ("w" in mode) or ("x" in mode)
        self.closed = False
    def _chk(self, w):
        if self.closed:
            raise ValueError("I/O operation on closed file")
        if (w and not self._w) or (not w and not self._r):
            raise OSError(_errno.EBADF)
    def read(self, n=-1):
        self._chk(False)
        return self._buf.read() if n is None or n < 0 else self._buf.read(n)
    def readline(self):
        self._chk(False)
        return self._buf.readline()
    def readinto(self, b):
        self._chk(False)
        return self._buf.readinto(b)
    def readlines(self):
        return [l for l in self]
    def write(self, s):
        self._chk(True)
        if "a" in self.mode:
            self._buf.seek(0, 2)
        self._dirty = True
        return self._buf.write(s)
    def writelines(self, ls):
        for l in ls:
            self.write(l)
    def seek(self, pos, whence=0):
        return self._buf.seek(pos, whence)
    def tell(self):
        return self._buf.tell()
    def flush(self):
        if self._dirty and not self.closed:
            os.write_file(self.name, self._buf.getvalue())
            self._dirty = False
    def close(self):
        if not self.closed:
            self.flush()
            self.closed = True
    def __enter__(self):
        return self
    def __exit__(self, *a):
        self.close()
    def __iter__(self):
        return self
    def __next__(self):
        l = self.readline()
        if not l:
            raise StopIteration
        return l
def _sg_open(path, mode="r", encoding=None):
    return _SgFile(path, mode, encoding)
open = _sg_open

M = Machine()

# 標準入力（2026-11-03）。シェルのパイプ・リダイレクト・端末から 1 行読む。
# MicroPython の組み込み input はこのポートでは無いので、Machine.wait_key で組み立てる。
# 【2026-11-16】IME を通す（machine.key_wait_line。確定した字は UTF-8 のバイトで続けて届くので、バイトで貯めて最後に直す）
def input(prompt=""):
    if prompt:
        print(prompt, end="")
    b = bytearray()
    echo = machine.key_echo()               # 画面のキーなら打った字を返す（パイプ・リダイレクトからは返さない。2026-11-16）
    pend = bytearray()                      # 返しかけの UTF-8 の字
    while True:
        c = machine.key_wait_line()
        if c == 0x04:                       # Ctrl-D / パイプの終わり
            if not b:
                raise EOFError
            break
        if c == 0x0A or c == 0x0D:          # 改行
            if echo:
                print()
            break
        if c == 0x08 or c == 0x7F:          # 端末の Backspace（パイプでは出ない）: UTF-8 の 1 字を消す
            n = len(b)
            while n and (b[n - 1] & 0xC0) == 0x80:
                n -= 1
            if n and echo:
                w = 2 if b[n - 1] >= 0xE1 else 1    # 全角（かな・漢字など）は 2 桁
                print("\b" * w + " " * w + "\b" * w, end="")
            b = b[:n - 1] if n else bytearray()
            continue
        if 0 <= c < 256:
            b.append(c)
            if echo:
                if c < 0x80:
                    if c >= 0x20:
                        print(chr(c), end="")
                else:
                    pend.append(c)
                    lead = pend[0]
                    need = 2 if lead < 0xE0 else 3 if lead < 0xF0 else 4
                    if len(pend) >= need:
                        try:
                            print(bytes(pend).decode(), end="")
                        except Exception:
                            pass
                        pend = bytearray()
    try:
        return b.decode()
    except Exception:
        return "".join(chr(x) for x in b)
