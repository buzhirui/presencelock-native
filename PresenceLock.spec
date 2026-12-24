# -*- mode: python ; coding: utf-8 -*-


from PyInstaller.utils.hooks import collect_all
_winrt_datas, _winrt_binaries, _winrt_hidden = [], [], []
for _mod in ('winrt', 'winrt.windows.media', 'winrt.windows.media.capture',
             'winrt.windows.media.capture.frames', 'winrt.windows.graphics.imaging',
             'winrt.windows.graphics.directx.direct3d11', 'winrt.windows.storage.streams',
             'winrt.windows.devices.enumeration'):
    _d, _b, _h = collect_all(_mod)
    _winrt_datas += _d
    _winrt_binaries += _b
    _winrt_hidden += _h
_ort_datas, _ort_binaries, _ort_hidden = collect_all('onnxruntime')

a = Analysis(
    ['app_entry.py'],
    pathex=[],
    binaries=_winrt_binaries + _ort_binaries,
    datas=[('app_icon.ico', '.'), ('C:/Users/admin/AppData/Roaming/Python/Python313/site-packages/cv2/data', 'cv2/data')] + _winrt_datas + _ort_datas,
    hiddenimports=['config_ui', 'presence_lock', 'main_ui', 'tray_icon', 'sample_learning', 'backend', 'ir_camera', 'screen_dim', 'gpu_select', 'yolo_runtime'] + _winrt_hidden + _ort_hidden,
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=[],
    noarchive=False,
    optimize=0,
)
pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name='PresenceLock',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=True,
    console=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
)
coll = COLLECT(
    exe,
    a.binaries,
    a.datas,
    strip=False,
    upx=True,
    upx_exclude=[],
    name='PresenceLock',
)
