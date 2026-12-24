const { app, BrowserWindow, Tray, Menu, ipcMain, dialog, shell, screen, nativeTheme } = require('electron');
const { spawn, execFileSync } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

let win = null;
let tray = null;
let backend = null;
let quitting = false;
let enabled = true;
let dimOverlays = [];
let dimOverlayOn = false;
let sampleDir = resolveSampleDir();
let logPath = path.join(sampleDir, 'presence_lock.log');
let backendCmdQueue = [];
let backendReady = false;
let startupTimer = null;

const isDev = !app.isPackaged;
const iconPath = path.join(__dirname, 'app_icon.ico');

// 安装向导模式：由免提权安装器拉起，复用 Electron 渲染但完全独立
if (process.argv.includes('--installer-ui')) {
  require('./installer_main.js');
  return;
}

function resolveSampleDir() {
  try {
    const cfgPath = path.join(process.resourcesPath || path.join(__dirname, '..'), 'backend', 'config.json');
    if (fs.existsSync(cfgPath)) {
      const cfg = JSON.parse(fs.readFileSync(cfgPath, 'utf-8'));
      if (cfg.sample_dir && fs.existsSync(cfg.sample_dir)) return cfg.sample_dir;
    }
  } catch (e) { /* ignore */ }
  // 不默认选 E 盘：可能是 U 盘或移动磁盘，实际目录由后端 hello 回传
  return path.join(os.homedir(), 'PresenceLock');
}

function log(line) {
  try {
    fs.mkdirSync(path.dirname(logPath), { recursive: true });
    fs.appendFileSync(logPath, `[${new Date().toLocaleString('zh-CN', { hour12: false })}] ${line}\n`);
  } catch (e) { /* ignore */ }
}

function setDimOverlay(on) {
  if (on === dimOverlayOn) return;
  dimOverlayOn = on;
  if (!on) {
    for (const w of dimOverlays) { try { w.hide(); } catch (e) {} }
    return;
  }
  try {
    if (!dimOverlays.length) {
      for (const d of screen.getAllDisplays()) {
        const ow = new BrowserWindow({
          x: d.bounds.x, y: d.bounds.y, width: d.bounds.width, height: d.bounds.height,
          frame: false, resizable: false, movable: false, focusable: false,
          transparent: true, opacity: 0.92, backgroundColor: '#000000',
          alwaysOnTop: true, skipTaskbar: true, hasShadow: false, show: false,
        });
        ow.setIgnoreMouseEvents(true, { forward: false });
        ow.setAlwaysOnTop(true, 'screen-saver');
        dimOverlays.push(ow);
      }
    } else {
      const displays = screen.getAllDisplays();
      dimOverlays.forEach((ow, i) => {
        const d = displays[i];
        if (d) ow.setBounds(d.bounds);
      });
    }
    for (const w of dimOverlays) w.show();
  } catch (e) {
    log(`[WARN] 调暗遮罩失败: ${e.message}`);
  }
}

function sendBackend(obj) {
  if (!backend || backend.stdin.destroyed) {
    backendCmdQueue.push(obj);
    return;
  }
  try {
    backend.stdin.write(JSON.stringify(obj) + '\n');
  } catch (e) {
    log(`[WARN] 后端写入失败: ${e.message}`);
  }
}

function flushBackendQueue() {
  const items = backendCmdQueue.splice(0);
  for (const item of items) sendBackend(item);
}

function getConfigPath() {
  return isDev
    ? path.join(__dirname, '..', 'config.json')
    : path.join(process.resourcesPath, 'backend', 'config.json');
}

function readStartupDelaySeconds() {
  try {
    const cfg = JSON.parse(fs.readFileSync(getConfigPath(), 'utf-8'));
    const sec = Number(cfg.startup_delay || 0);
    return Number.isFinite(sec) ? Math.min(3600, Math.max(0, Math.round(sec))) : 0;
  } catch (e) {
    return 0;
  }
}

