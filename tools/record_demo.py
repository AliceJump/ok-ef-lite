"""Render pixel-accurate UI screenshots and dynamic interaction GIFs for ok-ef-lite docs.

Launches the real native C++20/Direct2D 1.3 `dist/ok-ef-lite.exe` inside an isolated
staging directory (`build/demo_stage/`) alongside an offscreen 1920x1080 `UnityWndClass`
mock game target window, drives live Win32 mouse/keyboard interactions, captures full
Direct2D surfaces (including auxiliary modal/HUD popups) via `PrintWindow(PW_RENDERFULLCONTENT)`,
and encodes documentation PNGs (`docs/screenshots/`) and two-pass palette GIFs (`docs/gifs/`).

Usage:
    python tools/record_demo.py                     # Render all 7 PNGs + 4 GIFs
    python tools/record_demo.py --only shots        # Render only the 7 static PNGs
    python tools/record_demo.py --only combat-ast-and-hud
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import pathlib
import shutil
import subprocess
import threading
import time
import numpy as np
from PIL import Image

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # PER_MONITOR_AWARE_V2

WM_CLOSE       = 0x0010
WM_PAINT       = 0x000F
WM_KEYDOWN     = 0x0100
WM_KEYUP       = 0x0101
WM_MOUSEMOVE   = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP   = 0x0202
WM_MOUSEWHEEL  = 0x020A
VK_ESCAPE      = 0x1B
MK_LBUTTON     = 0x0001

SW_RESTORE        = 9
SWP_NOSIZE        = 0x0001
SWP_NOZORDER      = 0x0004
SWP_NOACTIVATE    = 0x0010
SWP_FRAMECHANGED  = 0x0020
WS_POPUP          = 0x80000000
WS_VISIBLE        = 0x10000000
WS_EX_TOOLWINDOW  = 0x00000080
WS_EX_NOACTIVATE  = 0x08000000

OUT_W = 1440
OUT_H = 900
GIF_W = 960
GIF_H = 600
GIF_FPS = 20

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)

user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.DefWindowProcW.restype = ctypes.c_ssize_t


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


class POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


class MSG(ctypes.Structure):
    _fields_ = [("hwnd", wintypes.HWND), ("message", wintypes.UINT),
                ("wParam", wintypes.WPARAM), ("lParam", wintypes.LPARAM),
                ("time", wintypes.DWORD), ("pt", POINT)]


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.UINT),
        ("style", wintypes.UINT),
        ("lpfnWndProc", WNDPROC),
        ("cbClsExtra", ctypes.c_int),
        ("cbWndExtra", ctypes.c_int),
        ("hInstance", wintypes.HINSTANCE),
        ("hIcon", wintypes.HICON),
        ("hCursor", wintypes.HANDLE),
        ("hbrBackground", wintypes.HBRUSH),
        ("lpszMenuName", wintypes.LPCWSTR),
        ("lpszClassName", wintypes.LPCWSTR),
        ("hIconSm", wintypes.HICON),
    ]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [
        ("hdc", wintypes.HDC),
        ("fErase", wintypes.BOOL),
        ("rcPaint", RECT),
        ("fRestore", wintypes.BOOL),
        ("fIncUpdate", wintypes.BOOL),
        ("rgbReserved", wintypes.BYTE * 32),
    ]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD), ("biWidth", ctypes.c_long), ("biHeight", ctypes.c_long),
        ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", ctypes.c_long), ("biYPelsPerMeter", ctypes.c_long),
        ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]


def makelparam(x: float, y: float) -> int:
    return ((int(round(y)) & 0xFFFF) << 16) | (int(round(x)) & 0xFFFF)


def ease_cubic(t: float) -> float:
    t = max(0.0, min(1.0, t))
    return t * t * (3.0 - 2.0 * t)


class DibPool:
    """Reusable GDI DIBSection cache keyed by (width, height) for zero-jitter 20 FPS capture."""

    def __init__(self) -> None:
        self._scr_dc = user32.GetDC(0)
        self._items: dict[tuple[int, int], tuple[int, int, int, int]] = {}

    def get(self, cw: int, ch: int) -> tuple[int, int]:
        entry = self._items.get((cw, ch))
        if entry is not None:
            return entry[0], entry[3]
        mem_dc = gdi32.CreateCompatibleDC(self._scr_dc)
        bmi = BITMAPINFO()
        bmi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
        bmi.bmiHeader.biWidth = cw
        bmi.bmiHeader.biHeight = -ch
        bmi.bmiHeader.biPlanes = 1
        bmi.bmiHeader.biBitCount = 32
        bmi.bmiHeader.biCompression = 0
        bits_ptr = ctypes.c_void_p()
        dib = gdi32.CreateDIBSection(self._scr_dc, ctypes.byref(bmi), 0, ctypes.byref(bits_ptr), None, 0)
        old_bmp = gdi32.SelectObject(mem_dc, dib)
        addr = int(bits_ptr.value)
        self._items[(cw, ch)] = (mem_dc, dib, old_bmp, addr)
        return mem_dc, addr

    def close(self) -> None:
        for mem_dc, dib, old_bmp, _ in self._items.values():
            gdi32.SelectObject(mem_dc, old_bmp)
            gdi32.DeleteObject(dib)
            gdi32.DeleteDC(mem_dc)
        self._items.clear()
        if self._scr_dc:
            user32.ReleaseDC(0, self._scr_dc)
            self._scr_dc = 0


class MockEndfieldWindow:
    """1920x1080 UnityWndClass stub so ok-ef-lite locks an authentic 16:9 target state."""

    def __init__(self) -> None:
        self.hwnd: int = 0
        self._ready = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def start(self) -> None:
        self._thread.start()
        self._ready.wait(timeout=5.0)

    def stop(self) -> None:
        if self.hwnd:
            user32.PostMessageW(self.hwnd, WM_CLOSE, 0, 0)
            self._thread.join(timeout=3.0)
            self.hwnd = 0

    def _run(self) -> None:
        hinst = kernel32.GetModuleHandleW(None)

        def _proc(hw, msg, wp, lp):
            if msg == WM_PAINT:
                ps = PAINTSTRUCT()
                hdc = user32.BeginPaint(hw, ctypes.byref(ps))
                br = gdi32.CreateSolidBrush(0x00242220)
                user32.FillRect(hdc, ctypes.byref(ps.rcPaint), br)
                gdi32.DeleteObject(br)
                user32.EndPaint(hw, ctypes.byref(ps))
                return 0
            if msg == WM_CLOSE:
                user32.DestroyWindow(hw)
                user32.PostQuitMessage(0)
                return 0
            return user32.DefWindowProcW(hw, msg, wp, lp)

        self._wndproc_ref = WNDPROC(_proc)
        wc = WNDCLASSEXW()
        wc.cbSize = ctypes.sizeof(WNDCLASSEXW)
        wc.lpfnWndProc = self._wndproc_ref
        wc.hInstance = hinst
        wc.lpszClassName = "UnityWndClass"
        user32.RegisterClassExW(ctypes.byref(wc))

        self.hwnd = user32.CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            "UnityWndClass",
            "Endfield",
            WS_POPUP | WS_VISIBLE,
            -2400, 120, 1920, 1080,
            None, None, hinst, None,
        )
        self._ready.set()

        msg = MSG()
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            user32.TranslateMessage(ctypes.byref(msg))
            user32.DispatchMessageW(ctypes.byref(msg))


def build_cursor_sprite() -> np.ndarray:
    """Sharp white tactical pointer with dark outline and #FFFA00 signal-yellow tip (BGRA)."""
    cur_h, cur_w = 26, 20
    cur_rgba = np.zeros((cur_h, cur_w, 4), dtype=np.float32)
    for cy in range(cur_h):
        for cx in range(cur_w):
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
                    cur_rgba[cy, cx] = [18.0, 18.0, 18.0, 1.0]
                elif cy <= 5 and cx <= 4:
                    cur_rgba[cy, cx] = [0.0, 250.0, 255.0, 1.0]  # #FFFA00 in BGRA
                else:
                    cur_rgba[cy, cx] = [250.0, 250.0, 250.0, 1.0]
    return cur_rgba


