"""
MicroPython 测试脚本 - NV3007 TFT LCD (2.79")
==============================================
控制器:   NV3007 / NV3006A1N IVO2.6
原生尺寸: 142col x 428row, offset=12
MCU:      ESP32-S3, 硬件SPI

引脚: SCK=12, SDA=13, RST=48, DC=47, CS=45, BL=8
==============================================
"""

from machine import Pin, SPI
import time

# ============================================================
# 配置
# ============================================================
PIN_SCK = 12
PIN_SDA = 13
PIN_RST = 48
PIN_DC  = 47
PIN_CS  = 45
PIN_BL  = 8

# 原生面板参数
_TFT_COL = 142
_TFT_ROW = 428
_TFT_OFF = 12

# 当前有效尺寸 (旋转后会变)
TFT_WIDTH  = _TFT_COL
TFT_HEIGHT = _TFT_ROW

# SPI 频率 (MHz)
SPI_MHZ = 40

# ============================================================
# 颜色 (RGB565)
# ============================================================
RED     = 0xF800;  GREEN   = 0x07E0;  BLUE    = 0x001F
WHITE   = 0xFFFF;  BLACK   = 0x0000;  YELLOW  = 0xFFE0
CYAN    = 0x07FF;  MAGENTA = 0xF81F
ORANGE  = 0xFD20;  GRAY    = 0x8410

# ============================================================
# GPIO & SPI
# ============================================================
rst = Pin(PIN_RST, Pin.OUT, value=1)
dc  = Pin(PIN_DC,  Pin.OUT, value=1)
cs  = Pin(PIN_CS,  Pin.OUT, value=1)
bl  = Pin(PIN_BL,  Pin.OUT, value=0)

spi = SPI(2, baudrate=SPI_MHZ * 1000000,
          polarity=0, phase=0,
          sck=Pin(PIN_SCK), mosi=Pin(PIN_SDA), miso=None)

# 预分配缓冲区
FILL_BUF_SIZE = 2048
_fill_buf = bytearray(FILL_BUF_SIZE)
_char_buf = bytearray(2048)

# 当前旋转
_rotation = 0

print("SPI2 HW, %dMHz, CPOL=0/CPHA=0" % SPI_MHZ)

# ============================================================
# 底层 SPI
# ============================================================

def cmd(c):
    cs.off(); dc.off(); spi.write(bytes([c])); cs.on()

def data(d):
    cs.off(); dc.on(); spi.write(bytes([d])); cs.on()

def data_m(*args):
    cs.off(); dc.on(); spi.write(bytes(args)); cs.on()

def _wr(buf):
    cs.off(); dc.on(); spi.write(buf); cs.on()


# ============================================================
# 显示旋转 — 每次重初始化, MADCTL 在 init 中设定
# ============================================================
_MADCTL_TABLE = [0x08, 0x68, 0xC8, 0xA8]  # 竖屏/横屏/倒竖/倒横

def set_rotation(n):
    """
    设置旋转方向, 触发完整重初始化.
    每次都在 Sleep Out 之前写入 MADCTL, 确保寄存器生效.
    """
    global _rotation, TFT_WIDTH, TFT_HEIGHT
    n = n & 3
    _rotation = n
    tft_init(_MADCTL_TABLE[n])   # 重初始化, 带新的 MADCTL
    if n & 1:
        TFT_WIDTH, TFT_HEIGHT = _TFT_ROW, _TFT_COL
    else:
        TFT_WIDTH, TFT_HEIGHT = _TFT_COL, _TFT_ROW
    labels = ['竖屏','横屏','倒竖','倒横']
    print("旋转: %d (%s) MADCTL=0x%02X %dx%d" %
          (n, labels[n], _MADCTL_TABLE[n], TFT_WIDTH, TFT_HEIGHT))


def get_rotation():
    return _rotation


# ============================================================
# set_window — MADCTL 处理坐标映射, 只需加列偏移
# ============================================================

