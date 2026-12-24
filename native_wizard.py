#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# 文件：native_wizard.py — Win32 原生安装向导（纯 ctypes Common Controls）：安装位置、模型档位与显卡选择
"""Windows 原生安装向导（Win32 Common Controls，纯 ctypes，免提权）。

替代 Electron 自绘向导：所有控件均为系统原生控件，自动跟随系统主题与字体，
窗口尺寸固定、位置全程不变。
"""

import ctypes
import os
import subprocess
import threading
from ctypes import wintypes

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
shell32 = ctypes.WinDLL("shell32", use_last_error=True)
ole32 = ctypes.WinDLL("ole32", use_last_error=True)
comctl32 = ctypes.WinDLL("comctl32", use_last_error=True)

# ------------------------------------------------------------------ 常量
WS_CHILD = 0x40000000
WS_VISIBLE = 0x10000000
WS_BORDER = 0x00800000
WS_TABSTOP = 0x00010000
WS_OVERLAPPED = 0x00000000
WS_CAPTION = 0x00C00000
WS_SYSMENU = 0x00080000
WS_MINIMIZEBOX = 0x00020000
WS_EX_DLGMODALFRAME = 0x00000001
WS_EX_CONTROLPARENT = 0x00010000

SS_LEFT = 0x0000
SS_CENTER = 0x0001
SS_RIGHT = 0x0002
SS_ICON = 0x0003
SS_ETCHEDHORZ = 0x0010
SS_NOPREFIX = 0x0080

BS_PUSHBUTTON = 0x0000
BS_DEFPUSHBUTTON = 0x0001
BS_AUTOCHECKBOX = 0x0003
BS_AUTORADIOBUTTON = 0x0009
BS_GROUPBOX = 0x0007

ES_AUTOHSCROLL = 0x0080
PBS_SMOOTH = 0x0001

WM_COMMAND = 0x0111
WM_CLOSE = 0x0010
WM_DESTROY = 0x0002
WM_PAINT = 0x000F
WM_CTLCOLORSTATIC = 0x0138
WM_SETFONT = 0x0030
WM_SETTEXT = 0x000C
WM_GETTEXT = 0x000D
WM_GETTEXTLENGTH = 0x000E
WM_ENABLE = 0x000A
WM_SHOWWINDOW = 0x0018
WM_USER = 0x0400
WM_APP_PROGRESS = WM_USER + 1
WM_APP_DONE = WM_USER + 2

BM_CLICK = 0x00F5
BM_GETCHECK = 0x00F0
BM_SETCHECK = 0x00F1
EM_SETSEL = 0x00B1
PBM_SETPOS = 0x0402
PBM_SETSTEP = 0x0404
STM_SETICON = 0x0170

COLOR_WINDOW = 5
COLOR_3DFACE = 15
COLOR_3DSHADOW = 16
COLOR_WINDOWTEXT = 8
COLOR_BTNTEXT = 18
NULL_BRUSH = 5
TRANSPARENT = 1
FW_NORMAL = 400
FW_BOLD = 700
DEFAULT_CHARSET = 1
CLEARTYPE_QUALITY = 5
IMAGE_ICON = 1
LR_LOADFROMFILE = 0x00000010
MB_OK = 0x00000000
MB_ICONERROR = 0x00000010
MB_ICONWARNING = 0x00000030
SW_HIDE = 0
SW_SHOW = 5
SW_SHOWNORMAL = 1
BIF_RETURNONLYFSDIRS = 0x00000001
BIF_NEWDIALOGSTYLE = 0x00000040

IDC_ARROW = 32512
IDOK = 1
IDCANCEL = 2
ICC_PROGRESS_CLASS = 0x00000020

# 控件 ID
ID_DIR_GROUP = 99
ID_DIR_DESC = 100
ID_DIR_EDIT = 101
ID_BTN_BROWSE = 102
ID_NEED_SPACE = 103
ID_FREE_SPACE = 104
ID_DIR_NOTE = 105
ID_MODEL_GROUP = 109
ID_MODEL_DESC = 110
ID_MODEL_NOTE = 111
ID_PRESET_BALANCED = 112
ID_PRESET_HIGH = 113
ID_ADDON_GROUP = 114
ID_PRESET_DESC = 115
ID_MODEL_CHECK_BASE = 120
ID_MODEL_TEXT_BASE = 130
ID_MODEL_SIZE_BASE = 140
ID_OPT_GROUP = 149
ID_OPT_DESC = 152
ID_OPT_DESKTOP = 150
ID_OPT_LAUNCH = 151
ID_READY_GROUP = 159
ID_READY_DESC = 162
ID_READY_SUMMARY = 160
ID_PROGRESS_TEXT = 170
ID_PROGRESS_BAR = 171
ID_PROGRESS_SUB = 172
ID_FINISH_GROUP = 179
ID_FINISH_DESC = 180
ID_OPT_RUN_FINISH = 181
ID_UNINSTALL_GROUP = 189
ID_UNINSTALL_DESC = 192
ID_UNINSTALL_DIR = 190
ID_WATERMARK = 200
ID_TITLE = 201
ID_SUBTITLE = 202
ID_BRAND = 203
ID_BTN_PREV = 300
ID_BTN_NEXT = 301
ID_BTN_CANCEL = 302
ID_HEADER_LINE = 210
ID_FOOTER_LINE = 211

