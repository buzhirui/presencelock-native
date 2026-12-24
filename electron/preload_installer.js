const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('plInstaller', {
  send: (cmd) => ipcRenderer.send('inst-cmd', cmd),
  onData: (cb) => ipcRenderer.on('inst-data', (_e, msg) => cb(msg)),
  onTheme: (cb) => ipcRenderer.on('inst-theme', (_e, msg) => cb(msg)),
  chooseDir: (current) => ipcRenderer.invoke('inst-choose-dir', current),
  diskInfo: (dir) => ipcRenderer.invoke('inst-disk-info', dir),
  iconUrl: () => ipcRenderer.invoke('inst-icon'),
  quit: () => ipcRenderer.send('inst-quit'),
});