def set_window(x, y, x_end, y_end):
    x += _TFT_OFF
    x_end += _TFT_OFF
    cmd(0x2A)
    data_m((x >> 8) & 0xFF, x & 0xFF,
           (x_end >> 8) & 0xFF, x_end & 0xFF)
    cmd(0x2B)
    data_m((y >> 8) & 0xFF, y & 0xFF,
           (y_end >> 8) & 0xFF, y_end & 0xFF)
    cmd(0x2C)


# ============================================================
# TFT 初始化
# ============================================================

def tft_init(madctl=0x08):
    """
    NV3007 初始化.
    madctl: MADCTL 寄存器值 (0x08竖/0x68横/0xC8倒竖/0xA8倒横)
    必须在 Sleep Out (0x11) 之前设定.
    """
    rst.off(); time.sleep_ms(100)
    rst.on();  time.sleep_ms(120)

    cmd(0xFF); data(0xA5)
    cmd(0x9A); data(0x08)
    cmd(0x9B); data(0x08)
    cmd(0x9C); data(0xB0)
    cmd(0x9D); data(0x16)
    cmd(0x9E); data(0xC4)
    cmd(0x8F); data_m(0x55, 0x04)
    cmd(0x84); data(0x90)
    cmd(0x83); data(0x7B)
    cmd(0x85); data(0x33)
    cmd(0x60); data(0x00)
    cmd(0x70); data(0x00)
    cmd(0x61); data(0x02)
    cmd(0x71); data(0x02)
    cmd(0x62); data(0x04)
    cmd(0x72); data(0x04)
    cmd(0x6C); data(0x29)
    cmd(0x7C); data(0x29)
    cmd(0x6D); data(0x31)
    cmd(0x7D); data(0x31)
    cmd(0x6E); data(0x0F)
    cmd(0x7E); data(0x0F)
    cmd(0x66); data(0x21)
    cmd(0x76); data(0x21)
    cmd(0x68); data(0x3A)
    cmd(0x78); data(0x3A)
    cmd(0x63); data(0x07)
    cmd(0x73); data(0x07)
    cmd(0x64); data(0x05)
    cmd(0x74); data(0x05)
    cmd(0x65); data(0x02)
    cmd(0x75); data(0x02)
    cmd(0x67); data(0x23)
    cmd(0x77); data(0x23)
    cmd(0x69); data(0x08)
    cmd(0x79); data(0x08)
    cmd(0x6A); data(0x13)
    cmd(0x7A); data(0x13)
    cmd(0x6B); data(0x13)
    cmd(0x7B); data(0x13)
    cmd(0x6F); data(0x00)
    cmd(0x7F); data(0x00)
    cmd(0x50); data(0x00)
    cmd(0x52); data(0xD6)
    cmd(0x53); data(0x08)
    cmd(0x54); data(0x08)
    cmd(0x55); data(0x1E)
    cmd(0x56); data(0x1C)

    # GOA map_sel
    cmd(0xA0); data_m(0x2B, 0x24, 0x00)
    cmd(0xA1); data(0x87)
    cmd(0xA2); data(0x86)
    cmd(0xA5); data(0x00)
    cmd(0xA6); data(0x00)
    cmd(0xA7); data(0x00)
    cmd(0xA8); data(0x36)
    cmd(0xA9); data(0x7E)
    cmd(0xAA); data(0x7E)
    cmd(0xB9); data(0x85)
    cmd(0xBA); data(0x84)
    cmd(0xBB); data(0x83)
    cmd(0xBC); data(0x82)
    cmd(0xBD); data(0x81)
    cmd(0xBE); data(0x80)
    cmd(0xBF); data(0x01)
    cmd(0xC0); data(0x02)
    cmd(0xC1); data(0x00)
    cmd(0xC2); data(0x00)
    cmd(0xC3); data(0x00)
    cmd(0xC4); data(0x33)
    cmd(0xC5); data(0x7E)
    cmd(0xC6); data(0x7E)
    cmd(0xC8); data_m(0x33, 0x33)
    cmd(0xC9); data(0x68)
    cmd(0xCA); data(0x69)
    cmd(0xCB); data(0x6A)
    cmd(0xCC); data(0x6B)
    cmd(0xCD); data_m(0x33, 0x33)
    cmd(0xCE); data(0x6C)
    cmd(0xCF); data(0x6D)
    cmd(0xD0); data(0x6E)
    cmd(0xD1); data(0x6F)
    cmd(0xAB); data_m(0x03, 0x67)
    cmd(0xAC); data_m(0x03, 0x6B)
    cmd(0xAD); data_m(0x03, 0x68)
    cmd(0xAE); data_m(0x03, 0x6C)
    cmd(0xB3); data(0x00)
    cmd(0xB4); data(0x00)
    cmd(0xB5); data(0x00)
    cmd(0xB6); data(0x32)
    cmd(0xB7); data(0x7E)
    cmd(0xB8); data(0x7E)
    cmd(0xE0); data(0x00)
    cmd(0xE1); data_m(0x03, 0x0F)
    cmd(0xE2); data(0x04)
    cmd(0xE3); data(0x01)
    cmd(0xE4); data(0x0E)
    cmd(0xE5); data(0x01)
    cmd(0xE6); data(0x19)
    cmd(0xE7); data(0x10)
    cmd(0xE8); data(0x10)
    cmd(0xEA); data(0x12)
    cmd(0xEB); data(0xD0)
    cmd(0xEC); data(0x04)
    cmd(0xED); data(0x07)
    cmd(0xEE); data(0x07)
    cmd(0xEF); data(0x09)
    cmd(0xF0); data(0xD0)
    cmd(0xF1); data(0x0E)

    data(0x17)
    cmd(0xF2)
    data_m(0x2C, 0x1B, 0x0B, 0x20)

    cmd(0xE9); data(0x29)
    cmd(0xEC); data(0x04)

    cmd(0x35); data(0x00)
    cmd(0x44); data_m(0x00, 0x10)
    cmd(0x46); data(0x10)
    cmd(0xFF); data(0x00)

    cmd(0x3A); data(0x05)
    cmd(0x36); data(madctl)     # MADCTL: 初始化时设定, 旋转方向
    cmd(0x11)
    time.sleep_ms(220)
    cmd(0x29)