LRESULT = ctypes.c_ssize_t
WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT,
                             wintypes.WPARAM, wintypes.LPARAM)


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.UINT), ("style", wintypes.UINT),
        ("lpfnWndProc", WNDPROC), ("cbClsExtra", ctypes.c_int),
        ("cbWndExtra", ctypes.c_int), ("hInstance", wintypes.HINSTANCE),
        ("hIcon", wintypes.HICON), ("hCursor", wintypes.HANDLE),
        ("hbrBackground", wintypes.HBRUSH), ("lpszMenuName", wintypes.LPCWSTR),
        ("lpszClassName", wintypes.LPCWSTR), ("hIconSm", wintypes.HICON),
    ]


class RECT(ctypes.Structure):
    _fields_ = [("left", wintypes.LONG), ("top", wintypes.LONG),
                ("right", wintypes.LONG), ("bottom", wintypes.LONG)]


class POINT(ctypes.Structure):
    _fields_ = [("x", wintypes.LONG), ("y", wintypes.LONG)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [
        ("hdc", wintypes.HDC), ("fErase", wintypes.BOOL),
        ("rcPaint", RECT), ("fRestore", wintypes.BOOL), ("fIncUpdate", wintypes.BOOL),
        ("rgbReserved", ctypes.c_ubyte * 32),
    ]


class LOGFONTW(ctypes.Structure):
    _fields_ = [
        ("lfHeight", wintypes.LONG), ("lfWidth", wintypes.LONG),
        ("lfEscapement", wintypes.LONG), ("lfOrientation", wintypes.LONG),
        ("lfWeight", wintypes.LONG), ("lfItalic", ctypes.c_ubyte),
        ("lfUnderline", ctypes.c_ubyte), ("lfStrikeOut", ctypes.c_ubyte),
        ("lfCharSet", ctypes.c_ubyte), ("lfOutPrecision", ctypes.c_ubyte),
        ("lfClipPrecision", ctypes.c_ubyte), ("lfQuality", ctypes.c_ubyte),
        ("lfPitchAndFamily", ctypes.c_ubyte), ("lfFaceName", wintypes.WCHAR * 32),
    ]


class INITCOMMONCONTROLSEX(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("dwICC", wintypes.DWORD)]


class BROWSEINFOW(ctypes.Structure):
    _fields_ = [
        ("hwndOwner", wintypes.HWND), ("pidlRoot", ctypes.c_void_p),
        ("pszDisplayName", wintypes.LPWSTR), ("lpszTitle", wintypes.LPCWSTR),
        ("ulFlags", wintypes.UINT), ("lpfn", ctypes.c_void_p),
        ("lParam", wintypes.LPARAM), ("iImage", ctypes.c_int),
    ]


# ------------------------------------------------------------------ API 签名
kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
kernel32.GetModuleHandleW.restype = wintypes.HANDLE
user32.SetProcessDPIAware.argtypes = []
user32.SetProcessDPIAware.restype = wintypes.BOOL
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.ShowWindow.restype = wintypes.BOOL
user32.UpdateWindow.argtypes = [wintypes.HWND]
user32.UpdateWindow.restype = wintypes.BOOL
user32.EnableWindow.argtypes = [wintypes.HWND, wintypes.BOOL]
user32.EnableWindow.restype = wintypes.BOOL
user32.InvalidateRect.argtypes = [wintypes.HWND, ctypes.c_void_p, wintypes.BOOL]
user32.InvalidateRect.restype = wintypes.BOOL
user32.DestroyIcon.argtypes = [wintypes.HICON]
user32.DestroyIcon.restype = wintypes.BOOL
user32.TranslateMessage.argtypes = [ctypes.POINTER(wintypes.MSG)]
user32.TranslateMessage.restype = wintypes.BOOL
user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
user32.DispatchMessageW.restype = LRESULT
user32.CreateWindowExW.argtypes = [
    wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
    wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID,
]
user32.CreateWindowExW.restype = wintypes.HWND
user32.RegisterClassExW.argtypes = [ctypes.POINTER(WNDCLASSEXW)]
user32.RegisterClassExW.restype = wintypes.ATOM
user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT,
                                  wintypes.WPARAM, wintypes.LPARAM]
user32.DefWindowProcW.restype = LRESULT
user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT,
                                wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageW.restype = LRESULT
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT,
                                wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
user32.GetMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND,
                               wintypes.UINT, wintypes.UINT]
user32.GetMessageW.restype = wintypes.BOOL
user32.LoadImageW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT,
                              ctypes.c_int, ctypes.c_int, wintypes.UINT]
user32.LoadImageW.restype = wintypes.HANDLE
user32.GetSysColorBrush.argtypes = [ctypes.c_int]
user32.GetSysColorBrush.restype = wintypes.HBRUSH
user32.GetSysColor.argtypes = [ctypes.c_int]
user32.GetSysColor.restype = wintypes.DWORD
gdi32.SetBkMode.argtypes = [wintypes.HDC, ctypes.c_int]
gdi32.SetTextColor.argtypes = [wintypes.HDC, wintypes.COLORREF]
user32.FillRect.argtypes = [wintypes.HDC, ctypes.POINTER(RECT), wintypes.HBRUSH]
user32.BeginPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
user32.BeginPaint.restype = wintypes.HDC
user32.EndPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(RECT)]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(RECT)]
user32.AdjustWindowRectEx.argtypes = [ctypes.POINTER(RECT), wintypes.DWORD,
                                      wintypes.BOOL, wintypes.DWORD]
