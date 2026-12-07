import base64
import ctypes
from ctypes import wintypes
import math
import pathlib
import shutil
import subprocess
import time
import numpy as np

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)) # DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2

WM_MOUSEMOVE   = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP   = 0x0202
WM_MOUSEWHEEL  = 0x020A
WM_KEYDOWN     = 0x0100
WM_KEYUP       = 0x0101
VK_ESCAPE      = 0x1B
MK_LBUTTON     = 0x0001

class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]

class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD), ("biWidth", ctypes.c_long), ("biHeight", ctypes.c_long),
        ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", ctypes.c_long), ("biYPelsPerMeter", ctypes.c_long),
        ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD),
    ]

class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]

def makelparam(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)

def find_okef_hwnd():
    hwnd = user32.FindWindowW("OkEfEndfieldTacticalMainWnd", None)
    return hwnd

root = pathlib.Path(r"D:\items\project\github_project\ok-ef-lite")
old_h = find_okef_hwnd()
if old_h:
    user32.PostMessageW(old_h, 0x0010, 0, 0)
    time.sleep(0.3)
hwnd = find_okef_hwnd()
if not hwnd:
    p = subprocess.Popen([str(root / "dist" / "ok-ef-lite.exe")], cwd=str(root / "dist"))
    for _ in range(30):
        time.sleep(0.1)
        hwnd = find_okef_hwnd()
        if hwnd:
            break
assert hwnd, "Failed to locate OkEfEndfieldTacticalMainWnd"

dpi = user32.GetDpiForWindow(hwnd) or 192
sc = dpi / 96.0
target_w = int(round(1440 * sc))
target_h = int(round(900 * sc))

user32.ShowWindow(hwnd, 9) # SW_RESTORE
user32.SetWindowPos(hwnd, 0, 240, 240, target_w, target_h, 0x0004) # SWP_NOZORDER
user32.SetForegroundWindow(hwnd)
time.sleep(0.35)

rc = RECT()
user32.GetClientRect(hwnd, ctypes.byref(rc))
cap_w = rc.right - rc.left
cap_h = rc.bottom - rc.top
out_w = 1440
out_h = 900
print(f"HWND={hwnd} DPI={dpi} scale={sc} cap={cap_w}x{cap_h} -> out={out_w}x{out_h}")

# Setup GDI DIBSection for ultra-fast 24 FPS PrintWindow capture
scr_dc = user32.GetDC(0)
mem_dc = gdi32.CreateCompatibleDC(scr_dc)
bmi = BITMAPINFO()
bmi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
bmi.bmiHeader.biWidth = cap_w
bmi.bmiHeader.biHeight = -cap_h
bmi.bmiHeader.biPlanes = 1
bmi.bmiHeader.biBitCount = 32
bmi.bmiHeader.biCompression = 0
bits_ptr = ctypes.c_void_p()
dib = gdi32.CreateDIBSection(scr_dc, ctypes.byref(bmi), 0, ctypes.byref(bits_ptr), None, 0)
old_bmp = gdi32.SelectObject(mem_dc, dib)

ffmpeg_exe = shutil.which("ffmpeg")
assert ffmpeg_exe, "ffmpeg not found in PATH"
out_mp4 = root / "build" / "ok-ef-lite-demo.mp4"
out_mp4.parent.mkdir(parents=True, exist_ok=True)