# ============================================================
# 快速填充
# ============================================================

def _fill_prep(color):
    hi, lo = (color >> 8) & 0xFF, color & 0xFF
    for i in range(0, FILL_BUF_SIZE, 2):
        _fill_buf[i] = hi
        _fill_buf[i + 1] = lo


def _pump(nbytes):
    cs.off(); dc.on()
    sent = 0
    while sent < nbytes:
        chunk = FILL_BUF_SIZE
        if sent + chunk > nbytes:
            chunk = nbytes - sent
        if chunk == FILL_BUF_SIZE:
            spi.write(_fill_buf)
        else:
            spi.write(memoryview(_fill_buf)[:chunk])
        sent += chunk
    cs.on()


def clear(color=BLACK):
    set_window(0, 0, TFT_WIDTH - 1, TFT_HEIGHT - 1)
    _fill_prep(color)
    _pump(TFT_WIDTH * TFT_HEIGHT * 2)


def fill_rect(x, y, w, h, color):
    """矩形填充 = 局部刷新"""
    if w <= 0 or h <= 0:
        return
    set_window(x, y, x + w - 1, y + h - 1)
    _fill_prep(color)
    _pump(w * h * 2)


def draw_vline(x, y, h, color):
    fill_rect(x, y, 1, h, color)


def draw_hline(x, y, w, color):
    fill_rect(x, y, w, 1, color)


def draw_pixel(x, y, color):
    set_window(x, y, x, y)
    data((color >> 8) & 0xFF)
    data(color & 0xFF)


# ============================================================
# 局部刷新接口 (手动控制 CS 帧)
# ============================================================