user32.AdjustWindowRectEx.restype = wintypes.BOOL
gdi32.GetStockObject.argtypes = [ctypes.c_int]
gdi32.GetStockObject.restype = wintypes.HGDIOBJ
user32.ClientToScreen.argtypes = [wintypes.HWND, ctypes.POINTER(POINT)]
user32.GetDC.argtypes = [wintypes.HWND]
user32.GetDC.restype = wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
gdi32.GetDeviceCaps.argtypes = [wintypes.HDC, ctypes.c_int]
gdi32.GetDeviceCaps.restype = ctypes.c_int
user32.GetSystemMetrics.argtypes = [ctypes.c_int]
user32.GetSystemMetrics.restype = ctypes.c_int
user32.LoadCursorW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR]
user32.LoadCursorW.restype = wintypes.HANDLE
user32.MessageBoxW.argtypes = [wintypes.HWND, wintypes.LPCWSTR,
                               wintypes.LPCWSTR, wintypes.UINT]
user32.MessageBoxW.restype = ctypes.c_int
user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.PostQuitMessage.argtypes = [ctypes.c_int]
user32.SetFocus.argtypes = [wintypes.HWND]
user32.SetFocus.restype = wintypes.HWND
user32.GetDlgItem.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetDlgItem.restype = wintypes.HWND
user32.GetWindowTextLengthW.argtypes = [wintypes.HWND]
user32.GetWindowTextLengthW.restype = ctypes.c_int
user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
gdi32.CreateFontW.argtypes = [
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    wintypes.LPCWSTR,
]
gdi32.CreateFontW.restype = wintypes.HFONT
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
shell32.SHBrowseForFolderW.argtypes = [ctypes.POINTER(BROWSEINFOW)]
shell32.SHBrowseForFolderW.restype = ctypes.c_void_p
shell32.SHGetPathFromIDListW.argtypes = [ctypes.c_void_p, wintypes.LPWSTR]
shell32.SHGetPathFromIDListW.restype = wintypes.BOOL
ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
comctl32.InitCommonControlsEx.argtypes = [ctypes.POINTER(INITCOMMONCONTROLSEX)]
comctl32.InitCommonControlsEx.restype = wintypes.BOOL


# 设置 Win32 控件文本
def _set_text(hwnd, text):
    buf = ctypes.create_unicode_buffer(str(text or ""))
    ptr = ctypes.cast(buf, ctypes.c_void_p).value or 0
    user32.SendMessageW(hwnd, WM_SETTEXT, 0, ptr)


# 读取 Win32 控件文本
def _get_text(hwnd):
    n = user32.GetWindowTextLengthW(hwnd)
    buf = ctypes.create_unicode_buffer(n + 1)
    user32.GetWindowTextW(hwnd, buf, n + 1)
    return buf.value


# 读取复选框/单选框选中状态
def _checked(hwnd):
    return user32.SendMessageW(hwnd, BM_GETCHECK, 0, 0) == 1


# 设置复选框/单选框选中状态
def _set_checked(hwnd, on):
    user32.SendMessageW(hwnd, BM_SETCHECK, 1 if on else 0, 0)


# 创建指定高度与粗细的系统字体
def _font(height, bold=False):
    return gdi32.CreateFontW(-height, 0, 0, 0, FW_BOLD if bold else FW_NORMAL,
                             0, 0, 0, DEFAULT_CHARSET, 0, 0, 0,
                             CLEARTYPE_QUALITY, "Segoe UI")


# 弹出文件夹选择对话框
def _browse_folder(hwnd, current):
    info = BROWSEINFOW()
    info.hwndOwner = hwnd
    info.lpszTitle = "选择安装目录"
    info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE
    pidl = shell32.SHBrowseForFolderW(ctypes.byref(info))
    if not pidl:
        return ""
    try:
        buf = ctypes.create_unicode_buffer(1024)
        if shell32.SHGetPathFromIDListW(pidl, buf):
            return buf.value
    finally:
        ole32.CoTaskMemFree(pidl)
    return current