function scheduleBackendStart() {
  // 仅开机自启（--tray）时应用延迟；手动启动立即监控
  const delay = process.argv.includes('--tray') ? readStartupDelaySeconds() : 0;
  if (delay > 0) {
    log(`[INFO] 开机延迟启动 ${delay}s，暂不启动监控后端`);
    startupTimer = setTimeout(() => {
      startupTimer = null;
      startBackend();
    }, delay * 1000);
    return;
  }
  startBackend();
}

function ensureBackendStarted() {
  if (!startupTimer) return;
  clearTimeout(startupTimer);
  startupTimer = null;
  log('[INFO] 用户打开主界面，提前启动监控后端');
  startBackend();
}

function getBackendCommand() {
  if (!isDev) {
    const exe = path.join(process.resourcesPath, 'backend', 'PresenceLock.exe');
    return { cmd: exe, args: ['--backend'] };
  }
  const py = 'C:/Python313/python.exe';
  const script = path.join(__dirname, '..', 'backend.py');
  return { cmd: py, args: [script, '--backend'] };
}

function applyComputeDevicePreference(backendExe) {
  // 在后端进程启动前写入 Windows 每应用 GPU 偏好，DirectML 才能选到正确的物理显卡
  if (process.platform !== 'win32' || !backendExe || !fs.existsSync(backendExe)) return;
  let dev = 'auto';
  try {
    const cfg = JSON.parse(fs.readFileSync(getConfigPath(), 'utf-8'));
    dev = String(cfg.compute_device || ({ 1: 'igpu', 2: 'dgpu' }[cfg.gpu_pref] || 'auto'));
  } catch (e) { /* ignore */ }
  try {
    execFileSync(backendExe, ['--apply-gpu-pref', dev], {
      stdio: 'ignore', windowsHide: true, timeout: 15000,
    });
  } catch (e) { /* ignore */ }
}

function startBackend() {
  const spec = getBackendCommand();
  applyComputeDevicePreference(spec.cmd);
  log(`[INFO] 启动 Python 后端: ${spec.cmd}`);
  backend = spawn(spec.cmd, spec.args, {
    stdio: ['pipe', 'pipe', 'pipe'],
    windowsHide: true,
  });
  backend.stdin.setEncoding('utf-8');
  backend.stdout.setEncoding('utf-8');
  backend.stderr.setEncoding('utf-8');

  let buf = '';
  backend.stdout.on('data', (chunk) => {
    buf += chunk;
    let idx;
    while ((idx = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, idx).trim();
      buf = buf.slice(idx + 1);
      if (!line) continue;
      try {
        const msg = JSON.parse(line);
        if (msg.type === 'hello') {
          backendReady = true;
          if (msg.sample_dir) {
            sampleDir = msg.sample_dir;
            logPath = path.join(sampleDir, 'presence_lock.log');
          } else if (msg.log_path) {
            logPath = msg.log_path;
            sampleDir = path.dirname(logPath);
          }
          enabled = !!msg.enabled;
          rebuildTrayMenu();
          flushBackendQueue();
        }
        if (msg.type === 'state' && msg.data) {
          const needOverlay = !!msg.data.dimming &&
            (msg.data.dim_method === 'gamma' || msg.data.dim_method === 'overlay');
          setDimOverlay(needOverlay);
        }
        if (win && !win.isDestroyed()) win.webContents.send('pl-data', msg);
      } catch (e) {
        log(`[WARN] 后端非 JSON 输出: ${line.slice(0, 200)}`);
      }
    }
  });
  backend.stderr.on('data', (chunk) => {
    if (chunk) log(`[BACKEND] ${String(chunk).trimEnd()}`);
  });
  backend.on('error', (err) => {
    log(`[ERROR] 后端启动失败: ${err.message}`);
    backendReady = false;
  });
  backend.on('exit', (code) => {
    log(`[INFO] 后端进程退出 code=${code}`);
    backend = null;
    backendReady = false;
    if (!quitting) {
      setTimeout(() => { if (!quitting) startBackend(); }, 1500);
    }
  });
}