def write_pixels_begin(x, y, x_end, y_end):
    """开始局部刷新, CS/DC 保持低/高"""
    x += _TFT_OFF; x_end += _TFT_OFF
    cmd(0x2A)
    data_m((x >> 8) & 0xFF, x & 0xFF,
           (x_end >> 8) & 0xFF, x_end & 0xFF)
    cmd(0x2B)
    data_m((y >> 8) & 0xFF, y & 0xFF,
           (y_end >> 8) & 0xFF, y_end & 0xFF)
    cmd(0x2C)
    cs.off(); dc.on()


def write_pixels_end():
    """结束局部刷新"""
    cs.on()


def write_pixel_color(color):
    """在 begin/end 之间写一个像素"""
    spi.write(bytes([(color >> 8) & 0xFF, color & 0xFF]))


def write_pixels_buf(buf):
    """在 begin/end 之间写像素缓冲区"""
    spi.write(buf)


# ============================================================
# 中文字符 16x16
# ============================================================

CHINESE_WORD = [
    [0x00,0x00,0xE4,0x3F,0x28,0x20,0x28,0x25,0x81,0x08,0x42,0x10,0x02,0x02,0x08,0x02,
     0xE8,0x3F,0x04,0x02,0x07,0x07,0x84,0x0A,0x44,0x12,0x34,0x62,0x04,0x02,0x00,0x02],
    [0x88,0x20,0x88,0x24,0x88,0x24,0x88,0x24,0x88,0x24,0xBF,0x24,0x88,0x24,0x88,0x24,
     0x88,0x24,0x88,0x24,0x88,0x24,0xB8,0x24,0x87,0x24,0x42,0x24,0x40,0x20,0x20,0x20],
    [0x80,0x00,0x80,0x00,0x40,0x01,0x20,0x02,0x10,0x04,0x08,0x08,0xF4,0x17,0x83,0x60,
     0x80,0x00,0xFC,0x1F,0x80,0x00,0x88,0x08,0x90,0x08,0x90,0x04,0xFF,0x7F,0x00,0x00],
    [0x80,0x00,0x82,0x00,0x84,0x0F,0x44,0x08,0x20,0x04,0xF0,0x3F,0x27,0x22,0x24,0x22,
     0xE4,0x3F,0x04,0x05,0x84,0x0C,0x84,0x54,0x44,0x44,0x24,0x78,0x0A,0x00,0xF1,0x7F],
    [0xF8,0x0F,0x08,0x08,0xF8,0x0F,0x08,0x08,0xF8,0x0F,0x00,0x00,0xFC,0x3F,0x04,0x00,
     0xF4,0x1F,0x04,0x00,0xFC,0x7F,0x94,0x10,0x14,0x09,0x12,0x06,0x52,0x18,0x31,0x60],
    [0x80,0x00,0x80,0x00,0x80,0x00,0xFC,0x1F,0x84,0x10,0x84,0x10,0x84,0x10,0xFC,0x1F,
     0x84,0x10,0x84,0x10,0x84,0x10,0xFC,0x1F,0x84,0x50,0x80,0x40,0x80,0x40,0x00,0x7F],
    [0x00,0x00,0xFE,0x1F,0x00,0x08,0x00,0x04,0x00,0x02,0x80,0x01,0x80,0x00,0xFF,0x7F,
     0x80,0x00,0x80,0x00,0x80,0x00,0x80,0x00,0x80,0x00,0x80,0x00,0xA0,0x00,0x40,0x00],
    [0x00,0x00,0xE4,0x1F,0x48,0x10,0x48,0x10,0x41,0x10,0x82,0x08,0x92,0x08,0x90,0x08,
     0x08,0x05,0x08,0x05,0x07,0x02,0x04,0x02,0x04,0x05,0x84,0x08,0x44,0x10,0x30,0x60],
    [0x40,0x00,0x80,0x00,0xFE,0x7F,0x02,0x40,0x01,0x20,0xF8,0x07,0x00,0x02,0x00,0x01,
     0x80,0x00,0xFF,0x7F,0x80,0x00,0x80,0x00,0x80,0x00,0x80,0x00,0xA0,0x00,0x40,0x00],
    [0x00,0x01,0x04,0x02,0xE8,0x3F,0x28,0x20,0x01,0x00,0xC2,0x1F,0x02,0x02,0xC8,0x1F,
     0x48,0x12,0xC4,0x1F,0x47,0x12,0xC4,0x1F,0x04,0x00,0x84,0x08,0x44,0x10,0x20,0x20],
    [0x00,0x00,0xFC,0x1F,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0x7F,0x80,0x00,
     0x80,0x00,0x88,0x08,0x88,0x10,0x84,0x20,0x82,0x40,0x81,0x40,0xA0,0x00,0x40,0x00],
]
NUM_CHARS = len(CHINESE_WORD)