CURSOR_SPRITE = build_cursor_sprite()


def overlay_cursor_and_ripple(img_bgra: np.ndarray, x_dip: float, y_dip: float, ripple_age: float) -> None:
    ix, iy = int(round(x_dip)), int(round(y_dip))
    if 0.0 <= ripple_age < 1.0:
        rad = 6.0 + ripple_age * 22.0
        alpha = (1.0 - ripple_age) * 0.88
        x0 = max(0, int(ix - rad - 3))
        x1 = min(OUT_W, int(ix + rad + 4))
        y0 = max(0, int(iy - rad - 3))
        y1 = min(OUT_H, int(iy + rad + 4))
        if x1 > x0 and y1 > y0:
            yy, xx = np.ogrid[y0:y1, x0:x1]
            dist = np.sqrt((xx - ix) ** 2 + (yy - iy) ** 2)
            ring = np.clip(1.7 - np.abs(dist - rad), 0.0, 1.0) * alpha
            if np.any(ring > 0.01):
                sub = img_bgra[y0:y1, x0:x1].astype(np.float32)
                yel = np.array([0.0, 250.0, 255.0], dtype=np.float32)
                r3 = ring[..., None]
                sub[..., :3] = sub[..., :3] * (1.0 - r3) + yel * r3
                img_bgra[y0:y1, x0:x1] = sub.astype(np.uint8)

    cur_h, cur_w = CURSOR_SPRITE.shape[:2]
    x0, y0 = max(0, ix), max(0, iy)
    x1, y1 = min(OUT_W, ix + cur_w), min(OUT_H, iy + cur_h)
    if x1 > x0 and y1 > y0:
        cw, ch = x1 - x0, y1 - y0
        csub = CURSOR_SPRITE[:ch, :cw]
        a = csub[..., 3:4]
        sub = img_bgra[y0:y1, x0:x1].astype(np.float32)
        sub[..., :3] = sub[..., :3] * (1.0 - a) + csub[..., :3] * a
        img_bgra[y0:y1, x0:x1] = sub.astype(np.uint8)