class NativeWizard:
    """标准 Win32 多步安装向导。"""

    WIDTH = 540
    HEIGHT = 560
    HEADER_H = 74
    FOOTER_Y = 512

    # 初始化向导上下文与控件表
    def __init__(self, ctx):
        self.ctx = ctx  # 由 setup_app 提供的回调与数据字典
        self.hwnd = None
        self.controls = {}
        self.step_controls = {}
        self.step = "dir"
        self.busy = False
        self.done = False
        self.error = ""
        self.fonts = []
        self.hicon = None
        self.worker = None
        self._wndproc_ref = WNDPROC(self._wndproc)

    # -------------------------------------------------------------- 创建
    def run(self):
        try:
            user32.SetProcessDPIAware()
        except Exception:
            pass
        icc = INITCOMMONCONTROLSEX(ctypes.sizeof(INITCOMMONCONTROLSEX), ICC_PROGRESS_CLASS)
        comctl32.InitCommonControlsEx(ctypes.byref(icc))

        hinst = ctypes.cast(kernel32.GetModuleHandleW(None), wintypes.HINSTANCE)
        cls = WNDCLASSEXW()
        cls.cbSize = ctypes.sizeof(WNDCLASSEXW)
        cls.style = 0
        cls.lpfnWndProc = self._wndproc_ref
        cls.hInstance = hinst
        cls.hCursor = user32.LoadCursorW(None, ctypes.cast(IDC_ARROW, wintypes.LPCWSTR))
        cls.hbrBackground = user32.GetSysColorBrush(COLOR_3DFACE)
        cls.lpszClassName = "PresenceLockNativeSetup"
        user32.RegisterClassExW(ctypes.byref(cls))

        style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX
        exstyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT
        outer = RECT(0, 0, self.WIDTH, self.HEIGHT)
        user32.AdjustWindowRectEx(ctypes.byref(outer), style, False, exstyle)
        win_w = outer.right - outer.left
        win_h = outer.bottom - outer.top
        sw, sh = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
        x = max(0, (sw - win_w) // 2)
        y = max(0, (sh - win_h) // 2)
        hwnd = user32.CreateWindowExW(
            exstyle,
            cls.lpszClassName,
            self.ctx.get("title", "PresenceLock 安装"),
            style,
            x, y, win_w, win_h, None, None, hinst, None,
        )
        if not hwnd:
            raise OSError("无法创建安装向导窗口")
        self.hwnd = hwnd
        self._build()
        self.show_step("dir")
        user32.ShowWindow(hwnd, SW_SHOWNORMAL)
        user32.UpdateWindow(hwnd)

        msg = wintypes.MSG()
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            user32.TranslateMessage(ctypes.byref(msg))
            user32.DispatchMessageW(ctypes.byref(msg))
        for f in self.fonts:
            gdi32.DeleteObject(f)
        if self.hicon:
            user32.DestroyIcon(self.hicon)
        return 0

    # 向当前步骤添加一个原生控件
    def _add(self, cls_name, text, x, y, w, h, style=0, cid=None, font=None):
        hwnd = user32.CreateWindowExW(
            0, cls_name, text,
            WS_CHILD | WS_VISIBLE | style,
            x, y, w, h,
            self.hwnd, ctypes.cast(cid or 0, wintypes.HMENU),
            ctypes.cast(kernel32.GetModuleHandleW(None), wintypes.HINSTANCE), None,
        )
        if hwnd and font:
            user32.SendMessageW(hwnd, WM_SETFONT, font, 1)
        if cid:
            self.controls[cid] = hwnd
        return hwnd

    # 添加静态文本标签
    def _label(self, text, x, y, w, h, cid=None, font=None, style=SS_LEFT | SS_NOPREFIX):
        return self._add("STATIC", text, x, y, w, h, style, cid, font)

    # 添加分组框
    def _group(self, text, x, y, w, h, font=None, cid=None):
        return self._add("BUTTON", text, x, y, w, h, BS_GROUPBOX, cid, font)

    # 添加按钮控件
    def _button(self, text, x, y, w, h, cid, font=None, style=BS_PUSHBUTTON | WS_TABSTOP):
        return self._add("BUTTON", text, x, y, w, h, style, cid, font)

    # 添加复选框
    def _check(self, text, x, y, w, h, cid, font=None):
        return self._add("BUTTON", text, x, y, w, h,
                         BS_AUTOCHECKBOX | WS_TABSTOP, cid, font)

    # 添加单选按钮
    def _radio(self, text, x, y, w, h, cid, font=None):
        return self._add("BUTTON", text, x, y, w, h,
                         BS_AUTORADIOBUTTON | WS_TABSTOP, cid, font)

    # 添加单行编辑框
    def _edit(self, text, x, y, w, h, cid, font=None):
        return self._add("EDIT", text, x, y, w, h,
                         WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, cid, font)

    # 登记当前步骤需要显示/隐藏的控件 ID
    def _set_step_controls(self, name, ids):
        self.step_controls[name] = list(ids)

    # 构建全部安装向导步骤的控件
    def _build(self):
        hdc = user32.GetDC(None)
        dpi = gdi32.GetDeviceCaps(hdc, 88) or 96  # LOGPIXELSX
        user32.ReleaseDC(None, hdc)
        scale = max(1.0, dpi / 96.0)
        f_normal = _font(round(12 * scale))
        f_small = _font(round(11 * scale))
        f_title = _font(round(15 * scale), True)
        self.fonts.extend([f_normal, f_small, f_title])

        # 顶部标题区
        self._label(self.ctx.get("title", "PresenceLock 安装"), 20, 13, 420, 24,
                    ID_TITLE, f_title)
        self._label(self.ctx.get("subtitle", ""), 20, 41, 420, 24,
                    ID_SUBTITLE, f_normal)
        self._label("", 470, 13, 48, 48, ID_BRAND, None, SS_ICON)
        icon_path = self.ctx.get("icon")
        if icon_path and os.path.isfile(icon_path):
            self.hicon = user32.LoadImageW(None, icon_path, IMAGE_ICON, 48, 48,
                                           LR_LOADFROMFILE)
            if self.hicon:
                user32.SendMessageW(self.controls[ID_BRAND], STM_SETICON,
                                    self.hicon, 0)

        # 底部区域
        self._label(f"PresenceLock {self.ctx.get('version', '1.0.0')}",
                    20, 526, 200, 20, ID_WATERMARK, f_small)
        self._button("< 上一步(P)", 264, 522, 84, 26, ID_BTN_PREV, f_normal)
        self._button("下一步(N) >", 354, 522, 92, 26, ID_BTN_NEXT, f_normal,
                     BS_DEFPUSHBUTTON | WS_TABSTOP)
        self._button("取消(C)", 452, 522, 68, 26, ID_BTN_CANCEL, f_normal)

        # step-dir
        self._label("", 20, 90, 500, 65, ID_DIR_DESC, f_normal)
        self._group("安装目录", 20, 162, 500, 104, f_normal, ID_DIR_GROUP)
        self._edit("", 32, 190, 372, 25, ID_DIR_EDIT, f_normal)
        self._button("浏览(B)...", 412, 190, 96, 25, ID_BTN_BROWSE, f_normal)
        self._label("所需空间：--", 32, 226, 220, 20, ID_NEED_SPACE, f_normal)
        self._label("可用空间：--", 260, 226, 240, 20, ID_FREE_SPACE, f_normal)
        self._label("漏检留样与日志将自动避开 U 盘 / 移动磁盘，保存在固定磁盘",
                    32, 247, 470, 18, ID_DIR_NOTE, f_small)
        self._set_step_controls("dir", [
            ID_DIR_DESC, ID_DIR_GROUP, ID_DIR_EDIT, ID_BTN_BROWSE,
            ID_NEED_SPACE, ID_FREE_SPACE, ID_DIR_NOTE,
        ])

        # step-models
        self._label("选择一键推荐方案，或在下方按需增补组件。首次启动程序时自动下载勾选项，"
                    "未安装的组件不会出现在主界面的检测组合中。",
                    20, 82, 500, 40, ID_MODEL_DESC, f_normal)
        self._group("一键推荐方案", 20, 126, 500, 100, f_normal, ID_MODEL_GROUP)
        self._radio("均衡 · 少误判（推荐）", 36, 150, 460, 22,
                    ID_PRESET_BALANCED, f_normal)
        _set_checked(self.controls[ID_PRESET_BALANCED], True)
        self._label("YOLOv8 + YuNet 双通道 AND，误报低、CPU 占用最低",
                    54, 174, 440, 20, ID_PRESET_DESC, f_small)
        self._radio("高召回 · 抗背身 / 侧脸", 36, 198, 460, 22,
                    ID_PRESET_HIGH, f_normal)

        self._group("按需增补组件", 20, 232, 500, 246, f_normal, ID_ADDON_GROUP)
        model_ids = []
        keys = self.ctx.get("available_models", [])
        core_set = set(self.ctx.get("core_models", []))
        catalog = self.ctx.get("model_catalog", {})
        for idx, key in enumerate(keys):
            m = catalog.get(key)
            if not m:
                continue
            y = 252 + idx * 44
            cid = ID_MODEL_CHECK_BASE + idx
            # 复选框与说明文字留 2px 间隙，避免按钮重绘用背景填充削掉说明文字顶部
            self._check(m["label"], 32, y, 360, 20, cid, f_normal)
            _set_checked(self.controls[cid], key in core_set)
            self._label(m.get("desc", ""), 54, y + 22, 440, 20,
                        ID_MODEL_TEXT_BASE + idx, f_small, SS_NOPREFIX)
            size_txt = (f"{m['size'] / 1048576:.1f} MB" if m["size"] else "0 MB")
            self._label(size_txt, 400, y, 100, 20,
                        ID_MODEL_SIZE_BASE + idx, f_small, SS_RIGHT | SS_NOPREFIX)
            model_ids.extend([cid, ID_MODEL_TEXT_BASE + idx, ID_MODEL_SIZE_BASE + idx])
        self._label("", 20, 480, 500, 30, ID_MODEL_NOTE, f_small)
        self._set_step_controls("models", [ID_MODEL_DESC, ID_MODEL_GROUP, ID_ADDON_GROUP,
                                           ID_PRESET_BALANCED, ID_PRESET_HIGH,
                                           ID_PRESET_DESC, ID_MODEL_NOTE] + model_ids)

        # step-options
        self._label("选择附加任务，然后点击「下一步(N)」继续。", 20, 92, 500, 36,
                    ID_OPT_DESC, f_normal)
        self._group("附加任务", 20, 148, 500, 100, f_normal, ID_OPT_GROUP)
        self._check("创建桌面快捷方式", 36, 180, 460, 22, ID_OPT_DESKTOP, f_normal)
        self._check("安装完成后运行 PresenceLock", 36, 212, 460, 22,
                    ID_OPT_LAUNCH, f_normal)
        _set_checked(self.controls[ID_OPT_DESKTOP], True)
        _set_checked(self.controls[ID_OPT_LAUNCH], True)
        self._set_step_controls("options", [ID_OPT_DESC, ID_OPT_GROUP,
                                            ID_OPT_DESKTOP, ID_OPT_LAUNCH])

        # step-ready
        self._label("安装程序已准备好开始安装 PresenceLock。点击「安装(I)」开始安装。",
                    20, 92, 500, 40, ID_READY_DESC, f_normal)
        self._group("安装设置", 20, 148, 500, 160, f_normal, ID_READY_GROUP)
        self._label("", 36, 180, 460, 120, ID_READY_SUMMARY, f_normal)
        self._set_step_controls("ready", [ID_READY_DESC, ID_READY_GROUP,
                                          ID_READY_SUMMARY])

        # step-progress
        self._label("正在安装，请稍候…", 20, 96, 500, 40, ID_PROGRESS_TEXT, f_normal)
        self._add("msctls_progress32", "", 20, 154, 500, 18,
                  WS_BORDER | PBS_SMOOTH, ID_PROGRESS_BAR)
        self._label("", 20, 184, 500, 60, ID_PROGRESS_SUB, f_small)
        self._set_step_controls("progress", [ID_PROGRESS_TEXT,
                                             ID_PROGRESS_BAR, ID_PROGRESS_SUB])

        # step-finish
        self._label("", 20, 92, 500, 60, ID_FINISH_DESC, f_normal)
        self._group("完成安装", 20, 164, 500, 80, f_normal, ID_FINISH_GROUP)
        self._check("运行 PresenceLock", 36, 196, 460, 22,
                    ID_OPT_RUN_FINISH, f_normal)
        self._set_step_controls("finish", [ID_FINISH_DESC, ID_FINISH_GROUP,
                                           ID_OPT_RUN_FINISH])
        self._set_step_controls("uninstall_done", [ID_FINISH_DESC])

        # step-uninstall / uninstall_progress / uninstall_done
        self._label("安装程序将从以下目录卸载 PresenceLock。漏检样本与日志目录不会被删除。"
                    "点击「卸载(U)」继续。", 20, 92, 500, 60, ID_UNINSTALL_DESC, f_normal)
        self._group("安装目录", 20, 164, 500, 80, f_normal, ID_UNINSTALL_GROUP)
        self._label("", 36, 196, 460, 40, ID_UNINSTALL_DIR, f_normal)
        self._set_step_controls("uninstall", [ID_UNINSTALL_DESC, ID_UNINSTALL_GROUP,
                                              ID_UNINSTALL_DIR])

    # -------------------------------------------------------------- 步骤
    def show_step(self, name):
        self.step = name
        for ids in self.step_controls.values():
            for cid in ids:
                user32.ShowWindow(self.controls[cid], SW_HIDE)
        for cid in self.step_controls.get(name, []):
            user32.ShowWindow(self.controls[cid], SW_SHOW)
        user32.InvalidateRect(self.hwnd, None, True)

        steps = self.ctx["steps"]
        cfg = steps[name]
        _set_text(self.controls[ID_TITLE], cfg["title"])
        _set_text(self.controls[ID_SUBTITLE], cfg["sub"])

        user32.ShowWindow(self.controls[ID_BTN_PREV], SW_HIDE if not cfg["prev"] else SW_SHOW)
        user32.EnableWindow(self.controls[ID_BTN_PREV], 1 if (cfg["prev"] and not self.busy) else 0)
        if cfg["next"]:
            user32.ShowWindow(self.controls[ID_BTN_NEXT], SW_SHOW)
            label = "重试" if (name == "progress" and self.error) else cfg["next"]
            _set_text(self.controls[ID_BTN_NEXT], label)
            user32.EnableWindow(self.controls[ID_BTN_NEXT], 0 if self.busy else 1)
        else:
            user32.ShowWindow(self.controls[ID_BTN_NEXT], SW_HIDE)
        user32.EnableWindow(self.controls[ID_BTN_CANCEL], 0 if self.busy else 1)

        if name == "dir":
            _set_text(self.controls[ID_DIR_DESC], self.ctx.get("dir_desc", ""))
            _set_text(self.controls[ID_DIR_EDIT], self.ctx.get("install_dir", ""))
            self.refresh_disk()
        elif name == "models":
            self.sync_models()
        elif name == "ready":
            _set_text(self.controls[ID_READY_SUMMARY], self.ready_summary())
        elif name == "finish":
            fd = self.ctx.get("finish_desc", "安装完成。")
            _set_text(self.controls[ID_FINISH_DESC], fd() if callable(fd) else fd)
            _set_checked(self.controls[ID_OPT_RUN_FINISH],
                         _checked(self.controls[ID_OPT_LAUNCH]))
            user32.ShowWindow(self.controls[ID_OPT_RUN_FINISH],
                              SW_SHOW if self.ctx.get("can_launch", True) else SW_HIDE)
        elif name == "uninstall":
            _set_text(self.controls[ID_UNINSTALL_DIR], self.ctx.get("uninstall_dir", ""))
        elif name == "uninstall_done":
            _set_text(self.controls[ID_FINISH_DESC],
                      "卸载完成，PresenceLock 已从计算机中移除。\n漏检样本目录未被删除。")

    # 刷新目标分区可用空间显示
    def refresh_disk(self):
        d = _get_text(self.controls[ID_DIR_EDIT]).strip()
        info = self.ctx["disk_info"](d)
        _set_text(self.controls[ID_NEED_SPACE], f"所需空间：{info['required_mb']:.1f} MB")
        _set_text(self.controls[ID_FREE_SPACE], f"可用空间：{info['free_gb']:.1f} GB")

    # 返回用户在向导中勾选的模型档位
    def selected_models(self):
        keys = self.ctx.get("available_models", [])
        out = []
        for idx, key in enumerate(keys):
            cid = ID_MODEL_CHECK_BASE + idx
            if cid in self.controls and _checked(self.controls[cid]):
                out.append(key)
        return out

    # 按推荐预设同步模型勾选状态
    def _apply_preset(self, preset):
        keys = self.ctx.get("available_models", [])
        addon_set = set(self.ctx.get("addon_models", ()))
        for idx, key in enumerate(keys):
            cid = ID_MODEL_CHECK_BASE + idx
            if cid not in self.controls or key not in addon_set:
                continue
            want = preset == "high_recall" and key in ("scrfd", "pose")
            _set_checked(self.controls[cid], want)
        self.sync_models()

    # 根据显卡档位与预设同步模型列表
    def sync_models(self):
        keys = self.ctx.get("available_models", [])
        addon_set = set(self.ctx.get("addon_models", ()))
        selected = self.selected_models()
        chosen_addons = {k for k in selected if k in addon_set}
        if not chosen_addons:
            preset = "balanced"
        elif {"scrfd", "pose"} <= chosen_addons:
            preset = "high_recall"
        else:
            preset = "custom"
        _set_checked(self.controls[ID_PRESET_BALANCED], preset == "balanced")
        _set_checked(self.controls[ID_PRESET_HIGH], preset == "high_recall")
        catalog = self.ctx.get("model_catalog", {})
        seen, size = set(), 0
        for k in selected:
            f = catalog.get(k, {}).get("file")
            if f and f not in seen:
                seen.add(f)
                size += int(catalog[k]["size"])
        gpus = self.ctx.get("gpus", {})
        parts = []
        if gpus.get("discrete"):
            parts.append(f"独显：{gpus['discrete']['name']}")
        if gpus.get("integrated"):
            parts.append(f"集显：{gpus['integrated']['name']}")
        preset_txt = {"balanced": "均衡（少误判）",
                      "high_recall": "高召回（抗背身/侧脸）",
                      "custom": "自定义组合"}[preset]
        note = (("；".join(parts) if parts else "未检测到独立 / 集成显卡") +
                f"。当前：{preset_txt}，首次启动需下载约 {size / 1048576:.1f} MB。")
        _set_text(self.controls[ID_MODEL_NOTE], note)
        core_keys = set(self.ctx.get("core_models", ()))
        user32.EnableWindow(self.controls[ID_BTN_NEXT],
                            1 if any(k in core_keys for k in selected) else 0)

    # 生成安装前确认页的摘要文本
    def ready_summary(self):
        selected = self.selected_models()
        catalog = self.ctx["model_catalog"]
        chosen = "、".join(catalog[k]["label"].split("（")[0] for k in selected)
        seen, size = set(), 0
        for k in selected:
            f = catalog[k]["file"]
            if f not in seen:
                seen.add(f)
                size += int(catalog[k]["size"])
        return self.ctx["ready_summary"](
            chosen, size / 1048576,
            _checked(self.controls[ID_OPT_DESKTOP]),
            _checked(self.controls[ID_OPT_LAUNCH]),
        )

    # 更新安装进度条与提示文本
    def set_progress(self, text, pct=None):
        if text:
            _set_text(self.controls[ID_PROGRESS_TEXT], text)
        if pct is not None:
            user32.SendMessageW(self.controls[ID_PROGRESS_BAR],
                                PBM_SETPOS, max(0, min(100, int(pct))), 0)

    # 处理「下一步」按钮点击
    def _on_next(self):
        if self.busy:
            return
        step = self.step
        if step == "dir":
            d = _get_text(self.controls[ID_DIR_EDIT]).strip()
            if not d:
                user32.MessageBoxW(self.hwnd, "请选择安装目录。", "PresenceLock 安装",
                                   MB_OK | MB_ICONWARNING)
                return
            self.ctx["install_dir"] = d
            self.show_step("models")
        elif step == "models":
            if not self.selected_models():
                return
            self.show_step("options")
        elif step == "options":
            self.show_step("ready")
        elif step == "ready":
            self._start_worker("install")
        elif step == "finish":
            if (_checked(self.controls[ID_OPT_RUN_FINISH]) and
                    _checked(self.controls[ID_OPT_LAUNCH])):
                exe = os.path.join(self.ctx["install_dir"], "PresenceLock.exe")
                if os.path.isfile(exe):
                    subprocess.Popen([exe], cwd=os.path.dirname(exe))
            self.done = True
            user32.PostMessageW(self.hwnd, WM_CLOSE, 0, 0)
        elif step == "uninstall":
            self._start_worker("uninstall")
        elif step == "uninstall_done":
            self.done = True
            user32.PostMessageW(self.hwnd, WM_CLOSE, 0, 0)
        elif step == "progress" and self.error:
            self._start_worker("install")

    # 处理「上一步」按钮点击
    def _on_prev(self):
        if self.busy:
            return
        if self.step == "models":
            self.show_step("dir")
        elif self.step == "options":
            self.show_step("models")
        elif self.step == "ready":
            self.show_step("options")

    # 在后台线程启动安装或卸载任务
    def _start_worker(self, action):
        self.busy = True
        self.error = ""
        self.ctx["install_dir"] = (self.ctx.get("install_dir") or
                                   _get_text(self.controls[ID_DIR_EDIT]).strip())
        self.show_step("uninstall_progress" if action == "uninstall" else "progress")
        self.set_progress("正在准备…", 2)

        # 解析安装目标路径
        def target():
            try:
                if action == "install":
                    self.ctx["do_install"](
                        self.ctx["install_dir"],
                        desktop=_checked(self.controls[ID_OPT_DESKTOP]),
                        models=self.selected_models(),
                        progress=self.set_progress,
                    )
                else:
                    self.ctx["do_uninstall"](self.ctx["install_dir"])
                ok = True
                err = ""
            except Exception as exc:
                ok = False
                err = str(exc)
            self.error = err
            user32.PostMessageW(self.hwnd, WM_APP_DONE, 1 if ok else 0, 0)

        self.worker = threading.Thread(target=target, daemon=True)
        self.worker.start()

    # 原生向导窗口过程：处理控件通知与进度消息
    def _wndproc(self, hwnd, msg, wparam, lparam):
        if msg == WM_CTLCOLORSTATIC:
            gdi32.SetBkMode(wintypes.HDC(wparam), TRANSPARENT)
            rect = RECT()
            user32.GetWindowRect(wintypes.HWND(lparam), ctypes.byref(rect))
            origin = POINT(0, 0)
            user32.ClientToScreen(hwnd, ctypes.byref(origin))
            if rect.top - origin.y < self.HEADER_H:
                return user32.GetSysColorBrush(COLOR_WINDOW)
            return user32.GetSysColorBrush(COLOR_3DFACE)
        if msg == WM_PAINT:
            ps = PAINTSTRUCT()
            hdc = user32.BeginPaint(hwnd, ctypes.byref(ps))
            face = user32.GetSysColorBrush(COLOR_3DFACE)
            r = RECT(0, 0, self.WIDTH, self.HEIGHT)
            user32.FillRect(hdc, ctypes.byref(r), face)
            hr = RECT(0, 0, self.WIDTH, self.HEADER_H)
            user32.FillRect(hdc, ctypes.byref(hr), user32.GetSysColorBrush(COLOR_WINDOW))
            line = user32.GetSysColorBrush(COLOR_3DSHADOW)
            r2 = RECT(0, self.HEADER_H, self.WIDTH, self.HEADER_H + 1)
            user32.FillRect(hdc, ctypes.byref(r2), line)
            r3 = RECT(0, self.FOOTER_Y, self.WIDTH, self.FOOTER_Y + 1)
            user32.FillRect(hdc, ctypes.byref(r3), line)
            user32.EndPaint(hwnd, ctypes.byref(ps))
            return 0
        if msg == WM_COMMAND:
            cid = wparam & 0xFFFF
            if cid == ID_BTN_NEXT:
                self._on_next()
            elif cid == ID_BTN_PREV:
                self._on_prev()
            elif cid == ID_BTN_CANCEL:
                user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            elif cid == ID_BTN_BROWSE:
                d = _browse_folder(hwnd, _get_text(self.controls[ID_DIR_EDIT]))
                if d:
                    _set_text(self.controls[ID_DIR_EDIT], d)
                    self.refresh_disk()
            elif cid == ID_DIR_EDIT and (wparam >> 16) == 0x0300:  # EN_CHANGE
                self.refresh_disk()
            elif cid == ID_PRESET_BALANCED:
                self._apply_preset("balanced")
            elif cid == ID_PRESET_HIGH:
                self._apply_preset("high_recall")
            elif ID_MODEL_CHECK_BASE <= cid < ID_MODEL_SIZE_BASE:
                self.sync_models()
            return 0
        if msg == WM_APP_PROGRESS:
            return 0
        if msg == WM_APP_DONE:
            ok = bool(wparam)
            self.busy = False
            if not ok:
                _set_text(self.controls[ID_PROGRESS_TEXT], "操作失败")
                _set_text(self.controls[ID_PROGRESS_SUB], self.error or "未知错误")
                self.show_step("progress")
                user32.MessageBoxW(hwnd, self.error or "安装失败", "PresenceLock 安装",
                                   MB_OK | MB_ICONERROR)
            else:
                self.show_step("finish" if self.step == "progress" else "uninstall_done")
            return 0
        if msg == WM_CLOSE:
            if self.busy:
                return 0
            user32.DestroyWindow(hwnd)
            return 0
        if msg == WM_DESTROY:
            user32.PostQuitMessage(0)
            return 0
        return user32.DefWindowProcW(hwnd, msg, wparam, lparam)


# 对外入口：运行原生安装向导
def run_native_wizard(ctx):
    return NativeWizard(ctx).run()