def char16(x, y, color, idx):
    """16x16 中文, 白底彩色字"""
    if idx >= NUM_CHARS:
        return
    bitmap = CHINESE_WORD[idx]
    set_window(x, y, x + 15, y + 15)

    chi, clo = (color >> 8) & 0xFF, color & 0xFF
    whi, wlo = 0xFF, 0xFF

    p = 0
    for b in bitmap:
        tmp = b
        for _ in range(8):
            if tmp & 0x01:
                _char_buf[p] = chi; _char_buf[p + 1] = clo
            else:
                _char_buf[p] = whi; _char_buf[p + 1] = wlo
            p += 2
            tmp >>= 1

    _wr(_char_buf)


def char16_bg(x, y, fg, bg, idx):
    """16x16 中文, 指定前景色和背景色"""
    if idx >= NUM_CHARS:
        return
    bitmap = CHINESE_WORD[idx]
    set_window(x, y, x + 15, y + 15)

    fhi, flo = (fg >> 8) & 0xFF, fg & 0xFF
    bhi, blo = (bg >> 8) & 0xFF, bg & 0xFF

    p = 0
    for b in bitmap:
        tmp = b
        for _ in range(8):
            if tmp & 0x01:
                _char_buf[p] = fhi; _char_buf[p + 1] = flo
            else:
                _char_buf[p] = bhi; _char_buf[p + 1] = blo
            p += 2
            tmp >>= 1

    _wr(_char_buf)


# ============================================================
# 测试图案
# ============================================================

def test_bars():
    colors = [RED, GREEN, BLUE, WHITE, YELLOW, CYAN, MAGENTA]
    bw = TFT_WIDTH // len(colors)
    for i, c in enumerate(colors):
        fill_rect(i * bw, 0, bw, TFT_HEIGHT, c)


def test_grad():
    for y in range(min(TFT_HEIGHT, 256)):
        fill_rect(0, y, TFT_WIDTH, 1, (y >> 1) << 11)


