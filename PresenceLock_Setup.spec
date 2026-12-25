# PresenceLock 2.1.15 · Native — PyInstaller 打包配置：将 setup_app.py 与 payload 打包为单文件 PresenceLock_Setup.exe
# 文件：PresenceLock_Setup.spec

# -*- mode: python ; coding: utf-8 -*-


a = Analysis(
    ['setup_app.py'],
    pathex=[],
    binaries=[],
    datas=[('dist/PresenceLock.zip', 'payload'), ('app_icon.ico', '.')],
    hiddenimports=['gpu_select', 'native_wizard'],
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
    a.binaries,
    a.datas,
    [],
    name='PresenceLock_Setup',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=True,
    upx_exclude=[],
    runtime_tmpdir=None,
    console=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
    icon=['app_icon.ico'],
)
