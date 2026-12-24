// PresenceLock 安装向导：复刻 WorkBuddy 的 Windows 原生多步向导风格
const { app, BrowserWindow, Menu, ipcMain, dialog, nativeImage, nativeTheme } = require('electron');
const net = require('net');
const fs = require('fs');
const path = require('path');

let win = null;
let client = null;
let buf = '';

const port = Number(process.env.PRESENCELOCK_SETUP_PORT || 0);
const uninstall = process.argv.includes('--installer-uninstall');
const argDir = (() => {
  const i = process.argv.indexOf('--installer-dir');
  return i >= 0 ? process.argv[i + 1] : '';
})();
const iconPath = path.join(__dirname, 'app_icon.ico');

function send(obj) {
  try {
    if (client && !client.destroyed) client.write(JSON.stringify(obj) + '\n');
  } catch (e) { /* ignore */ }
}

function connect() {
  client = net.connect(port, '127.0.0.1');
  client.setEncoding('utf8');
  client.on('data', (chunk) => {
    buf += chunk;
    let idx;
    while ((idx = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, idx).trim();
      buf = buf.slice(idx + 1);
      if (!line) continue;
      try {
        if (win && !win.isDestroyed()) win.webContents.send('inst-data', JSON.parse(line));
      } catch (e) { /* ignore */ }
    }
  });
  client.on('error', () => {});
  client.on('close', () => {
    if (win && !win.isDestroyed()) win.webContents.send('inst-data', { type: 'disconnected' });
  });
}

function pushTheme() {
  const dark = !!nativeTheme.shouldUseDarkColors;
  if (win && !win.isDestroyed()) {
    try {
      win.setBackgroundColor(dark ? '#1b1f26' : '#f0f0f0');
      win.webContents.send('inst-theme', { dark });
    } catch (e) { /* ignore */ }
  }
}

app.whenReady().then(() => {
  const override = process.env.PRESENCELOCK_THEME;
  nativeTheme.themeSource = (override === 'dark' || override === 'light') ? override : 'system';
  nativeTheme.on('updated', pushTheme);
  Menu.setApplicationMenu(null);
  win = new BrowserWindow({
    width: 540,
    height: 560,
    resizable: false,
    center: true,
    title: uninstall ? '卸载 PresenceLock' : 'PresenceLock 安装',
    icon: iconPath,
    backgroundColor: nativeTheme.shouldUseDarkColors ? '#1b1f26' : '#f0f0f0',
    webPreferences: {
      preload: path.join(__dirname, 'preload_installer.js'),
      contextIsolation: true,
      nodeIntegration: false,
    },
  });
  win.loadFile(path.join(__dirname, 'installer.html'));
  win.webContents.on('did-finish-load', pushTheme);
  connect();
});

ipcMain.on('inst-cmd', (_event, cmd) => send(cmd));

ipcMain.handle('inst-icon', () => {
  try {
    return nativeImage.createFromPath(iconPath).resize({ width: 44, height: 44 }).toDataURL();
  } catch (e) {
    return '';
  }
});

ipcMain.handle('inst-choose-dir', async (_event, current) => {
  const r = await dialog.showOpenDialog(win, {
    properties: ['openDirectory'],
    defaultPath: current || undefined,
    title: '选择安装目录',
  });
  return r.canceled ? '' : r.filePaths[0];
});

ipcMain.handle('inst-disk-info', (_event, dir) => {
  let free = 0;
  try {
    const st = fs.statfsSync(dir || process.env.USERPROFILE || 'C:\\');
    free = st.bavail * st.bsize;
  } catch (e) {
    try {
      const st = fs.statfsSync('C:\\');
      free = st.bavail * st.bsize;
    } catch (e2) { /* ignore */ }
  }
  return { requiredMb: 280, freeGb: +(free / (1024 ** 3)).toFixed(1) };
});

ipcMain.on('inst-quit', () => {
  send({ cmd: 'quit' });
  setTimeout(() => app.exit(0), 200);
});
app.on('window-all-closed', () => app.exit(0));