function rebuildTrayMenu() {
  if (!tray) return;
  const menu = Menu.buildFromTemplate([
    {
      label: '打开主界面',
      click: () => showWindow(),
    },
    {
      label: enabled ? '关闭存在检测' : '开启存在检测',
      click: () => {
        enabled = !enabled;
        sendBackend({ cmd: 'set_enabled', value: enabled });
        rebuildTrayMenu();
        if (win && !win.isDestroyed()) win.webContents.send('pl-data',
          { type: 'enabled', value: enabled });
      },
    },
    { type: 'separator' },
    {
      label: '退出',
      click: () => quitApp(),
    },
  ]);
  tray.setContextMenu(menu);
  tray.setToolTip(startupTimer
    ? 'PresenceLock · 延迟启动中'
    : (enabled ? 'PresenceLock · 监控中' : 'PresenceLock · 已停用'));
}

function pushTheme() {
  const dark = !!nativeTheme.shouldUseDarkColors;
  if (win && !win.isDestroyed()) {
    try {
      win.setBackgroundColor(dark ? '#13161b' : '#f4f6f9');
      win.webContents.send('pl-theme', { dark });
    } catch (e) { /* ignore */ }
  }
}

function createWindow() {
  win = new BrowserWindow({
    width: 980,
    height: 740,
    minWidth: 860,
    minHeight: 620,
    title: 'PresenceLock',
    icon: iconPath,
    backgroundColor: nativeTheme.shouldUseDarkColors ? '#13161b' : '#f4f6f9',
    show: false,
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
    },
  });
  win.loadFile(path.join(__dirname, 'index.html'));
  win.webContents.on('did-finish-load', () => pushTheme());
  win.once('ready-to-show', () => {
    if (!process.argv.includes('--tray')) win.show();
  });
  // 右上角 Windows 默认 ×：隐藏到托盘，强制关闭实时调试，监控继续
  win.on('close', (e) => {
    if (quitting) return;
    e.preventDefault();
    sendBackend({ cmd: 'set_debug', value: false });
    if (win && !win.isDestroyed()) win.webContents.send('pl-data',
      { type: 'debug', value: false });
    win.hide();
    log('[INFO] 主界面已隐藏到托盘，实时调试已强制关闭');
  });
}

function showWindow() {
  ensureBackendStarted();
  if (!win || win.isDestroyed()) createWindow();
  if (win.isMinimized()) win.restore();
  win.show();
  win.focus();
}

function scheduleRelaunch() {
  // 独立 Node 助手延迟 1.5s 拉起新实例，确保旧进程完全退出并释放单实例锁
  const args = process.argv.slice(1);
  const code = `setTimeout(()=>{const env=Object.assign({},process.env);delete env.ELECTRON_RUN_AS_NODE;require('child_process').spawn(${JSON.stringify(process.execPath)}, ${JSON.stringify(args)}, {detached:true,stdio:'ignore',windowsHide:true,env}).unref();}, 1500);`;
  try {
    const helper = spawn(process.execPath, ['-e', code], {
      env: { ...process.env, ELECTRON_RUN_AS_NODE: '1' },
      detached: true,
      stdio: 'ignore',
      windowsHide: true,
    });
    helper.unref();
  } catch (e) {
    app.relaunch({ args });
  }
}

function quitApp(relaunch = false) {
  if (quitting) return;
  quitting = true;
  if (startupTimer) {
    clearTimeout(startupTimer);
    startupTimer = null;
  }
  sendBackend({ cmd: 'quit' });
  setDimOverlay(false);
  if (tray) tray.destroy();
  if (backend) {
    try { backend.kill(); } catch (e) {}
  }
  if (relaunch) scheduleRelaunch();
  app.quit();
}