def capture_hwnd_client_dip(pool: DibPool, hwnd: int, sc: float) -> tuple[np.ndarray, int, int] | None:
    """Captures exact Direct2D client area of HWND via PrintWindow(PW_RENDERFULLCONTENT) into DIPs.

    Returns (bgra_dip_array, client_dip_w, client_dip_h). Crops out any non-client border
    (such as WS_EX_DLGMODALFRAME on RotationAstModal) using exact ClientToScreen - GetWindowRect offset.
    """
    if not hwnd or not user32.IsWindow(hwnd) or not user32.IsWindowVisible(hwnd):
        return None
    wr = RECT()
    cr = RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(wr))
    user32.GetClientRect(hwnd, ctypes.byref(cr))
    ww = wr.right - wr.left
    wh = wr.bottom - wr.top
    cw = cr.right - cr.left
    ch = cr.bottom - cr.top
    if ww <= 4 or wh <= 4 or cw <= 4 or ch <= 4:
        return None

    pt = POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    ox = max(0, min(ww - cw, pt.x - wr.left))
    oy = max(0, min(wh - ch, pt.y - wr.top))

    mem_dc, addr = pool.get(ww, wh)
    user32.UpdateWindow(hwnd)
    gdi32.GdiFlush()
    ok = user32.PrintWindow(hwnd, mem_dc, 2)  # PW_RENDERFULLCONTENT
    if not ok or not addr:
        return None

    raw_type = ctypes.c_uint8 * (ww * wh * 4)
    full_buf = np.ctypeslib.as_array(raw_type.from_address(addr)).reshape((wh, ww, 4))
    buf = full_buf[oy:oy + ch, ox:ox + cw]

    dip_w = int(round(cw / sc))
    dip_h = int(round(ch / sc))
    if cw == dip_w * 2 and ch == dip_h * 2:
        out_arr = (
            (buf[0::2, 0::2].astype(np.uint16)
             + buf[1::2, 0::2].astype(np.uint16)
             + buf[0::2, 1::2].astype(np.uint16)
             + buf[1::2, 1::2].astype(np.uint16)) >> 2
        ).astype(np.uint8)
    elif cw == dip_w and ch == dip_h:
        out_arr = buf.copy()
    else:
        rgb = buf[..., [2, 1, 0]]
        pil_img = Image.fromarray(rgb, mode="RGB").resize((dip_w, dip_h), Image.Resampling.LANCZOS)
        rgb_rs = np.asarray(pil_img, dtype=np.uint8)
        out_arr = np.empty((dip_h, dip_w, 4), dtype=np.uint8)
        out_arr[..., 0] = rgb_rs[..., 2]
        out_arr[..., 1] = rgb_rs[..., 1]
        out_arr[..., 2] = rgb_rs[..., 0]
    out_arr[..., 3] = 255
    return out_arr, dip_w, dip_h


