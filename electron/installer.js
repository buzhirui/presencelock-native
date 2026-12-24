const $ = (id) => document.getElementById(id);
const api = window.plInstaller;

const VERSION = '1.0.0';
let uninstall = false;
let step = 'dir';
let busy = false;
let targetDir = '';
let done = false;
let isUpgrade = false;
let existingDir = '';
let modelCatalog = {};
let modelKeys = [];

const STEPS = {
  dir: {
    title: '选择安装位置',
    sub: '选择 <span class="link">PresenceLock</span> 的安装文件夹。',
    next: '下一步(N) >',
    prev: false,
  },
  models: {
    title: '选择推理模型',
    sub: '按本机显卡情况勾选要下载的模型。',
    next: '下一步(N) >',
    prev: true,
  },
  options: {
    title: '附加选项',
    sub: '选择要执行的附加任务。',
    next: '下一步(N) >',
    prev: true,
  },
  ready: {
    title: '准备安装',
    sub: '安装程序已准备好开始安装。',
    next: '安装(I)',
    prev: true,
  },
  progress: {
    title: '正在安装',
    sub: '正在安装 <span class="link">PresenceLock</span>，请稍候…',
    next: '',
    prev: false,
  },
  finish: {
    title: '安装完成',
    sub: '<span class="link">PresenceLock</span> 已成功安装。',
    next: '完成(F)',
    prev: false,
  },
  uninstall: {
    title: '卸载 PresenceLock',
    sub: '确认要卸载 <span class="link">PresenceLock</span> 吗？',
    next: '卸载(U)',
    prev: false,
  },
  uninstall_progress: {
    title: '正在卸载',
    sub: '正在移除 <span class="link">PresenceLock</span>，请稍候…',
    next: '',
    prev: false,
  },
  uninstall_done: {
    title: '卸载完成',
    sub: '<span class="link">PresenceLock</span> 已从计算机中移除。',
    next: '完成(F)',
    prev: false,
  },
};

function show(name) {
  step = name;
  const cfg = STEPS[name];
  $('page-title').textContent = cfg.title;
  $('page-sub').innerHTML = cfg.sub;
  document.querySelectorAll('.step').forEach((el) => { el.hidden = true; });
  const map = {
    dir: 'step-dir', models: 'step-models', options: 'step-options', ready: 'step-ready',
    progress: 'step-progress', finish: 'step-finish',
    uninstall: 'step-uninstall', uninstall_progress: 'step-progress',
    uninstall_done: 'step-finish',
  };
  $(map[name]).hidden = false;
  $('btn-prev').hidden = false;
  $('btn-prev').disabled = !cfg.prev || busy;
  $('btn-next').hidden = !cfg.next;
  $('btn-next').textContent = cfg.next;
  $('btn-next').disabled = busy;
  $('btn-cancel').disabled = busy;
  if (name === 'finish') {
    $('finish-desc').innerHTML = '安装完成，<span class="link">PresenceLock</span> 已安装到<br>' +
      `<span class="link">${escapeHtml(targetDir)}</span>。点击「完成(F)」关闭向导。`;
    $('run-finish-row').hidden = !$('opt-launch').checked;
  } else if (name === 'uninstall_done') {
    $('finish-desc').innerHTML = '卸载完成，<span class="link">PresenceLock</span> 已从计算机中移除。<br>漏检样本目录未被删除。点击「完成(F)」关闭向导。';
    $('run-finish-row').hidden = true;
  }
  if (name === 'models') {
    syncModelsButtons();
  }
  if (name === 'ready') {
    const overwriting = isUpgrade &&
      targetDir.toLowerCase() === existingDir.toLowerCase();
    const chosen = selectedModels().map((k) => modelCatalog[k].label.split('（')[0]).join('、');
    $('ready-summary').innerHTML =
      `安装目录：<span class="link">${escapeHtml(targetDir)}</span><br>` +
      `安装方式：${overwriting ? '覆盖安装（保留原有配置与留样）' : '全新安装'}<br>` +
      `推理模型：${escapeHtml(chosen)}（安装时下载约 ${downloadSizeMb().toFixed(1)} MB）<br>` +
      `附加任务：${$('opt-desktop').checked ? '创建桌面快捷方式' : '不创建桌面快捷方式'}；` +
      `${$('opt-launch').checked ? '安装完成后运行 PresenceLock' : '安装完成后不自动运行'}`;
  }
}

function renderModels() {
  const list = $('model-list');
  list.innerHTML = '';
  for (const key of modelKeys) {
    const m = modelCatalog[key];
    if (!m) continue;
    const label = document.createElement('label');
    label.className = 'model-opt';
    label.innerHTML =
      `<span class="model-opt-head"><input type="checkbox" data-model="${key}" checked>` +
      `<span>${escapeHtml(m.label)}</span>` +
      `<span class="model-opt-size">${(m.size / 1048576).toFixed(1)} MB</span></span>` +
      `<div class="model-opt-desc">${escapeHtml(m.desc)}</div>`;
    list.appendChild(label);
  }
  list.querySelectorAll('input[data-model]').forEach((el) => {
    el.onchange = syncModelsButtons;
  });
  const gpus = window._plGpus || {};
  const parts = [];
  if (gpus.discrete) parts.push(`独显：${gpus.discrete.name}`);
  if (gpus.integrated) parts.push(`集显：${gpus.integrated.name}`);
  $('model-note').textContent = (parts.length ? parts.join('；') : '未检测到独立 / 集成显卡') +
    '。未勾选的设备不会出现在程序的「推理设备」选项中。';
  syncModelsButtons();
}