def test_checker(bs=30):
    for r in range(0, TFT_HEIGHT, bs):
        for c in range(0, TFT_WIDTH, bs):
            color = WHITE if ((r // bs) + (c // bs)) % 2 == 0 else BLACK
            fill_rect(c, r, min(bs, TFT_WIDTH - c),
                      min(bs, TFT_HEIGHT - r), color)


def test_rotation_cycle():
    for n in range(4):
        set_rotation(n)
        clear([RED, GREEN, BLUE, YELLOW][n])
        time.sleep(1)
    set_rotation(0)


def test_partial_refresh():
    """
    局部刷新演示: 弹跳方块, 每帧只刷新 30x30.
    按 Ctrl+C 跳过.
    """
    clear(BLACK)
    w, h = 30, 30
    xm = TFT_WIDTH - w
    ym = TFT_HEIGHT - h
    picks = [RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA]

    x, y = 0, 0
    dx, dy = 3, 3
    ci = 0
    for _ in range(300):
        fill_rect(x, y, w, h, BLACK)      # 擦旧
        x += dx; y += dy
        if x <= 0 or x >= xm:
            dx = -dx; ci = (ci + 1) % 6
        if y <= 0 or y >= ym:
            dy = -dy; ci = (ci + 1) % 6
        x = max(0, min(x, xm))
        y = max(0, min(y, ym))
        fill_rect(x, y, w, h, picks[ci])  # 画新 (只 30x30!)
        time.sleep_ms(15)


# ============================================================
# 帧率测试
# ============================================================

def diag_speed():
    bl.on(); tft_init()
    print("--- 帧率测试 (10帧黑白) ---")
    total = 0
    for i in range(10):
        c = WHITE if i % 2 == 0 else BLACK
        t0 = time.ticks_us()
        clear(c)
        dt = time.ticks_diff(time.ticks_us(), t0) / 1000.0
        total += dt
        print("  帧%2d: %6.1f ms" % (i + 1, dt))
    avg = total / 10.0
    pixels = TFT_WIDTH * TFT_HEIGHT
    mbps = pixels * 2.0 / avg * 1000.0 / 1e6
    print("  平均: %.1f ms  (%.1f FPS)" % (avg, 1000.0 / avg))
    print("  分辨率: %dx%d = %d 像素" % (TFT_WIDTH, TFT_HEIGHT, pixels))
    print("  有效带宽: %.1f MB/s" % mbps)


# ============================================================
# 主测试
# ============================================================

def main():
    print("\n" + "=" * 50)
    print("  NV3007 TFT 测试 - ESP32-S3")
    print("  SPI: %dMHz CPOL=0/CPHA=0" % SPI_MHZ)
    print("  原生: %dx%d (off=%d)" % (_TFT_COL, _TFT_ROW, _TFT_OFF))
    print("  引脚: SCK=%d SDA=%d RST=%d DC=%d CS=%d BL=%d" %
          (PIN_SCK, PIN_SDA, PIN_RST, PIN_DC, PIN_CS, PIN_BL))
    print("=" * 50 + "\n")

    bl.on()
    set_rotation(0)   # 初始化 + 竖屏

    # ---- 纯色 ----
    print("--- 纯色填充 (帧率) ---")
    for name, c in [("红", RED), ("绿", GREEN), ("蓝", BLUE), ("黑", BLACK)]:
        t0 = time.ticks_ms()
        clear(c)
        dt = time.ticks_diff(time.ticks_ms(), t0)
        print("  %s: %d ms" % (name, dt))

    # ---- 彩条 ----
    print("--- 彩条 ---")
    test_bars(); time.sleep(1.5)

    # ---- 渐变 ----
    print("--- 渐变 ---")
    test_grad(); time.sleep(1.5)

    # ---- 棋盘格 ----
    print("--- 棋盘格 ---")
    test_checker(30); time.sleep(1.5)

    # ---- 旋转 ----
    print("--- 旋转测试 ---")
    test_rotation_cycle()

    # ---- 中文 ----
    print("--- 中文 ---")
    clear(BLACK)
    ypos = [0, 22, 44, 66, 88, 110, 132, 154, 176, 198, 220]
    clrs = [RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA,
            WHITE, ORANGE, RED, GREEN, BLUE]
    for i in range(NUM_CHARS):
        char16(50, ypos[i], clrs[i], i)
    time.sleep(3)

    # ---- 局部刷新 ----
    print("--- 局部刷新 (弹跳方块) ---")
    print("    只刷新30x30, Ctrl+C跳过")
    try:
        test_partial_refresh()
    except KeyboardInterrupt:
        print("    已跳过")

    # ---- 循环 ----
    print("\n=== 循环演示 (Ctrl+C 停止) ===\n")
    n = 0
    while True:
        try:
            n += 1
            print("[%d]" % n, end=" ")
            clear(RED);    time.sleep(0.6)
            clear(GREEN);  time.sleep(0.6)
            clear(BLUE);   time.sleep(0.6)
            clear(BLACK);  test_bars();   time.sleep(1.2)
            test_grad();   time.sleep(1.2)
            clear(BLACK)
            for i in range(NUM_CHARS):
                char16(50, ypos[i], clrs[i], i)
            time.sleep(2)
        except KeyboardInterrupt:
            print("\n中断.")
            break

    clear(BLACK)
    bl.off()
    print("结束.")


if __name__ == "__main__":
    main()