ff = subprocess.Popen([
    ffmpeg_exe, "-y",
    "-f", "rawvideo", "-pix_fmt", "bgra", "-s", f"{out_w}x{out_h}", "-r", "24", "-i", "-",
    "-c:v", "libx264", "-pix_fmt", "yuv420p", "-loglevel", "error", "-preset", "medium", "-crf", "22",
    "-movflags", "+faststart",
    str(out_mp4)
], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

# Pre-build cursor sprite mask in 1440x900 output resolution (sharp white tactical pointer with black outline + yellow tip)
cur_h, cur_w = 26, 20
cur_rgba = np.zeros((cur_h, cur_w, 4), dtype=np.float32)
for cy in range(cur_h):
    for cx in range(cur_w):
        # Classic sharp tactical pointer polygon:cx >= 0, cx <= cy * 0.68, up to y=19, plus stem
        inside = False
        border = False
        if cy <= 18 and cx <= int(cy * 0.72):
            inside = True
            if cx == 0 or cy == 18 or cx >= int(cy * 0.72) - 1:
                border = True
        elif 14 <= cy <= 23 and abs(cx - (cy - 10) * 0.55 - 4.0) <= 2.1:
            inside = True
            if abs(cx - (cy - 10) * 0.55 - 4.0) >= 1.2 or cy == 23:
                border = True
        if inside:
            if border:
                cur_rgba[cy, cx] = [18, 18, 18, 1.0] # BGRA dark outline
            elif cy <= 5 and cx <= 4:
                cur_rgba[cy, cx] = [0, 250, 255, 1.0] # #FFFA00 signal yellow tip (BGRA: B=0,G=250,R=255)
            else:
                cur_rgba[cy, cx] = [250, 250, 250, 1.0]

def overlay_cursor_and_ripple(img_bgra, x_dip, y_dip, ripple_age):
    ix, iy = int(round(x_dip)), int(round(y_dip))
    # Draw yellow click ripple ring if recent click (ripple_age in [0..1])
    if 0.0 <= ripple_age < 1.0:
        rad = 6.0 + ripple_age * 20.0
        alpha = (1.0 - ripple_age) * 0.85
        x0 = max(0, int(ix - rad - 3))
        x1 = min(out_w, int(ix + rad + 4))
        y0 = max(0, int(iy - rad - 3))
        y1 = min(out_h, int(iy + rad + 4))
        if x1 > x0 and y1 > y0:
            yy, xx = np.ogrid[y0:y1, x0:x1]
            dist = np.sqrt((xx - ix) ** 2 + (yy - iy) ** 2)
            ring = np.clip(1.6 - np.abs(dist - rad), 0.0, 1.0) * alpha
            if np.any(ring > 0.01):
                sub = img_bgra[y0:y1, x0:x1].astype(np.float32)
                yel = np.array([0.0, 250.0, 255.0], dtype=np.float32)
                r3 = ring[..., None]
                sub[..., :3] = sub[..., :3] * (1.0 - r3) + yel * r3
                img_bgra[y0:y1, x0:x1] = sub.astype(np.uint8)
    # Draw cursor pointer
    x0, y0 = max(0, ix), max(0, iy)
    x1, y1 = min(out_w, ix + cur_w), min(out_h, iy + cur_h)
    if x1 > x0 and y1 > y0:
        cw, ch = x1 - x0, y1 - y0
        csub = cur_rgba[:ch, :cw]
        a = csub[..., 3:4]
        sub = img_bgra[y0:y1, x0:x1].astype(np.float32)
        sub[..., :3] = sub[..., :3] * (1.0 - a) + csub[..., :3] * a
        img_bgra[y0:y1, x0:x1] = sub.astype(np.uint8)

def ease(t):
    t = max(0.0, min(1.0, t))
    return t * t * (3.0 - 2.0 * t)

# Timeline actions in DIPs (1440 x 900 space):
# Each step: (move_dur_s, hold_dur_s, x_dip, y_dip, action)
# action: "none", "click", "esc", "wheel_down", "wheel_up"
steps = [
    (0.45, 0.55, 1206,  98, "none"),       # Hover [一条龙设置] -> live 280ms #FFFA00 wipe!
    (0.35, 0.45, 1344,  98, "none"),       # Hover [▶ 开始一条龙]
    (0.45, 0.95, 1189, 277, "none"),       # Hover [👁] on 01 送礼 -> live 250px ParamPreviewPopup tree!
    (0.25, 0.95, 1254, 277, "click"),      # Click [调整参数] -> slide open 520px EndfieldTacticalDrawer!
    (0.35, 0.55, 1150, 320, "none"),       # Inspect drawer config controls
    (0.10, 0.35, 1150, 320, "esc"),        # Press ESC to close drawer cleanly
    (0.45, 0.65,  655, 141, "click"),      # Click [OTHERS · 其他] tab in 02 · DAILY (11 tasks)
    (0.30, 0.65,  820, 460, "wheel_down"), # Smooth scroll down checkpoint matrix
    (0.20, 0.45,  820, 460, "wheel_up"),   # Scroll back up
    (0.40, 1.05, 1206,  98, "click"),      # Click [一条龙设置] -> 7-group multi-selection drawer!
    (0.15, 0.35, 1120, 360, "esc"),        # Close drawer
    (0.45, 0.55,  106, 200, "click"),      # Sidebar -> 03 · OPERATIONS (业务与战斗)
    (0.40, 0.95,  420, 141, "click"),      # Tab -> AUTO · 自动战斗 (Tactical Combat Scheduler + AST)
    (0.35, 0.75,  540, 141, "click"),      # Tab -> DUNGEON · 副本 (影拓丰碑 / 战争回响 / 白区竞技场)
    (0.45, 0.55,  106, 100, "click"),      # Sidebar -> 01 · SYSTEM (系统与环境)
    (0.40, 0.75,  430, 141, "click"),      # Tab -> GLOBAL · 全局配置 (8 Global Configs)
    (0.35, 0.85,  565, 141, "click"),      # Tab -> ACCOUNTS · 账号配置 (Multi-Account & Skland Map Sync)
    (0.45, 0.50,  106, 250, "click"),      # Sidebar -> 04 · AUTOMATION (自动化调度)
    (0.40, 1.05,  545, 141, "click"),      # Tab -> TEMPLATES · 模板 (297 pre-cropped templates browser!)
    (0.35, 0.75,  360, 365, "click"),      # Select another template in visual browser
    (0.45, 0.60,  106, 300, "click"),      # Sidebar -> 05 · DEVELOPER (开发者工具)
    (0.40, 0.75,  525, 141, "click"),      # Tab -> DEBUG · 调试 (20 calibration & minimap tasks)
    (0.35, 0.65,  645, 141, "click"),      # Tab -> CODE · 运行代码 (Expression Console)
    (0.45, 0.85,  775,  26, "click"),      # Top RunBar -> [☀ LIGHT] switch to Light Tactical Theme!
    (0.45, 0.95,  106, 150, "click"),      # View 02 · DAILY in crisp Light Tactical Theme (#F4F4F2)!
    (0.45, 0.65,  106, 880, "click"),      # Click [« 收起侧栏] -> auto-compact 48px sidebar!
    (0.30, 0.60,   24, 880, "click"),      # Click [»] -> expand 212px sidebar!
    (0.45, 0.85,  775,  26, "click"),      # Top RunBar -> [☾ DARK] restore default Dark Tactical Theme!
]

fps = 24
dt = 1.0 / fps
cur_x, cur_y = 720.0, 450.0
last_click_frame = -999
frame_idx = 0
buf_size = cap_w * cap_h * 4
raw_arr_type = ctypes.c_uint8 * buf_size

def capture_and_write(mx, my):
    global frame_idx
    lp = makelparam(mx * sc, my * sc)
    user32.SendMessageW(hwnd, WM_MOUSEMOVE, 0, lp)
    # Process pending animation timer & paint
    user32.UpdateWindow(hwnd)
    gdi32.GdiFlush()
    user32.PrintWindow(hwnd, mem_dc, 2) # PW_RENDERFULLCONTENT
    buf = np.ctypeslib.as_array(raw_arr_type.from_address(bits_ptr.value)).reshape((cap_h, cap_w, 4))
    # Fast 2x2 supersampled downsample (or slice/pad if border differs by a few px)
    if cap_h == out_h * 2 and cap_w == out_w * 2:
        small = ((buf[0::2, 0::2].astype(np.uint16) + buf[1::2, 0::2].astype(np.uint16) +
                  buf[0::2, 1::2].astype(np.uint16) + buf[1::2, 1::2].astype(np.uint16)) >> 2).astype(np.uint8)
    else:
        ys = (np.linspace(0, cap_h - 1, out_h)).astype(np.int32)
        xs = (np.linspace(0, cap_w - 1, out_w)).astype(np.int32)
        small = buf[ys][:, xs].copy()
    small[..., 3] = 255
    ripple_age = (frame_idx - last_click_frame) / 10.0 if (frame_idx - last_click_frame) < 10 else -1.0
    overlay_cursor_and_ripple(small, mx, my, ripple_age)
    ff.stdin.write(small.tobytes())
    frame_idx += 1

t_start = time.perf_counter()
for move_dur, hold_dur, tx, ty, act in steps:
    n_move = max(1, int(round(move_dur * fps)))
    sx, sy = cur_x, cur_y
    for i in range(1, n_move + 1):
        u = ease(i / n_move)
        mx = sx + (tx - sx) * u
        my = sy + (ty - sy) * u
        target_wall = t_start + frame_idx * dt
        now = time.perf_counter()
        if target_wall > now:
            time.sleep(target_wall - now)
        capture_and_write(mx, my)
    cur_x, cur_y = float(tx), float(ty)

    # Trigger action at end of move
    lp = makelparam(cur_x * sc, cur_y * sc)
    if act == "click":
        user32.SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp)
        user32.SendMessageW(hwnd, WM_LBUTTONUP, 0, lp)
        last_click_frame = frame_idx
    elif act == "esc":
        user32.SendMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0)
        user32.SendMessageW(hwnd, WM_KEYUP, VK_ESCAPE, 0)
    elif act == "wheel_down":
        for _ in range(4):
            user32.SendMessageW(hwnd, WM_MOUSEWHEEL, ((-120 & 0xFFFF) << 16), lp)
    elif act == "wheel_up":
        for _ in range(4):
            user32.SendMessageW(hwnd, WM_MOUSEWHEEL, ((120 & 0xFFFF) << 16), lp)

    n_hold = max(1, int(round(hold_dur * fps)))
    for _ in range(n_hold):
        target_wall = t_start + frame_idx * dt
        now = time.perf_counter()
        if target_wall > now:
            time.sleep(target_wall - now)
        capture_and_write(cur_x, cur_y)

ff.stdin.close()
ff.wait(timeout=30)
assert ff.returncode == 0, f"ffmpeg failed: {ff.returncode}"

gdi32.SelectObject(mem_dc, old_bmp)
gdi32.DeleteObject(dib)
gdi32.DeleteDC(mem_dc)
user32.ReleaseDC(0, scr_dc)

# Close the demo window cleanly
user32.PostMessageW(hwnd, 0x0010, 0, 0) # WM_CLOSE

mp4_bytes = out_mp4.read_bytes()
b64 = base64.b64encode(mp4_bytes).decode("ascii")
chunk_sz = 900000
for old_f in (root / "build").glob("demo_b64_*.txt"):
    old_f.unlink()
parts = []
for idx in range(0, len(b64), chunk_sz):
    pf = root / "build" / f"demo_b64_{idx // chunk_sz}.txt"
    pf.write_text(b64[idx:idx + chunk_sz], encoding="ascii")
    parts.append(pf.name)

print(f"RECORDED_OK frames={frame_idx} dur={frame_idx/fps:.2f}s mp4_bytes={len(mp4_bytes)} b64_parts={parts}")