def composite_subwindow(canvas_bgra: np.ndarray, sub_bgra: np.ndarray, x0: int, y0: int, dim_backdrop: float = 0.0) -> None:
    if dim_backdrop > 0.0:
        canvas_bgra[..., :3] = (canvas_bgra[..., :3].astype(np.float32) * (1.0 - dim_backdrop)).astype(np.uint8)
    sh, sw = sub_bgra.shape[:2]
    sx0 = max(0, x0 + 8)
    sy0 = max(0, y0 + 10)
    sx1 = min(OUT_W, x0 + sw + 10)
    sy1 = min(OUT_H, y0 + sh + 12)
    if sx1 > sx0 and sy1 > sy0:
        canvas_bgra[sy0:sy1, sx0:sx1, :3] = (canvas_bgra[sy0:sy1, sx0:sx1, :3].astype(np.float32) * 0.45).astype(np.uint8)

    dx0 = max(0, x0)
    dy0 = max(0, y0)
    dx1 = min(OUT_W, x0 + sw)
    dy1 = min(OUT_H, y0 + sh)
    if dx1 > dx0 and dy1 > dy0:
        canvas_bgra[dy0:dy1, dx0:dx1] = sub_bgra[(dy0 - y0):(dy1 - y0), (dx0 - x0):(dx1 - x0)]


def prepare_isolated_stage(repo_root: pathlib.Path) -> pathlib.Path:
    """Creates an isolated staging runtime in build/demo_stage so dist/ stays 100% clean."""
    dist_dir = repo_root / "dist"
    stage_dir = repo_root / "build" / "demo_stage"
    if stage_dir.exists():
        shutil.rmtree(stage_dir, ignore_errors=True)
    (stage_dir / "configs").mkdir(parents=True, exist_ok=True)
    (stage_dir / "scripts").mkdir(parents=True, exist_ok=True)
    (stage_dir / "plugins").mkdir(parents=True, exist_ok=True)
    (stage_dir / "logs").mkdir(parents=True, exist_ok=True)

    shutil.copy2(dist_dir / "ok-ef-lite.exe", stage_dir / "ok-ef-lite.exe")
    shutil.copy2(dist_dir / "okef.pak", stage_dir / "okef.pak")
    if not (stage_dir / "models").exists():
        shutil.copytree(dist_dir / "models", stage_dir / "models")

    acc_data = {
        "account_list_text": "138****8000\n139****9000",
        "account_registry": {
            "acc_01": {"username": "138****8000", "aliases": ["138****8000"]},
            "acc_02": {"username": "139****9000", "aliases": ["139****9000"]},
        },
        "accounts": {
            "acc_01": {
                "DailyTask": {"帝江号任务": ["帝江号收菜", "联络站送礼"]},
                "DailyBattleTask": {"刷本次数": 4},
            }
        },
        "map_contents": {
            "acc_01": "skland_sync_wuling_zipline_anchor_v3",
            "acc_02": "",
        },
    }
    (stage_dir / "configs" / "account_scoped_overrides.json").write_text(
        json.dumps(acc_data, ensure_ascii=False, indent=2), encoding="utf-8"
    )

    scripts = [
        {
            "name": "daily_quick_patrol",
            "description": "安全锚点复位与地图视距快速巡检宏（支持 key / click / sleep / wait_tpl / nav_to）",
            "steps": [
                {"op": "key", "key": "m"},
                {"op": "sleep", "ms": 500},
                {"op": "key", "key": "esc"},
            ],
        },
        {
            "name": "wuling_zipline_check",
            "description": "武陵城滑索网络与环境监测点位连通性自动巡航序列",
            "steps": [
                {"op": "key", "key": "m"},
                {"op": "sleep", "ms": 400},
                {"op": "click", "x": 0.52, "y": 0.48},
                {"op": "sleep", "ms": 600},
                {"op": "key", "key": "f"},
                {"op": "sleep", "ms": 350},
                {"op": "key", "key": "esc"},
            ],
        },
    ]
    for sc in scripts:
        (stage_dir / "scripts" / f"{sc['name']}.json").write_text(
            json.dumps(sc, ensure_ascii=False, indent=2), encoding="utf-8"
        )

    plugins = [
        {
            "id": "wuling_route_telemetry",
            "name": "武陵滑索与监测路线统计扩展",
            "version": "1.2.0",
            "author": "OK-EF Community",
            "description": "在本地汇总 28 条武陵环境监测拍照路线与弹性货组差价记录（零重启挂载）",
            "enabled": True,
        },
        {
            "id": "dijiang_shift_presets",
            "name": "帝江号排班轮换预设包",
            "version": "1.0.4",
            "author": "OK-EF Community",
            "description": "提供早晚双班次干员心情阈值与制造站线索优先级预设",
            "enabled": False,
        },
    ]
    for pl in plugins:
        (stage_dir / "plugins" / f"{pl['id']}.json").write_text(
            json.dumps(pl, ensure_ascii=False, indent=2), encoding="utf-8"
        )

    return stage_dir