function selectedModels() {
  return Array.from(document.querySelectorAll('input[data-model]:checked'))
    .map((el) => el.getAttribute('data-model'));
}

function downloadSizeMb() {
  const seen = new Set();
  let total = 0;
  for (const k of selectedModels()) {
    const m = modelCatalog[k];
    if (m && !seen.has(m.file)) {
      seen.add(m.file);
      total += m.size;
    }
  }
  return total / 1048576;
}

function syncModelsButtons() {
  const ok = selectedModels().length > 0;
  $('btn-next').disabled = !ok || busy;
  $('model-note').style.color = ok ? '' : '#e05555';
}

function escapeHtml(s) {
  return String(s || '').replace(/[&<>"']/g, (c) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]
  ));
}

async function refreshDisk() {
  const info = await api.diskInfo($('dir-input').value.trim());
  $('need-space').textContent = `${info.requiredMb.toFixed(1)} MB`;
  $('free-space').textContent = `${info.freeGb.toFixed(1)} GB`;
}

function setProgress(text, pct, sub) {
  $('progress-text').textContent = text || '正在安装，请稍候…';
  $('progress-sub').textContent = sub || '';
  $('progress-fill').style.width = `${Math.max(0, Math.min(100, pct || 0))}%`;
}

async function next() {
  if (busy) return;
  if (step === 'dir') {
    targetDir = $('dir-input').value.trim();
    if (!targetDir) {
      $('dir-desc').textContent = '请选择安装目录。';
      return;
    }
    show('models');
  } else if (step === 'models') {
    if (!selectedModels().length) return;
    show('options');
  } else if (step === 'options') {
    show('ready');
  } else if (step === 'ready') {
    busy = true;
    show('progress');
    setProgress(isUpgrade ? '正在覆盖安装 PresenceLock…' : '正在安装 PresenceLock…',
      2, '正在准备安装…');
    api.send({
      cmd: 'install',
      dir: targetDir,
      desktop: $('opt-desktop').checked,
      launch: $('opt-launch').checked,
      models: selectedModels(),
    });
  } else if (step === 'finish') {
    if ($('opt-run-finish').checked && $('opt-launch').checked) {
      api.send({ cmd: 'run', dir: targetDir });
    }
    done = true;
    api.quit();
  } else if (step === 'uninstall') {
    busy = true;
    show('uninstall_progress');
    setProgress('正在卸载 PresenceLock…', 5, '正在移除程序文件…');
    api.send({ cmd: 'uninstall', dir: targetDir });
  } else if (step === 'uninstall_done') {
    done = true;
    api.quit();
  }
}

function prev() {
  if (busy) return;
  if (step === 'models') show('dir');
  else if (step === 'options') show('models');
  else if (step === 'ready') show('options');
}

$('btn-next').onclick = next;
$('btn-prev').onclick = prev;
$('btn-cancel').onclick = () => api.quit();
$('btn-browse').onclick = async () => {
  const d = await api.chooseDir($('dir-input').value.trim());
  if (d) {
    $('dir-input').value = d;
    refreshDisk();
  }
};
$('dir-input').oninput = refreshDisk;

api.iconUrl().then((url) => { if (url) $('brand-icon').src = url; });
$('watermark').textContent = `PresenceLock ${VERSION}`;

api.onData((msg) => {
  if (!msg) return;
  if (msg.type === 'hello') {
    uninstall = !!msg.uninstall;
    document.title = uninstall ? '卸载 PresenceLock' : 'PresenceLock 安装';
    if (uninstall) {
      targetDir = msg.dir || '';
      $('uninstall-dir').textContent = targetDir || '(未记录安装目录)';
      $('btn-next').textContent = '卸载(U)';
      show('uninstall');
    } else {
      isUpgrade = !!msg.isUpgrade;
      existingDir = msg.existingDir || '';
      modelCatalog = msg.models || {};
      modelKeys = msg.availableModels || Object.keys(modelCatalog);
      window._plGpus = msg.gpus || {};
      renderModels();
      $('dir-input').value = msg.dir || '';
      if (isUpgrade) {
        $('dir-desc').innerHTML =
          `检测到已安装 <span class="link">PresenceLock</span>，默认覆盖安装到原目录 ` +
          `<span class="link">${escapeHtml(existingDir)}</span>；原有配置与漏检留样会保留。` +
          `要安装到其他目录，请点击「浏览(B)...」并重新选择。`;
      }
      refreshDisk();
      show('dir');
    }
  } else if (msg.type === 'progress') {
    setProgress(msg.text || '正在安装…', msg.pct, '');
  } else if (msg.type === 'done') {
    busy = false;
    if (msg.ok) {
      if (uninstall) {
        show('uninstall_done');
      } else {
        $('opt-run-finish').checked = !!$('opt-launch').checked;
        show('finish');
      }
    } else {
      setProgress('操作失败', 0, msg.reason || '未知错误');
      $('btn-next').hidden = false;
      $('btn-next').textContent = '重试';
      $('btn-cancel').disabled = false;
    }
  } else if (msg.type === 'disconnected') {
    if (!done) setProgress('安装程序连接已断开', 0, '请重新运行安装程序');
  }
});

window.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' && $('btn-next').hidden === false && !$('btn-next').disabled) next();
  if (e.key === 'Escape' && !busy) api.quit();
});

function applyTheme(dark) {
  document.documentElement.classList.toggle('dark', !!dark);
}

if (window.matchMedia) {
  applyTheme(window.matchMedia('(prefers-color-scheme: dark)').matches);
}
api.onTheme((msg) => applyTheme(msg && msg.dark));

// 渲染进程就绪后再请求初始化信息，避免 hello 消息早于监听器注册而丢失
api.send({ cmd: 'ready' });