// 单实例：重复启动唤起已有窗口
const gotLock = app.requestSingleInstanceLock();
if (!gotLock) {
  app.quit();
} else {
  app.on('second-instance', () => showWindow());

  app.whenReady().then(() => {
    const override = process.env.PRESENCELOCK_THEME;
    nativeTheme.themeSource = (override === 'dark' || override === 'light') ? override : 'system';
    nativeTheme.on('updated', pushTheme);
    Menu.setApplicationMenu(null);
    if (process.platform === 'win32') {
      app.setAppUserModelId('com.presencelock.app');
    }
    tray = new Tray(iconPath);
    tray.on('click', () => showWindow());
    rebuildTrayMenu();
    createWindow();
    scheduleBackendStart();
    rebuildTrayMenu();
  });

  app.on('window-all-closed', () => {
    // 托盘常驻，不退出
  });

  app.on('before-quit', () => { quitting = true; });
}

ipcMain.on('pl-cmd', (_event, cmd) => {
  if (!cmd || !cmd.cmd) return;
  if (cmd.cmd === 'set_enabled') {
    enabled = !!cmd.value;
    rebuildTrayMenu();
  }
  sendBackend(cmd);
});

function loginItemOptions() {
  return { path: app.getPath('exe'), args: ['--tray'] };
}

function readAutostart() {
  if (!app.isPackaged) return false;
  // Windows 上必须传入与 setLoginItemSettings 相同的 path/args，否则 openAtLogin 恒为 false
  try {
    return !!app.getLoginItemSettings(loginItemOptions()).openAtLogin;
  } catch (e) {
    return false;
  }
}

ipcMain.handle('pl-info', () => ({
  version: app.getVersion(),
  isDev,
  logPath,
  isAutostart: readAutostart(),
  exePath: app.getPath('exe'),
  sampleDir,
  dark: !!nativeTheme.shouldUseDarkColors,
}));

ipcMain.handle('pl-autostart', (_event, value) => {
  if (!app.isPackaged) return { ok: false, reason: '开发模式不支持设置开机自启' };
  try {
    app.setLoginItemSettings({
      openAtLogin: !!value,
      ...loginItemOptions(),
    });
    const actual = readAutostart();
    log(`[INFO] 开机自启已${actual ? '开启' : '关闭'}`);
    return { ok: true, openAtLogin: actual };
  } catch (e) {
    log(`[WARN] 设置开机自启失败: ${e.message}`);
    return { ok: false, reason: e.message };
  }
});

ipcMain.handle('pl-open-dir', (_event, target) => {
  const dir = sampleDir || path.dirname(logPath);
  try { fs.mkdirSync(dir, { recursive: true }); } catch (e) {}
  shell.openPath(dir);
  return { ok: true, dir };
});

ipcMain.handle('pl-confirm', async (_event, opts = {}) => {
  const total = Number(opts.total) || 0;
  const res = await dialog.showMessageBox(win, {
    type: 'warning',
    buttons: ['取消', '清除'],
    defaultId: 0,
    cancelId: 0,
    title: '清除留样',
    message: `确定清除全部 ${total} 组留样吗？`,
    detail: '将删除样本目录中的留样图片、samples.jsonl 与复核标注 reviews.json；日志与配置不受影响。此操作不可撤销。',
  });
  return res.response === 1;
});

ipcMain.handle('pl-restart-dialog', async (_event, opts = {}) => {
  const label = String(opts.label || '新的推理设备');
  await dialog.showMessageBox(win, {
    type: 'info',
    buttons: ['立即重启'],
    defaultId: 0,
    cancelId: 0,
    title: '重启以切换推理设备',
    message: `推理设备已切换为「${label}」`,
    detail: '需要重启程序才能切换到对应的物理显卡 / 推理后端。点击下方按钮立即重启，重启期间存在检测会短暂暂停。',
  });
  return true;
});

ipcMain.handle('pl-restart', () => {
  // 先回复 IPC，再留出时间让后端把刚切换的配置写入磁盘，然后重启
  setTimeout(() => quitApp(true), 250);
  return { ok: true };
});

ipcMain.handle('pl-quit', () => { quitApp(); return { ok: true }; });