class OkEfHarness:
    def __init__(self, stage_dir: pathlib.Path, ffmpeg_exe: str) -> None:
        self.stage_dir = stage_dir
        self.ffmpeg_exe = ffmpeg_exe
        self.pool = DibPool()
        self.proc: subprocess.Popen | None = None
        self.hwnd: int = 0
        self.sc: float = 2.0
        self.cur_x: float = 720.0
        self.cur_y: float = 450.0

    def launch(self) -> None:
        for cls in ("OkEfRotationAstModalWnd", "OkEfCombatDecisionWnd", "OkEfEndfieldTacticalMainWnd"):
            old = user32.FindWindowW(cls, None)
            if old:
                user32.PostMessageW(old, WM_CLOSE, 0, 0)
        time.sleep(0.4)

        self.proc = subprocess.Popen(
            [str(self.stage_dir / "ok-ef-lite.exe")],
            cwd=str(self.stage_dir),
        )
        for _ in range(50):
            time.sleep(0.1)
            self.hwnd = user32.FindWindowW("OkEfEndfieldTacticalMainWnd", None)
            if self.hwnd:
                break
        assert self.hwnd, "Failed to locate OkEfEndfieldTacticalMainWnd"

        dpi = user32.GetDpiForWindow(self.hwnd) or 192
        self.sc = dpi / 96.0
        target_w = int(round(OUT_W * self.sc))
        target_h = int(round(OUT_H * self.sc))

        # SWP_FRAMECHANGED triggers WM_NCCALCSIZE(wp=TRUE) now that GWLP_USERDATA is active,
        # making WindowRect == ClientRect == exact (1440 * sc, 900 * sc) physical pixels!
        user32.ShowWindow(self.hwnd, SW_RESTORE)
        user32.SetWindowPos(self.hwnd, 0, 140, 100, target_w, target_h, SWP_NOZORDER | SWP_FRAMECHANGED)
        time.sleep(0.25)

        rc = RECT()
        user32.GetClientRect(self.hwnd, ctypes.byref(rc))
        cw, ch = rc.right - rc.left, rc.bottom - rc.top
        assert cw == target_w and ch == target_h, f"Expected client {target_w}x{target_h}, got {cw}x{ch}"

        time.sleep(1.25)

    def shutdown(self) -> None:
        for cls in ("OkEfRotationAstModalWnd", "OkEfCombatDecisionWnd", "OkEfEndfieldTacticalMainWnd"):
            hw = user32.FindWindowW(cls, None)
            if hw:
                user32.PostMessageW(hw, WM_CLOSE, 0, 0)
        if self.proc:
            try:
                self.proc.wait(timeout=4.0)
            except subprocess.TimeoutExpired:
                self.proc.kill()
            self.proc = None
        self.pool.close()

    def find_ast_modal(self) -> int:
        hw = user32.FindWindowW("OkEfRotationAstModalWnd", None)
        return hw if (hw and user32.IsWindowVisible(hw)) else 0

    def find_combat_hud(self) -> int:
        hw = user32.FindWindowW("OkEfCombatDecisionWnd", None)
        return hw if (hw and user32.IsWindowVisible(hw)) else 0

    def subwindow_client_offset_dip(self, child_hwnd: int) -> tuple[int, int]:
        """Returns exact DIP offset of child_hwnd's client (0,0) relative to MainWindow's client (0,0)."""
        p_main = POINT(0, 0)
        p_sub = POINT(0, 0)
        user32.ClientToScreen(self.hwnd, ctypes.byref(p_main))
        user32.ClientToScreen(child_hwnd, ctypes.byref(p_sub))
        return int(round((p_sub.x - p_main.x) / self.sc)), int(round((p_sub.y - p_main.y) / self.sc))

    def position_combat_hud(self, hud_hwnd: int) -> tuple[int, int]:
        pt = POINT(0, 0)
        user32.ClientToScreen(self.hwnd, ctypes.byref(pt))
        dip_x, dip_y = 1022, 534
        user32.SetWindowPos(
            hud_hwnd, 0,
            pt.x + int(round(dip_x * self.sc)),
            pt.y + int(round(dip_y * self.sc)),
            0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE,
        )
        return dip_x, dip_y

    def dispatch_move(self, mx: float, my: float) -> None:
        modal = self.find_ast_modal()
        if modal:
            ox, oy = self.subwindow_client_offset_dip(modal)
            lp = makelparam((mx - ox) * self.sc, (my - oy) * self.sc)
            user32.PostMessageW(modal, WM_MOUSEMOVE, 0, lp)
        else:
            lp = makelparam(mx * self.sc, my * self.sc)
            user32.PostMessageW(self.hwnd, WM_MOUSEMOVE, 0, lp)

    def dispatch_action(self, act: str, mx: float, my: float) -> bool:
        modal = self.find_ast_modal()
        target = self.hwnd
        lx, ly = mx, my
        if modal:
            target = modal
            ox, oy = self.subwindow_client_offset_dip(modal)
            lx = mx - ox
            ly = my - oy

        lp = makelparam(lx * self.sc, ly * self.sc)
        if act == "click":
            user32.PostMessageW(target, WM_MOUSEMOVE, 0, lp)
            user32.PostMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, lp)
            user32.PostMessageW(target, WM_LBUTTONUP, 0, lp)
            return True
        if act == "esc":
            user32.PostMessageW(target, WM_KEYDOWN, VK_ESCAPE, 0)
            user32.PostMessageW(target, WM_KEYUP, VK_ESCAPE, 0)
            return False
        if act == "wheel_down":
            for _ in range(5):
                user32.PostMessageW(target, WM_MOUSEWHEEL, ((-120 & 0xFFFF) << 16), lp)
            return False
        if act == "wheel_up":
            for _ in range(5):
                user32.PostMessageW(target, WM_MOUSEWHEEL, ((120 & 0xFFFF) << 16), lp)
            return False
        return False

    def grab_composited_frame(self) -> np.ndarray:
        res = capture_hwnd_client_dip(self.pool, self.hwnd, self.sc)
        assert res is not None, "MainWindow capture returned None"
        frame, fw, fh = res
        assert fw == OUT_W and fh == OUT_H, f"Unexpected frame {fw}x{fh}"

        hud = self.find_combat_hud()
        if hud:
            hx, hy = self.position_combat_hud(hud)
            hud_res = capture_hwnd_client_dip(self.pool, hud, self.sc)
            if hud_res is not None:
                composite_subwindow(frame, hud_res[0], hx, hy, dim_backdrop=0.0)

        modal = self.find_ast_modal()
        if modal:
            ox, oy = self.subwindow_client_offset_dip(modal)
            modal_res = capture_hwnd_client_dip(self.pool, modal, self.sc)
            if modal_res is not None:
                composite_subwindow(frame, modal_res[0], ox, oy, dim_backdrop=0.45)

        return frame

    def save_screenshot(self, out_png: pathlib.Path) -> None:
        self.dispatch_move(18.0, 22.0)
        time.sleep(0.32)
        bgra = self.grab_composited_frame()
        rgb = bgra[..., [2, 1, 0]]
        out_png.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(rgb, mode="RGB").save(out_png, format="PNG", optimize=True)
        print(f"  [PNG] {out_png.name}: {out_png.stat().st_size:,} bytes")

    def click_instant(self, x_dip: float, y_dip: float, settle_s: float = 0.25) -> None:
        self.dispatch_move(x_dip, y_dip)
        time.sleep(0.05)
        self.dispatch_action("click", x_dip, y_dip)
        time.sleep(settle_s)

    def record_gif(
        self,
        out_gif: pathlib.Path,
        start_pos: tuple[float, float],
        steps: list[tuple[float, float, float, float, str]],
    ) -> None:
        out_gif.parent.mkdir(parents=True, exist_ok=True)
        raw_mp4 = self.stage_dir.parent / f"_tmp_{out_gif.stem}.mp4"
        if raw_mp4.exists():
            raw_mp4.unlink()

        ff = subprocess.Popen(
            [
                self.ffmpeg_exe, "-y",
                "-f", "rawvideo", "-pix_fmt", "bgra", "-s", f"{OUT_W}x{OUT_H}",
                "-r", str(GIF_FPS), "-i", "-",
                "-c:v", "libx264", "-pix_fmt", "yuv444p", "-crf", "10", "-preset", "ultrafast",
                "-loglevel", "error",
                str(raw_mp4),
            ],
            stdin=subprocess.PIPE,
        )
        assert ff.stdin is not None

        dt = 1.0 / GIF_FPS
        self.cur_x, self.cur_y = float(start_pos[0]), float(start_pos[1])
        self.dispatch_move(self.cur_x, self.cur_y)
        time.sleep(0.20)

        frame_idx = 0
        last_click_frame = -999
        t0 = time.perf_counter()

        def emit_frame(mx: float, my: float) -> None:
            nonlocal frame_idx
            self.dispatch_move(mx, my)
            target_t = t0 + (frame_idx + 1) * dt
            now = time.perf_counter()
            if target_t > now:
                time.sleep(target_t - now)
            frame = self.grab_composited_frame()
            ripple_age = (frame_idx - last_click_frame) / 8.0 if 0 <= (frame_idx - last_click_frame) < 8 else -1.0
            overlay_cursor_and_ripple(frame, mx, my, ripple_age)
            ff.stdin.write(frame.tobytes())
            frame_idx += 1

        for move_dur, hold_dur, tx, ty, act in steps:
            n_move = max(1, int(round(move_dur * GIF_FPS)))
            sx, sy = self.cur_x, self.cur_y
            for i in range(1, n_move + 1):
                u = ease_cubic(i / n_move)
                emit_frame(sx + (tx - sx) * u, sy + (ty - sy) * u)
            self.cur_x, self.cur_y = float(tx), float(ty)

            if self.dispatch_action(act, self.cur_x, self.cur_y):
                last_click_frame = frame_idx

            n_hold = max(1, int(round(hold_dur * GIF_FPS)))
            for _ in range(n_hold):
                emit_frame(self.cur_x, self.cur_y)

        ff.stdin.close()
        ff.wait(timeout=30)
        assert ff.returncode == 0, f"Intermediate MP4 encode failed for {out_gif.name}"

        vf = (
            f"fps={GIF_FPS},scale={GIF_W}:{GIF_H}:flags=lanczos,"
            "split[s0][s1];"
            "[s0]palettegen=max_colors=256:stats_mode=full:reserve_transparent=0[p];"
            "[s1][p]paletteuse=dither=bayer:bayer_scale=5:diff_mode=rectangle"
        )
        subprocess.run(
            [self.ffmpeg_exe, "-y", "-i", str(raw_mp4), "-vf", vf, "-loop", "0", "-loglevel", "error", str(out_gif)],
            check=True,
        )
        raw_mp4.unlink(missing_ok=True)
        print(
            f"  [GIF] {out_gif.name}: {out_gif.stat().st_size / 1024:.1f} KiB "
            f"({frame_idx} frames, {frame_idx / GIF_FPS:.2f}s, {GIF_W}x{GIF_H} @ {GIF_FPS}fps)"
        )


