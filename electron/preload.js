const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('pl', {
  send: (cmd) => ipcRenderer.send('pl-cmd', cmd),
  onData: (cb) => ipcRenderer.on('pl-data', (_event, msg) => cb(msg)),
  onTheme: (cb) => ipcRenderer.on('pl-theme', (_event, msg) => cb(msg)),
  info: () => ipcRenderer.invoke('pl-info'),
  setAutostart: (value) => ipcRenderer.invoke('pl-autostart', value),
  openDir: (target) => ipcRenderer.invoke('pl-open-dir', target),
  confirm: (opts) => ipcRenderer.invoke('pl-confirm', opts),
  restartDialog: (opts) => ipcRenderer.invoke('pl-restart-dialog', opts),
  restart: () => ipcRenderer.invoke('pl-restart'),
  quit: () => ipcRenderer.invoke('pl-quit'),
});