def main() -> None:
    parser = argparse.ArgumentParser(description="Render ok-ef-lite UI screenshots and interaction GIFs.")
    parser.add_argument(
        "--only",
        default="all",
        choices=[
            "all",
            "shots",
            "hero-overview-tour",
            "daily-pipeline-drawer",
            "combat-ast-and-hud",
            "theme-responsive-popover",
        ],
    )
    args = parser.parse_args()
    only = args.only

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    ffmpeg_exe = shutil.which("ffmpeg")
    assert ffmpeg_exe, "ffmpeg not found in PATH"

    shots_dir = repo_root / "docs" / "screenshots"
    gifs_dir = repo_root / "docs" / "gifs"
    shots_dir.mkdir(parents=True, exist_ok=True)
    gifs_dir.mkdir(parents=True, exist_ok=True)

    print(f"[1/3] Preparing isolated demo staging runtime (target={only})...")
    stage_dir = prepare_isolated_stage(repo_root)
    mock_game = MockEndfieldWindow()
    mock_game.start()

    harness = OkEfHarness(stage_dir, ffmpeg_exe)
    try:
        harness.launch()

        if only in ("all", "shots"):
            print("[2/3] Rendering 7 pixel-accurate workspace screenshots (1440x900)...")
            harness.click_instant(106, 100)
            harness.click_instant(309, 141)
            harness.save_screenshot(shots_dir / "ws01-system-capture.png")

            harness.click_instant(602, 141)
            harness.save_screenshot(shots_dir / "ws01-system-accounts.png")

            harness.click_instant(106, 150)
            harness.click_instant(688, 141)
            harness.save_screenshot(shots_dir / "ws02-daily-matrix-dark.png")

            harness.click_instant(106, 200)
            harness.click_instant(300, 141)
            harness.click_instant(1372, 211)
            harness.click_instant(1372, 295)
            harness.click_instant(775, 26)
            harness.save_screenshot(shots_dir / "ws03-operations-light.png")
            harness.click_instant(775, 26)
            harness.click_instant(1372, 211)
            harness.click_instant(1372, 295)

            harness.click_instant(106, 250)
            harness.click_instant(450, 141)
            harness.save_screenshot(shots_dir / "ws04-automation-scripts.png")

            harness.click_instant(106, 300)
            harness.click_instant(604, 141)
            harness.click_instant(557, 255)
            harness.click_instant(446, 141)
            harness.save_screenshot(shots_dir / "ws05-logs-diagnostics.png")
            if only == "all":
                time.sleep(3.8)

            harness.click_instant(106, 350)
            harness.save_screenshot(shots_dir / "ws06-plugins.png")

        if only in ("all", "hero-overview-tour"):
            harness.click_instant(106, 150)
            harness.click_instant(304, 141)
            harness.record_gif(
                gifs_dir / "hero-overview-tour.gif",
                start_pos=(760, 195),
                steps=[
                    (0.35, 0.45, 1206,  98, "none"),
                    (0.30, 0.40, 1344,  98, "none"),
                    (0.35, 0.85, 1189, 272, "none"),
                    (0.22, 0.75, 1254, 272, "click"),
                    (0.35, 0.65, 1363, 870, "click"),
                    (0.40, 0.45,  106, 200, "click"),
                    (0.32, 0.65,  430, 141, "click"),
                    (0.38, 0.75,  775,  26, "click"),
                    (0.38, 0.75,  106, 150, "click"),
                    (0.38, 0.55,  775,  26, "click"),
                ],
            )
            if only == "all":
                time.sleep(2.2)

        if only in ("all", "daily-pipeline-drawer"):
            harness.click_instant(106, 150)
            harness.click_instant(304, 141)
            harness.record_gif(
                gifs_dir / "daily-pipeline-drawer.gif",
                start_pos=(960, 140),
                steps=[
                    (0.32, 0.50, 1206,  98, "none"),
                    (0.35, 0.55,  434, 141, "click"),
                    (0.38, 0.95, 1189, 272, "none"),
                    (0.35, 0.80, 1206,  98, "click"),
                    (0.28, 0.55, 1180, 380, "wheel_down"),
                    (0.20, 0.40, 1180, 380, "wheel_up"),
                    (0.15, 0.35, 1180, 380, "esc"),
                    (0.32, 0.75, 1254, 272, "click"),
                    (0.35, 0.80, 1363, 870, "click"),
                ],
            )
            if only == "all":
                time.sleep(2.3)

        if only in ("all", "combat-ast-and-hud"):
            harness.click_instant(106, 200)
            harness.click_instant(430, 141)
            # Centered modal client offset on 1440x900: ~ (383, 188) with WS_EX_DLGMODALFRAME
            ox, oy = (OUT_W - 680) // 2 + 3, (OUT_H - 530) // 2 + 3
            harness.record_gif(
                gifs_dir / "combat-ast-and-hud.gif",
                start_pos=(860, 214),
                steps=[
                    (0.35, 0.40, 1185, 214, "none"),
                    (0.15, 0.60, 1185, 214, "click"),
                    (0.35, 0.40, ox + 127, oy + 384, "click"),
                    (0.28, 0.35, ox + 332, oy + 384, "click"),
                    (0.28, 0.35, ox + 545, oy + 384, "click"),
                    (0.28, 0.60, ox + 300, oy + 431, "click"),
                    (0.28, 0.55, ox + 112, oy + 431, "click"),
                    (0.30, 0.55, ox + 450, oy + 431, "click"),
                    (0.32, 0.65, ox + 605, oy + 497, "click"),
                    (0.35, 1.15, 1332, 214, "click"),
                    (0.30, 0.45, 1332, 214, "click"),
                ],
            )

        if only in ("all", "theme-responsive-popover"):
            harness.click_instant(106, 100)
            harness.click_instant(602, 141)
            harness.record_gif(
                gifs_dir / "theme-responsive-popover.gif",
                start_pos=(520, 120),
                steps=[
                    (0.35, 0.55,  338,  26, "click"),
                    (0.25, 0.35,  336,  68, "none"),
                    (0.22, 0.65,  336, 103, "click"),
                    (0.38, 0.75,  775,  26, "click"),
                    (0.38, 0.70,  106, 150, "click"),
                    (0.40, 0.80,  106, 880, "click"),
                    (0.30, 0.65,   24, 880, "click"),
                    (0.40, 0.65,  775,  26, "click"),
                ],
            )

        print("ALL_DOCS_MEDIA_RENDERED_OK")
    finally:
        harness.shutdown()
        mock_game.stop()
        for tmp_mp4 in (repo_root / "build").glob("_tmp_*.mp4"):
            tmp_mp4.unlink(missing_ok=True)
        shutil.rmtree(stage_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
