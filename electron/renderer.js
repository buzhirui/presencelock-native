// PresenceLock 2.1.29 · Native — 前端脚本：window.pl 桥接、配置与状态同步、检测组合/游戏模式/留样/关于页交互
// 文件：renderer.js（由 WebView2 加载，通过 window.pl 与 C++ 宿主通信）

const $ = (id) => document.getElementById(id);
let cfg = {};
let state = null;
let enabled = true;
let debugOn = false;
let inspect = false;
let autostart = false;
let autostartBusy = false;
let rec = null;
let learnBusy = false;
let learnSampleTotal = 0;
let lastLearnSummary = '';
let sampleTotal = 0;
let debounceTimer = {};
let gpus = [];
let reviewItems = [];
let reviewIndex = -1;
let reviewView = 'raw';

const PRESETS = [
  { id: 'core_only', label: '仅核心 · 最轻量', short: '仅核心',
    hint: '仅 YOLO 核心人体模型 · 停用辅助人脸/姿态通道，CPU 占用最低',
    needs: [], face_model: 'yunet', face: false, pose: false },
  { id: 'balanced', label: '均衡 · YuNet 双通道', short: '均衡',
    hint: 'YOLO + YuNet 内置人脸双通道 AND · 误报低',
    needs: [], face_model: 'yunet', face: true, pose: false },
  { id: 'face_enhanced', label: '人脸增强 · SCRFD', short: '人脸增强',
    hint: 'YOLO + SCRFD 双通道 AND · 侧脸 / 小脸 / 遮挡更准',
    needs: ['scrfd'], face_model: 'scrfd', face: true, pose: false },
  { id: 'pose_guard', label: '姿态兜底 · 骨架确认', short: '姿态兜底',
    hint: 'YOLO + YuNet + 姿态骨架 · 背身 / 半遮挡时用人骨架确认',
    needs: ['pose'], face_model: 'yunet', face: true, pose: true },
  { id: 'high_recall', label: '高召回 · 全增强', short: '高召回',
    hint: 'YOLO + SCRFD + 姿态骨架 · 抗背身 / 侧脸，召回最高',
    needs: ['scrfd', 'pose'], face_model: 'scrfd', face: true, pose: true },
];

// 检测组合 ID 对应的中文名称
function presetLabel(id) {
  const p = PRESETS.find((x) => x.id === id);
  return p ? p.label : (id || '仅核心');
}

// 程序清单每条规则的触发条件（focus=只要焦点 / fullscreen=必须全屏 / running=只要在运行）
const TRIGGERS = [
  { id: 'focus', label: '只要焦点' },
  { id: 'fullscreen', label: '必须全屏' },
  { id: 'running', label: '只要在运行' },
];
function normalizeTrigger(v) {
  return TRIGGERS.some((t) => t.id === v) ? v : 'focus';
}

// 向 C++ 宿主发送一条 window.pl 命令
function send(cmd) { window.pl.send(cmd); }

// 设置胶囊开关的开启样式
function setSwitch(el, on) { el.classList.toggle('on', !!on); }

// 格式化延迟秒数为界面文本
function formatDelay(v) { return Number(v) <= 0 ? '不延迟' : `${Math.round(v)}s`; }

// 根据开机自启状态同步延迟启动控件的可用性
function syncStartupDelayLock() {
  const locked = !autostart;
  $('s-startup-delay').disabled = locked;
  $('startup-delay-item').classList.toggle('is-disabled', locked);
}

// 根据运行模式同步检测间隔控件的可用性
function syncIntervalLock() {
  const on = !!(cfg && cfg.full_speed);
  setSwitch($('fs-switch'), on);
  $('s-interval').disabled = on;
  $('interval-item').classList.toggle('is-disabled', on);
  $('v-interval').textContent = on ? '全速' : `${Number(cfg.interval).toFixed(1)}s`;
}

// 根据模式同步暗屏提醒控件的可用性
function syncDimLock() {
  const maxDim = Math.max(1, Math.min(15, Math.round(Number(cfg.timeout) || 30)));
  const el = $('s-dim');
  el.max = String(maxDim);
  const dim = Math.min(maxDim, Math.round(Number(cfg.dim_seconds) || 3));
  el.value = String(dim);
  $('v-dim').textContent = `${dim}s`;
  updateSliderFill(el);
  if (Math.round(Number(cfg.dim_seconds) || 3) > maxDim) {
    cfg.dim_seconds = maxDim;
    patchConfig({ dim_seconds: maxDim });
  }
}

// 获取下拉框中当前选中摄像头的元信息
function selectedCameraInfo() {
  const sel = $('s-camera');
  const cameras = sel._cameras || [];
  return cameras.find((c) => String(c.index ?? c[0]) === String(sel.value)) || null;
}

// 按摄像头能力同步红外通道控件显示
function syncIRRow() {
  const info = selectedCameraInfo();
  const supported = !!(info && (info.hello_supported || info.helloSupported));
  if (!supported && cfg.use_ir) cfg.use_ir = false;
  $('ir-row').hidden = !supported;
  setSwitch($('c-use-ir'), supported && !!cfg.use_ir);
}

// 根据物理显卡同步推理设备选择项；仅有 CPU、无可用 GPU 时隐藏整个选项
// 设备选项与已选模型相互独立：任何核心模型都可运行在任意可用设备上
function syncGPURow() {
  const row = $('gpu-row');
  if (!row) return;
  const list = Array.isArray(gpus) ? gpus : [];
  const discrete = list.find((g) => g.discrete);
  const integrated = list.find((g) => !g.discrete);
  const hasGpuOption = !!discrete || !!integrated;
  row.hidden = !hasGpuOption;
  if (row.hidden) return;
  const opts = [{ v: 'auto', t: '自动（系统默认）' }];
  if (discrete) opts.push({ v: 'dgpu', t: `独显 · ${discrete.name}` });
  if (integrated) opts.push({ v: 'igpu', t: `集显 · ${integrated.name}` });
  opts.push({ v: 'cpu', t: 'CPU 处理器' });
  const sel = $('s-gpu');
  sel.innerHTML = '';
  for (const o of opts) {
    const el = document.createElement('option');
    el.value = o.v;
    el.textContent = o.t;
    sel.appendChild(el);
  }
  let dev = String(cfg.compute_device || 'auto');
  if (!opts.some((o) => o.v === dev)) dev = 'auto';
  sel.value = dev;
  $('v-gpu').textContent = sel.selectedOptions[0].textContent.split(' · ')[0];
}

// 核心人体模型短名称
function coreModelName(k) { return k === 'yolov8s' ? 'YOLOv8s' : 'YOLOv8n'; }
// 模型管理中已启用的核心模型键（控制台只允许从中选择）
function enabledCoreModels() {
  const installed = Array.isArray(cfg.installed_models) ? cfg.installed_models : [];
  return ['yolov8s', 'yolov8n'].filter((k) => installed.includes(k));
}
// 控制台核心人体模型选择：按推理设备分别记忆（如独显=yolov8s、集显=yolov8n）
function syncCoreRow() {
  const row = $('core-row');
  if (!row || !cfg) return;
  const cores = enabledCoreModels();
  row.hidden = cores.length === 0;
  if (row.hidden) return;
  const sel = $('s-core');
  sel.innerHTML = '';
  const names = { yolov8s: 'YOLOv8s（高精度）', yolov8n: 'YOLOv8n（轻量）' };
  for (const k of cores) {
    const el = document.createElement('option');
    el.value = k;
    el.textContent = names[k] || k;
    sel.appendChild(el);
  }
  let cur = String(cfg.core_model || 'yolov8n');
  if (!cores.includes(cur)) cur = cores[0];
  sel.value = cur;
  $('v-core').textContent = coreModelName(cur);
  const devNames = { dgpu: '独显', igpu: '集显', cpu: 'CPU', auto: '自动' };
  const dev = String(cfg.compute_device || 'auto');
  const hint = $('core-hint');
  if (hint) {
    hint.textContent = `当前推理设备：${devNames[dev] || dev}，该设备记忆的核心模型为 ${coreModelName(cur)}；` +
      '切换设备会自动采用该设备记忆的核心模型（可在控制台分别设置独显/集显/CPU 各自使用的核心），切换设备或核心模型需重启生效';
  }
}

// 检测组合提示文案：把 YOLO 替换为当前实际使用的核心模型名
function presetHint(p) {
  return String((p && p.hint) || '').replace('YOLO', coreModelName(cfg && cfg.core_model));
}

// 按已安装模型同步检测组合选项与提示文案；仅核心模型时也保留「仅核心」选项
function syncPresetRow() {
  const row = $('preset-row');
  if (!row || !cfg || !cfg.detectors) return;
  const installed = Array.isArray(cfg.installed_models) ? cfg.installed_models : [];
  const avail = PRESETS.filter((p) => p.needs.every((k) => installed.includes(k)));
  const sel = $('s-preset');
  sel.innerHTML = '';
  for (const p of avail) {
    const el = document.createElement('option');
    el.value = p.id;
    el.textContent = p.label;
    sel.appendChild(el);
  }
  const fm = cfg.face_model === 'scrfd' ? 'scrfd' : 'yunet';
  const pose = !!cfg.detectors.POSE;
  const face = !!cfg.detectors.FACE;
  const fromFlags = fm === 'scrfd' && pose ? 'high_recall'
    : fm === 'scrfd' ? 'face_enhanced'
    : pose && face ? 'pose_guard'
    : face ? 'balanced' : 'core_only';
  const cur = cfg.model_preset && avail.some((p) => p.id === cfg.model_preset)
    ? cfg.model_preset : fromFlags;
  const active = avail.some((p) => p.id === cur) ? cur : avail[0].id;
  sel.value = active;
  const p = avail.find((x) => x.id === active) || PRESETS[0];
  $('v-preset').textContent = p.short;
  $('preset-hint').textContent = presetHint(p);
  const faceLbl = $('face-model-lbl');
  if (faceLbl) faceLbl.textContent = p.face ? (fm === 'scrfd' ? 'SCRFD 人脸' : 'YuNet 人脸') : `仅 ${coreModelName(cfg.core_model)} 核心`;
  row.hidden = avail.length === 0;
}

let recentProcs = [];

// 读取并规范化程序清单规则（保留 match 与每程序独立的 trigger 触发条件）
function getRules() {
  const r = cfg && cfg.process_rules;
  if (!Array.isArray(r)) return [];
  return r.filter((x) => x && typeof x.match === 'string' && x.match.trim())
          .map((x) => ({ match: x.match.trim(), trigger: normalizeTrigger(x.trigger) }));
}

// 生成程序清单规则的错误/提示文案
function ruleTip(text) {
  const el = $('rule-tip');
  if (!el) return;
  el.textContent = text;
  el.hidden = !text;
  if (text) setTimeout(() => { el.hidden = true; }, 4000);
}

// 把程序清单规则写回配置并刷新列表
function saveRules(rules) {
  cfg.process_rules = rules;
  patchConfig({ process_rules: rules });
  renderRules();
}

// 把程序完整路径缩短为显示名
function shortRuleName(match) {
  const parts = match.replace(/\//g, '\\').split('\\');
  return parts[parts.length - 1] || match;
}

// 根据程序名生成列表图标字符
function ruleIcon(text) {
  const ch = (text || '?').trim()[0] || '?';
  const el = document.createElement('span');
  el.className = 'rule-ico';
  el.textContent = ch.toUpperCase();
  if ('ABCDEFGHIJKLMNOPQRSTUVWXYZ'.includes(ch.toUpperCase())) {
    el.style.background = 'var(--blue-soft)';
    el.style.color = 'var(--blue)';
  } else {
    el.style.background = 'var(--amber-soft)';
    el.style.color = 'var(--amber)';
  }
  return el;
}

// 同步程序清单复选框的全选状态
function syncRuleSelection() {
  const checks = Array.from(document.querySelectorAll('#rule-list .rule-check'));
  const n = checks.filter((c) => c.checked).length;
  const btn = $('btn-rule-del-sel');
  if (btn) {
    btn.disabled = n === 0;
    btn.textContent = n ? `删除所选 (${n})` : '删除所选';
  }
  const all = $('rule-select-all');
  if (all) all.checked = checks.length > 0 && n === checks.length;
}

// 渲染「游戏模式 → 程序清单」表格
function renderRules() {
  const list = $('rule-list');
  if (!list) return;
  const rules = getRules();
  $('v-rule-count').textContent = `${rules.length} 个程序`;
  list.innerHTML = '';
  const all = $('rule-select-all');
  if (all) { all.checked = false; all.disabled = !rules.length; }
  syncRuleSelection();
  if (!rules.length) {
    const empty = document.createElement('div');
    empty.className = 'rule-empty';
    empty.textContent = '暂无程序，点右上角「添加程序」或「记住当前程序」';
    list.appendChild(empty);
    return;
  }
  rules.forEach((r, idx) => {
    const row = document.createElement('div');
    row.className = 'rule-row';
    const chk = document.createElement('input');
    chk.type = 'checkbox'; chk.className = 'rule-check';
    chk.onchange = syncRuleSelection;

    const short = shortRuleName(r.match);
    const slash = Math.max(r.match.lastIndexOf('\\'), r.match.lastIndexOf('/'));
    const prog = document.createElement('div');
    prog.className = 'rule-prog';
    const tx = document.createElement('div');
    tx.className = 'rule-prog-text';
    const nm = document.createElement('span');
    nm.className = 'rule-prog-name'; nm.textContent = short; nm.title = r.match;
    const pa = document.createElement('span');
    pa.className = 'rule-prog-path';
    pa.textContent = slash > 0 ? r.match.slice(0, slash) : 'exe 名 / 路径 / 通配符';
    pa.title = r.match;
    tx.append(nm, pa);
    prog.append(ruleIcon(short), tx);

    const trig = document.createElement('select');
    trig.className = 'select rule-trigger';
    trig.title = '触发条件';
    for (const t of TRIGGERS) {
      const o = document.createElement('option');
      o.value = t.id; o.textContent = t.label;
      trig.appendChild(o);
    }
    trig.value = normalizeTrigger(r.trigger);
    trig.onchange = () => {
      const next = getRules();
      if (next[idx]) { next[idx].trigger = normalizeTrigger(trig.value); saveRules(next); }
    };

    const ops = document.createElement('div');
    ops.className = 'rule-ops';
    const del = document.createElement('button');
    del.className = 'btn small danger'; del.type = 'button'; del.textContent = '删除';
    del.onclick = () => {
      const next = getRules();
      next.splice(idx, 1);
      saveRules(next);
    };
    ops.append(del);
    row.append(chk, prog, trig, ops);
    list.appendChild(row);
  });
}

// 判断进程是否为系统关键进程（不允许添加）
function isSystemProc(p) {
  const s = (p.path || '').toLowerCase();
  return s.includes('\\windows\\') || s.includes('\\programdata\\') ||
    /^(svchost|dllhost|runtimebroker|conhost|dwm|sihost|ctfmon|searchindexer|spoolsv|audiodg)\.exe$/i.test(p.exe || '');
}

// 渲染最近运行程序列表供快速添加
function renderRecentProcs() {
  const box = $('rule-recent-list');
  if (!box) return;
  box.innerHTML = '';
  const hide = $('rule-hide-system').checked;
  const list = recentProcs.filter((p) => !hide || !isSystemProc(p));
  if (!list.length) {
    const e = document.createElement('div');
    e.className = 'recent-empty';
    e.textContent = '暂无最近运行的程序，可打开目标程序后点「刷新」，或手动输入路径';
    box.appendChild(e);
    return;
  }
  const cur = $('rule-match').value.trim().toLowerCase();
  list.forEach((p) => {
    const it = document.createElement('div');
    it.className = 'recent-item';
    if (cur && cur === (p.path || '').toLowerCase()) it.classList.add('selected');
    const name = p.exe || shortRuleName(p.path || '');
    const tx = document.createElement('div');
    tx.className = 'recent-text';
    const nm = document.createElement('span');
    nm.className = 'recent-name'; nm.textContent = name;
    const pa = document.createElement('span');
    pa.className = 'recent-path'; pa.textContent = p.path || ''; pa.title = p.path || '';
    tx.append(nm, pa);
    it.append(ruleIcon(name), tx);
    it.onclick = () => {
      $('rule-match').value = p.path || p.exe || '';
      $('rule-modal-tip').textContent = '';
      renderRecentProcs();
    };
    box.appendChild(it);
  });
}

async function loadRecentProcs() {
  try {
    const res = await window.pl.recentProcesses();
    recentProcs = (res && Array.isArray(res.processes)) ? res.processes : [];
  } catch (_) { recentProcs = []; }
  renderRecentProcs();
}

// 打开添加程序弹窗（可同时指定该程序的触发条件）
function openRuleModal(trigger = 'focus') {
  $('rule-modal-title').textContent = '添加程序';
  $('rule-match').value = '';
  $('rule-trigger').value = normalizeTrigger(trigger);
  $('rule-modal-tip').textContent = '';
  $('rule-modal').hidden = false;
  loadRecentProcs();
  setTimeout(() => $('rule-match').focus(), 30);
}

// 关闭添加程序弹窗
function closeRuleModal() {
  $('rule-modal').hidden = true;
}

// 保存弹窗中输入的程序规则
function saveRuleModal() {
  const m = $('rule-match').value.trim();
  if (!m) {
    $('rule-modal-tip').textContent = '请输入程序路径或名称（必填）';
    $('rule-match').focus();
    return;
  }
  const trigger = normalizeTrigger($('rule-trigger').value);
  const next = getRules();
  const i = next.findIndex((x) => x.match.toLowerCase() === m.toLowerCase());
  if (i < 0) next.push({ match: m, trigger });
  else next[i].trigger = trigger;
  saveRules(next);
  closeRuleModal();
  const t = TRIGGERS.find((x) => x.id === trigger);
  ruleTip(`已添加：${m}（${t ? t.label : trigger}）`);
}

// 刷新滑块已填充部分的高亮样式
function updateSliderFill(el) {
  const pct = (Number(el.value) - Number(el.min)) / (Number(el.max) - Number(el.min)) * 100;
  el.style.setProperty('--pct', pct.toFixed(1) + '%');
}

// 把配置增量下发给 C++ 宿主并按需延迟提交
function patchConfig(patch, delay = 0) {  // 增量配置先缓存在前端，再合并下发，避免拖动滑块时频繁重写文件
  const apply = () => send({ cmd: 'set_config', patch });
  if (delay <= 0) { apply(); return; }
  clearTimeout(debounceTimer[patch._key || 'default']);
  debounceTimer[patch._key || 'default'] = setTimeout(apply, delay);
}

// 用后端配置同步所有控件显示状态
function syncControls() {
  if (!cfg || !cfg.detectors) return;
  setSwitch($('master-switch'), enabled);
  setSwitch($('obs-switch'), inspect);
  setSwitch($('samples-switch'), cfg.samples);
  setSwitch($('debug-switch'), debugOn);
  if ($('auto-update-switch')) setSwitch($('auto-update-switch'), cfg.auto_update !== false);
  if ($('update-source-select')) $('update-source-select').value = cfg.update_source || 'auto';

  $('s-timeout').value = cfg.timeout;
  $('v-timeout').textContent = `${Math.round(cfg.timeout)}s`;
  $('s-conf').value = cfg.yolo_conf;
  $('v-conf').textContent = Number(cfg.yolo_conf).toFixed(2);
  $('s-nb').value = cfg.min_neighbors;
  $('v-nb').textContent = String(cfg.min_neighbors);
  $('s-interval').value = cfg.interval;
  syncIntervalLock();
  syncDimLock();
  const truthWin = Number(cfg.sample_truth_window ?? cfg.input_window ?? 2);
  $('s-window').value = truthWin;
  $('v-window').textContent = `${Math.round(truthWin)}s`;
  const inputWin = Number(cfg.input_window ?? 2);
  $('s-input-window').value = inputWin;
  $('v-input-window').textContent = `${inputWin}s`;
  document.querySelectorAll('.slider').forEach(updateSliderFill);

  $('d-face').checked = !!cfg.detectors.FACE;
  $('d-profile').checked = !!cfg.detectors.PROFILE;
  $('d-upper').checked = !!cfg.detectors.UPPER;
  $('d-body').checked = !!cfg.detectors.BODY;
  $('c-autolearn').checked = !!cfg.auto_learn;
  setSwitch($('c-autostart'), autostart);
  const delay = Math.min(300, Math.max(0, Number(cfg.startup_delay) || 0));
  $('s-startup-delay').value = String(Math.round(delay / 10) * 10);
  $('v-startup-delay').textContent = formatDelay($('s-startup-delay').value);
  updateSliderFill($('s-startup-delay'));
  syncStartupDelayLock();
  const gm = cfg.game_mode || 'auto';
  $('s-game-mode').value = gm;
  $('v-game-mode').textContent = gm === 'always' ? '强制开启' : gm === 'off' ? '已关闭' : '自动识别';

  const sel = $('s-camera');
  const cameras = sel._cameras || [];
  const wanted = cfg.camera !== undefined && cfg.camera !== null ? String(cfg.camera) : '';
  if (wanted && [...sel.options].some((o) => o.value === wanted)) sel.value = wanted;
  else if (cameras.length) {
    const first = cameras[0];
    const idx = Array.isArray(first) ? first[0] : first.index;
    if (idx !== undefined) sel.value = String(idx);
  }
  syncIRRow();
  syncPresetRow();
  syncGPURow();
  syncCoreRow();
  renderRules();
}

// 渲染关于页的自动更新状态与按钮
function renderUpdate(u) {
  const el = $('update-status');
  const btn = $('btn-apply-update');
  if (!el || !u) return;
  const status = u.status || 'idle';
  el.textContent = u.message || (status === 'uptodate' ? '已是最新版本' : '暂未检查更新');
  if (btn) btn.hidden = !u.ready;
}

// 根据后端状态快照刷新监控画面、倒计时与状态栏
function renderState(s) {
  state = s;
  if (!s) return;
  renderUpdate(s.update);
  const timeout = Number(s.timeout || cfg.timeout || 30);
  const mode = $('mode-lbl');
  const main = $('main-status');
  main.className = 'status-main';
  let barPct = 0;
  let countTxt = `${Math.round(s.elapsed || 0)}s / ${Math.round(timeout)}s`;

  if (!s.enabled) {
    mode.textContent = '已停用';
    main.textContent = 'PresenceLock 未运行';
    main.classList.add('red');
    countTxt = '--';
  } else if (s.game_mode) {
    if (s.gate === 'TIMER HOLD') {
      mode.textContent = '游戏模式';
      main.textContent = '锁屏计时已冻结';
      countTxt = '冻结';
    } else if (s.gate === 'CAM OFF') {
      mode.textContent = '游戏模式';
      main.textContent = '推理与摄像头已暂停';
      countTxt = '暂停';
    } else {
      mode.textContent = '游戏模式';
      main.textContent = '推理已暂停 · 锁屏计时冻结';
      countTxt = '暂停';
    }
    main.classList.add('amber');
  } else if (s.camera_error) {
    mode.textContent = '摄像头异常';
    main.textContent = String(s.camera_error).slice(0, 26);
    main.classList.add('red');
    countTxt = '--';
  } else if (s.inspect) {
    mode.textContent = '观察模式';
    main.textContent = '暂停锁屏计时';
    main.classList.add('amber');
    countTxt = '暂停';
  } else if (s.stable) {
    mode.textContent = '监控中';
    main.textContent = '有人 · 不锁屏';
    main.classList.add('green');
    countTxt = `0s / ${Math.round(timeout)}s`;
  } else if (s.dimming) {
    mode.textContent = '即将锁屏';
    main.textContent = `即将锁屏 · ${Math.max(0, Math.ceil(s.remaining || 0))}s`;
    main.classList.add('red');
    // 暗屏阶段进度条继续按已等待时间推进到 100%，不要提前跳满卡住
    barPct = Math.min(100, Math.max(1, (s.elapsed || 0) / Math.max(1, timeout) * 100));
  } else {
    mode.textContent = '监控中';
    main.textContent = `无人 ${Math.round(s.elapsed || 0)}s · 倒计时中`;
    main.classList.add('blue');
    barPct = Math.min(100, Math.max(1, (s.elapsed || 0) / Math.max(1, timeout) * 100));
  }
  $('main-status').textContent = main.textContent;
  $('bar-fill').style.width = `${barPct}%`;
  $('bar-fill').classList.toggle('danger', !!s.dimming);
  $('foot-count').textContent = countTxt;
  $('m-count').textContent = countTxt;
  const speedTxt = Number(s.interval) <= 0 ? '全速' : `${Number(s.interval || 1).toFixed(1)}s 采样`;
  $('foot-cam').textContent = `摄像头 #${s.camera ?? '-'} · ${speedTxt}`;
  $('timing-lbl').textContent = s.debug
    ? `YOLO ${Math.round(s.detect_ms || 0)}ms · 全速`
    : speedTxt;

  const c = s.counts || {};
  const yolo = `${c.YOLO || 0} 人` + (s.yolo_max_conf ? ` · ${s.yolo_max_conf.toFixed(2)}` : '');
  $('m-yolo').textContent = yolo;
  $('m-haar').textContent = `${(c.FACE || 0) + (c.PROFILE || 0) + (c.UPPER || 0)} 命中`;
  $('m-hog').textContent = `${c.BODY || 0} 命中`;
  $('m-ir').textContent = s.ir_active ? (s.ir_hit ? '命中' : '待命') : '-';
  $('metric-ir').hidden = !s.ir_active;
  $('foot-summary').hidden = !!s.debug;
  $('foot-metrics').hidden = !s.debug;

  const st = s.sample_stats || {};
  sampleTotal = st.total || 0;
  $('sample-stat').textContent = `已留样 ${sampleTotal} 组（${st.positive || 0} 正 / ${st.negative || 0} 负）`
    + (st.last_time ? ` · 上次 ${st.last_time}` : '');

  // 状态横幅
  const banner = $('banner');
  let text = '', cls = '';
  if (!s.enabled) { text = 'PresenceLock 已停用，不会执行无人锁屏（可在托盘右键重新开启）'; cls = 'info'; }
  else if (s.game_mode) {
    text = s.gate === 'TIMER HOLD'
      ? '游戏模式程序生效：仅冻结锁屏计时，摄像头与推理保持运行'
      : s.gate === 'CAM OFF'
        ? '游戏模式程序生效：推理与摄像头已暂停，锁屏计时保持正常'
        : '游戏模式已生效：推理与摄像头已暂停，锁屏计时冻结；退出游戏后自动恢复';
    cls = 'info';
  }
  else if (s.inspect) { text = '观察模式已开启，暂停锁屏计时；可在「存在检测」中关闭观察模式恢复保护'; }
  if (s.camera_error) { text = `摄像头异常：${s.camera_error}`; cls = 'error'; }
  banner.hidden = !text;
  banner.className = 'banner' + (cls ? ' ' + cls : '');
  banner.textContent = text;
}

// ---------- 首次运行引导 / 更新须知 / 模型管理 ----------
const MB = (bytes) => ((Number(bytes) || 0) / 1048576).toFixed(1) + ' MB';

// 渲染模型勾选列表：模型管理只负责下载、启用、停用，可多选；
// 实际推理使用哪个核心模型、接入哪些辅助模型及组合方式在控制台选择
function renderModelList(container, models, checkedKeys, onChange) {
  container.innerHTML = '';
  const checked = new Set(checkedKeys || []);
  (models || []).forEach((m) => {
    const row = document.createElement('label');
    row.className = 'model-row' + (checked.has(m.key) ? ' checked' : '');
    const box = document.createElement('input');
    box.type = 'checkbox';
    box.value = m.key;
    box.checked = checked.has(m.key);
    const main = document.createElement('div');
    main.className = 'model-main';
    const title = document.createElement('div');
    title.className = 'model-title';
    title.appendChild(document.createTextNode(m.title || m.key));
    const badges = [];
    const hasDgpu = (Array.isArray(gpus) ? gpus : []).some((g) => g.discrete);
    if (m.is_new) badges.push(['new', '新版新增']);
    if (m.category === 'core') badges.push(['core', '核心']);
    if (m.recommended) badges.push(['rec', '推荐']);
    if (m.downloaded) badges.push(['ok', '已下载']);
    // 软提示：无独显时不禁用高精度模型，仅提醒推理可能较慢
    if (m.key === 'yolov8s' && !hasDgpu) badges.push(['warn', '无独显较慢']);
    badges.forEach(([cls, text]) => {
      const b = document.createElement('span');
      b.className = 'badge ' + cls;
      b.textContent = text;
      title.appendChild(b);
    });
    const desc = document.createElement('div');
    desc.className = 'model-desc';
    desc.textContent = m.desc || '';
    const meta = document.createElement('div');
    meta.className = 'model-meta';
    meta.textContent = `${m.file || ''} · ${MB(m.size)} · 程序适配版本 ${m.version || '1'}`;
    main.appendChild(title);
    main.appendChild(desc);
    main.appendChild(meta);
    row.appendChild(box);
    row.appendChild(main);
    box.onchange = () => {
      row.classList.toggle('checked', box.checked);
      if (onChange) onChange();
    };
    container.appendChild(row);
  });
}

function checkedModelKeys(container) {
  return Array.from(container.querySelectorAll('input[type="checkbox"]:checked')).map((el) => el.value);
}

function showSetupStep(step) {
  $('setup-mask').hidden = false;
  $('setup-step-onboarding').hidden = step !== 'onboarding';
  $('setup-step-whatsnew').hidden = step !== 'whatsnew';
  $('btn-setup-finish').hidden = step !== 'onboarding';
  $('btn-setup-ack').hidden = step !== 'whatsnew';
  $('setup-step-label').textContent = step === 'onboarding'
    ? '首次运行 · 模型推荐'
    : '新版本须知 · 新功能与变化';
}

function renderWhatsNew(entries) {
  const box = $('setup-whatsnew-list');
  box.innerHTML = '';
  (entries || []).forEach((e) => {
    const block = document.createElement('div');
    block.className = 'wn-block';
    const ver = document.createElement('div');
    ver.className = 'wn-ver';
    ver.textContent = 'PresenceLock ' + (e.version || '') + (e.date ? ' · ' + e.date : '');
    block.appendChild(ver);
    const addSec = (title, cls, items) => {
      if (!items || !items.length) return;
      const h = document.createElement('div');
      h.className = 'wn-sec ' + cls;
      h.textContent = title;
      const ul = document.createElement('ul');
      ul.className = 'wn-list';
      items.forEach((t) => {
        const li = document.createElement('li');
        li.textContent = t;
        ul.appendChild(li);
      });
      block.appendChild(h);
      block.appendChild(ul);
    };
    addSec('新功能', '', e.highlights);
    addSec('功能变化', 'changes', e.changes);
    box.appendChild(block);
  });
}

// 拉取模型清单并渲染「模型管理」页（含新版新增标记与下载状态）
async function loadModelManager() {
  try {
    const res = await window.pl.modelManager();
    if (!res || !res.ok) return;
    const newCount = (res.new_models || []).length;
    const cur = (res.models || []).find((m) => m.key === res.core_model);
    $('model-manager-sub').textContent =
      `已启用 ${res.installed.length} 个模型 · 当前推理核心：${cur ? cur.title : res.core_model}（在控制台切换）· 程序适配清单 ${res.catalog_version || '1'}` +
      (newCount ? ` · ${newCount} 个新版新增模型待选` : '');
    renderModelList($('model-manager-list'), res.models, res.installed);
  } catch (e) { /* 宿主尚未就绪 */ }
}

// 更新首次引导的模型下载进度条与提示文案
function updateSetupProgress(msg) {
  const done = Number(msg.done) || 0, total = Number(msg.total) || 0;
  const pct = total > 0 ? Math.min(100, Math.round(100 * done / total)) : 0;
  const bar = $('setup-progress'), label = $('setup-progress-label');
  bar.hidden = false;
  $('setup-progress-bar').style.width = pct + '%';
  label.textContent = `正在下载 ${done}/${total}${msg.key ? ' · ' + msg.key : ''}${msg.ok === false ? '（失败，可稍后在模型管理中重试）' : ''}`;
}

// 分发 C++ 宿主推送的状态、配置、引导消息与异步调用结果
function handleMessage(msg) {
  switch (msg.type) {
    case 'hello':
      cfg = msg.config || {};
      enabled = !!msg.enabled;
      inspect = !!msg.inspect;
      debugOn = false;
      gpus = msg.gpus || [];
      renderCameras(msg.cameras || []);
      syncGPURow();
      syncCoreRow();
      window.pl.info().then((info) => {
        autostart = !!info.isAutostart;
        $('about-version').textContent = `${info.version}${info.flavor ? ' · ' + info.flavor : ''}`;
        $('about-log').textContent = msg.log_path || info.logPath;
        if ($('about-samples')) $('about-samples').textContent = msg.sample_dir || info.sampleDir || '自动选择';
        if ($('about-model')) {
          const paths = cfg.model_paths || {};
          const mf = paths[cfg.core_model || 'yolov8n'] ||
                     Object.values(paths)[0] || 'models/yolov8n.onnx';
          $('about-model').textContent = `${mf}（${msg.compute_backend || 'ONNX Runtime'}）`;
        }
        syncControls();
      });
      break;
    // 首次运行引导：展示本机扫描结果与推荐模型勾选列表
    case 'onboarding': {
      const gpuNames = (msg.gpus || []).map((g) => g.name + (g.discrete ? '（独显）' : '')).join('、') || '未检测到独立显卡';
      const camNames = (msg.cameras || []).map((c) => `#${c.index} ${c.name}`).join('、') || '未检测到摄像头';
      $('setup-scan').innerHTML = '';
      const addLine = (label, value) => {
        const d = document.createElement('div');
        const s = document.createElement('strong');
        s.textContent = label + '：';
        d.appendChild(s);
        d.appendChild(document.createTextNode(value));
        $('setup-scan').appendChild(d);
      };
      addLine('本机显卡', gpuNames);
      addLine('摄像头', camNames);
      addLine('程序版本', msg.version || '');
      $('setup-title').textContent = '欢迎使用 PresenceLock';
      $('setup-sub').textContent = '首次运行 · 已扫描本机信息，请选择检测模型';
      $('setup-foot-tip').textContent = '可勾选要下载并启用的模型（核心模型可同时启用 YOLOv8n 与 YOLOv8s）；至少启用一个核心人体模型，之后可在「模型管理」中增删，在控制台选择实际使用的模型组合';
      renderModelList($('setup-model-list'), msg.models || [], msg.recommended || []);
      $('setup-progress').hidden = true;
      $('setup-progress-label').textContent = '';
      $('btn-setup-finish').disabled = false;
      showSetupStep('onboarding');
      break;
    }
    // 单步更新须知：新功能与功能变化，本版新增模型由 changelog 的 new_models 声明
    case 'whats_new': {
      const newList = msg.new_models || [];
      $('setup-title').textContent = '新版本须知';
      $('setup-sub').textContent = `从 ${msg.from || '旧版本'} 升级到 ${msg.to || ''} · 新功能与功能变化`;
      $('setup-foot-tip').textContent = newList.length
        ? `本版新增模型：${newList.join('、')}；可在「模型管理」中查看介绍并按需下载`
        : '确认后进入主界面；随时可在「关于」页重看版本说明';
      renderWhatsNew(msg.entries || []);
      $('btn-setup-ack').disabled = false;
      showSetupStep('whatsnew');
      break;
    }
    case 'cameras':
      renderCameras(msg.cameras || []);
      break;
    case 'setup_progress':
      updateSetupProgress(msg);
      break;
    case 'setup_done':
      $('setup-mask').hidden = true;
      $('btn-setup-finish').disabled = false;
      $('btn-setup-ack').disabled = false;
      if (!$('page-models').hidden) loadModelManager();
      break;
    case 'config':
      cfg = msg.config || cfg;
      if (typeof msg.enabled === 'boolean') enabled = msg.enabled;
      if (typeof msg.inspect === 'boolean') inspect = msg.inspect;
      if (typeof msg.debug === 'boolean') debugOn = msg.debug;
      syncControls();
      break;
    case 'enabled':
      enabled = !!msg.value;
      setSwitch($('master-switch'), enabled);
      break;
    case 'debug':
      debugOn = !!msg.value;
      setSwitch($('debug-switch'), debugOn);
      break;
    case 'state':
      renderState(msg.data);
      break;
    case 'frame': {
      const img = $('frame-img');
      img.src = 'data:image/jpeg;base64,' + msg.data;
      img.hidden = false;
      $('frame-placeholder').hidden = true;
      break;
    }
    case 'learn_progress': {
      if (!learnBusy) break;  // 后台自动学习不打扰用户
      const done = Math.round(msg.done || 0), total = Math.round(msg.total || 0);
      const p = total > 0 ? Math.min(100, Math.round(100 * done / total)) : 0;
      $('learn-progress').hidden = false;
      $('learn-progress-bar').style.width = p + '%';
      $('learn-box').textContent = `正在回放 ${done}/${total} 组留样… (${p}%)`;
      break;
    }
    case 'learn': {
      learnBusy = false;
      $('btn-learn').disabled = false;
      $('btn-learn').textContent = '开始学习';
      $('learn-progress').hidden = true;
      $('learn-progress-bar').style.width = '0%';
      const res = msg.result || msg;
      if (!res.ok) {
        $('learn-box').textContent = '学习失败：' + (res.reason || '未知原因');
        rec = null;
        lastLearnSummary = '';
        $('btn-apply').disabled = true;
        return;
      }
      rec = res.recommend || {};
      learnSampleTotal = res.usable || res.total || 0;
      const cur = res.current || {};
      const num = (v, d = 0) => (typeof v === 'number' && isFinite(v)) ? v : d;
      const pct = (v) => (num(v) * 100).toFixed(0) + '%';
      lastLearnSummary =
        `当前参数：YOLO ${num(cur.yolo_conf).toFixed(2)} / 人脸严格度 ${Math.round(num(cur.min_neighbors))} -> 召回 ${pct(cur.recall)}，误报 ${Math.round(num(cur.false_positive))}\n` +
        `推荐参数：YOLO ${num(rec.yolo_conf).toFixed(2)} / 人脸严格度 ${Math.round(num(rec.min_neighbors))} -> 召回 ${pct(rec.recall)}，误报 ${Math.round(num(rec.false_positive))}\n` +
        `共 ${learnSampleTotal} 组有效留样；点「应用推荐」热生效并写回 config.json`;
      $('learn-box').textContent = lastLearnSummary;
      $('btn-apply').disabled = false;
      // 是否保留留样的询问推迟到「应用推荐」之后，避免学习完立刻打断用户
      break;
    }
    case 'review': {
      if (msg.error) { $('learn-box').textContent = '复核失败：' + msg.error; return; }
      if (msg.items) {
        reviewItems = msg.items;
        if (!reviewItems.length) {
          reviewIndex = -1;
          $('review-list').innerHTML = '';
          $('review-count').textContent = '（暂无留样）';
          $('review-thumb').hidden = true;
          $('review-empty').hidden = false;
          $('review-empty').textContent = '暂无留样图片；开启漏检留样后，判无人但仍有键鼠操作时会自动保存图片';
          $('review-meta').textContent = '';
          $('review-label-row').hidden = true;
          return;
        }
        if (reviewIndex < 0 || reviewIndex >= reviewItems.length) reviewIndex = 0;
        renderReviewList(reviewItems);
        loadReviewThumb();
      }
      if (msg.thumb !== undefined) {
        const img = $('review-thumb');
        const empty = $('review-empty');
        if (msg.thumb) {
          img.src = 'data:image/jpeg;base64,' + msg.thumb;
          img.hidden = false;
          empty.hidden = true;
        } else {
          img.hidden = true;
          empty.hidden = false;
          empty.textContent = msg.thumb_error ? ('图片读取失败：' + msg.thumb_error) : '暂无预览图片';
        }
        if (msg.sample_label) $('review-label').value = msg.sample_label;
        const meta = msg.meta || {};
        const bits = [];
        if (meta.time) bits.push(meta.time);
        if (meta.gate) bits.push('判定门：' + meta.gate);
        if (meta.yolo_conf !== undefined) bits.push('YOLO 置信度：' + Number(meta.yolo_conf).toFixed(2));
        if (meta.last_input_sec !== undefined) bits.push('最近键鼠：' + Number(meta.last_input_sec).toFixed(2) + 's 前');
        if (meta.counts && typeof meta.counts === 'object') {
          const c = Object.entries(meta.counts).filter(([, v]) => v > 0)
            .map(([k, v]) => `${k}=${v}`).join(' ');
          if (c) bits.push('检测：' + c);
        }
        $('review-meta').textContent = bits.join(' · ');
        $('review-label-row').hidden = false;
      }
      break;
    }
    case 'cleared': {
      if (!msg.ok) {
        $('learn-box').textContent = '清除留样失败：' + (msg.reason || '未知原因');
        break;
      }
      reviewItems = [];
      reviewIndex = -1;
      sampleTotal = 0;
      $('sample-stat').textContent = '已留样 0 组（0 正 / 0 负）';
      $('review-panel').hidden = true;
      if (lastLearnSummary) {
        $('learn-box').textContent = lastLearnSummary +
          `\n已按你的选择清除 ${msg.removed || 0} 个留样文件（日志与配置保留）。`;
        lastLearnSummary = '';
      } else {
        $('learn-box').textContent = `已清除 ${msg.removed || 0} 个留样文件（日志与配置保留）。`;
        rec = null;
        $('btn-apply').disabled = true;
      }
      break;
    }
  }
}

// 渲染摄像头下拉框
function renderCameras(cameras) {
  const sel = $('s-camera');
  sel._cameras = cameras;
  sel.innerHTML = '';
  if (!cameras.length) {
    const o = document.createElement('option');
    o.value = ''; o.textContent = '未枚举到摄像头';
    sel.appendChild(o);
    syncGPURow();
    syncCoreRow();
    return;
  }
  for (const c of cameras) {
    const idx = Array.isArray(c) ? c[0] : c.index;
    const name = Array.isArray(c) ? c[1] : c.name;
    if (idx === undefined || idx === null) continue;
    const o = document.createElement('option');
    o.value = String(idx);
    o.textContent = `#${idx}  ${name || '未命名设备'}`;
    sel.appendChild(o);
  }
  const wanted = cfg.camera !== undefined && cfg.camera !== null ? String(cfg.camera) : '';
  if (wanted && [...sel.options].some((o) => o.value === wanted)) sel.value = wanted;
  syncIRRow();
  syncPresetRow();
  syncGPURow();
  syncCoreRow();
  renderRules();
}

// 渲染漏检留样复核列表（点击条目即显示对应图片）
function renderReviewList(items) {
  const box = $('review-list');
  box.innerHTML = '';
  const names = { positive: '漏检正样本', negative: '确认无人', excluded: '剔除' };
  $('review-count').textContent = `(${items.length} 组)`;
  items.forEach((it, idx) => {
    const row = document.createElement('div');
    row.className = 'review-item' + (idx === reviewIndex ? ' active' : '');
    const name = document.createElement('span');
    name.className = 'name';
    name.textContent = `${it.time || it.raw}  ${it.gate || ''}`;
    name.title = it.raw;
    row.onclick = (e) => {
      if (e.target.tagName === 'SELECT') return;
      reviewIndex = idx;
      renderReviewList(reviewItems);
      loadReviewThumb();
    };
    const lbl = document.createElement('span');
    lbl.className = 'lbl';
    lbl.textContent = names[it.label] || it.label || '';
    const sel = document.createElement('select');
    for (const [k, v] of Object.entries(names)) {
      const o = document.createElement('option');
      o.value = k; o.textContent = v;
      if (k === it.label) o.selected = true;
      sel.appendChild(o);
    }
    sel.onchange = () => {
      send({ cmd: 'review', action: 'label', sample: it.raw, label: sel.value });
      it.label = sel.value;
      lbl.textContent = names[sel.value] || '';
      send({ cmd: 'sample_stats' });
      // 标完自动跳到下一张，方便连续复核
      if (reviewIndex < reviewItems.length - 1) {
        reviewIndex += 1;
        renderReviewList(reviewItems);
        loadReviewThumb();
      }
    };
    row.appendChild(name);
    row.appendChild(lbl);
    row.appendChild(sel);
    box.appendChild(row);
  });
  const active = box.querySelector('.review-item.active');
  if (active) active.scrollIntoView({ block: 'nearest' });
}

// 请求当前选中留样的图片（原图或检测框标注图）
function loadReviewThumb() {
  const it = reviewItems[reviewIndex];
  if (!it) return;
  $('review-label-row').hidden = true;
  $('review-empty').hidden = false;
  $('review-empty').textContent = '正在加载留样图片…';
  $('review-thumb').hidden = true;
  $('btn-review-view').textContent = reviewView === 'annot' ? '查看原图' : '查看检测框';
  $('btn-review-prev').disabled = reviewIndex <= 0;
  $('btn-review-next').disabled = reviewIndex >= reviewItems.length - 1;
  send({ cmd: 'review', action: 'thumb', sample: it.raw, view: reviewView });
}

// 绑定全部页面切换、控件变更与按钮点击事件
function bindEvents() {
  // 导航
  document.querySelectorAll('.nav-item').forEach((b) => {
    b.onclick = () => {
      document.querySelectorAll('.nav-item').forEach((x) => x.classList.remove('active'));
      b.classList.add('active');
      document.querySelectorAll('.page').forEach((p) => {
        p.hidden = p.id !== 'page-' + b.dataset.page;
      });
      if (b.dataset.page === 'models') loadModelManager();
    };
  });

  // 开关
  $('master-switch').onclick = () => {
    enabled = !enabled;
    setSwitch($('master-switch'), enabled);
    send({ cmd: 'set_enabled', value: enabled });
  };
  $('obs-switch').onclick = () => {
    inspect = !inspect;
    setSwitch($('obs-switch'), inspect);
    send({ cmd: 'set_inspect', value: inspect });
  };
  $('samples-switch').onclick = () => {
    cfg.samples = !cfg.samples;
    setSwitch($('samples-switch'), cfg.samples);
    patchConfig({ samples: cfg.samples });
  };
  $('debug-switch').onclick = () => {
    debugOn = !debugOn;
    setSwitch($('debug-switch'), debugOn);
    send({ cmd: 'set_debug', value: debugOn });
  };
  $('fs-switch').onclick = () => {
    cfg.full_speed = !cfg.full_speed;
    syncIntervalLock();
    patchConfig({ full_speed: cfg.full_speed });
  };

  // 滑块：拖动即时更新显示，防抖 120ms 下发后端热生效
  const slider = (id, valId, fmt, key, parse) => {
    const el = $(id);
    el.oninput = () => {
      if (el.disabled) return;
      const v = parse(el.value);
      $(valId).textContent = fmt(v);
      updateSliderFill(el);
      patchConfig({ [key]: v, _key: key }, 120);
    };
  };
  slider('s-timeout', 'v-timeout', (v) => `${Math.round(v)}s`, 'timeout', Number);
  // 暗屏时长上限随锁屏阈值联动，避免出现「暗屏时长 > 无人阈值」的边界情况
  $('s-timeout').addEventListener('input', () => {
    cfg.timeout = Number($('s-timeout').value);
    syncDimLock();
  });
  slider('s-conf', 'v-conf', (v) => v.toFixed(2), 'yolo_conf', Number);
  slider('s-nb', 'v-nb', (v) => String(Math.round(v)), 'min_neighbors', Number);
  slider('s-interval', 'v-interval', (v) => (cfg.full_speed ? '全速' : `${v.toFixed(1)}s`), 'interval', Number);
  slider('s-dim', 'v-dim', (v) => `${Math.round(v)}s`, 'dim_seconds', Number);
  slider('s-input-window', 'v-input-window', (v) => `${v}s`, 'input_window', Number);
  slider('s-window', 'v-window', (v) => `${Math.round(v)}s`, 'sample_truth_window', Number);
  slider('s-startup-delay', 'v-startup-delay', formatDelay, 'startup_delay', Number);

  // 检测器与摄像头
  for (const [id, key] of [['d-face', 'FACE'], ['d-profile', 'PROFILE'],
                           ['d-upper', 'UPPER'], ['d-body', 'BODY']]) {
    $(id).onchange = () => patchConfig({ detectors: { [key]: $(id).checked } });
  }
  $('s-camera').onchange = () => {
    const info = selectedCameraInfo();
    const supported = !!(info && (info.hello_supported || info.helloSupported));
    const patch = { camera: $('s-camera').value };
    if (!supported && cfg.use_ir) {
      cfg.use_ir = false;
      patch.use_ir = false;
    }
    patchConfig(patch);
    syncIRRow();
  };
  $('c-use-ir').onclick = () => {
    cfg.use_ir = !cfg.use_ir;
    setSwitch($('c-use-ir'), cfg.use_ir);
    patchConfig({ use_ir: cfg.use_ir });
  };
  $('s-preset').onchange = () => {
    const p = PRESETS.find((x) => x.id === $('s-preset').value);
    if (!p) return;
    cfg.model_preset = p.id;
    cfg.face_model = p.face_model;
    cfg.detectors.FACE = p.face;
    cfg.detectors.PROFILE = p.face;
    cfg.detectors.UPPER = p.face;
    cfg.detectors.POSE = p.pose;
    $('v-preset').textContent = p.short;
    $('preset-hint').textContent = presetHint(p);
    const faceLbl = $('face-model-lbl');
    if (faceLbl) faceLbl.textContent = p.face ? (p.face_model === 'scrfd' ? 'SCRFD 人脸' : 'YuNet 人脸') : `仅 ${coreModelName(cfg.core_model)} 核心`;
    patchConfig({ model_preset: p.id, face_model: p.face_model,
                  detectors: { FACE: p.face, PROFILE: p.face,
                               UPPER: p.face, POSE: p.pose } });
  };
  $('s-game-mode').onchange = () => {
    const gm = $('s-game-mode').value;
    cfg.game_mode = gm;
    $('v-game-mode').textContent = gm === 'always' ? '强制开启' : gm === 'off' ? '已关闭' : '自动识别';
    patchConfig({ game_mode: gm });
  };

  $('btn-rule-add').onclick = () => openRuleModal('focus');
  $('btn-rule-close').onclick = closeRuleModal;
  $('btn-rule-cancel').onclick = closeRuleModal;
  $('btn-rule-save').onclick = saveRuleModal;
  $('rule-modal').onclick = (e) => { if (e.target === $('rule-modal')) closeRuleModal(); };
  $('rule-match').onkeydown = (e) => { if (e.key === 'Enter') saveRuleModal(); };
  $('rule-hide-system').onchange = renderRecentProcs;
  $('btn-rule-refresh').onclick = loadRecentProcs;
  $('btn-rule-browse').onclick = async () => {
    try {
      const res = await window.pl.pickExe();
      if (res && res.ok && res.path) {
        $('rule-match').value = res.path;
        $('rule-modal-tip').textContent = '';
      }
    } catch (_) { $('rule-modal-tip').textContent = '当前运行环境不支持浏览选择程序，请手动输入'; }
  };
  $('rule-select-all').onchange = () => {
    const on = $('rule-select-all').checked;
    document.querySelectorAll('#rule-list .rule-check').forEach((c) => { c.checked = on; });
    syncRuleSelection();
  };
  $('btn-rule-del-sel').onclick = () => {
    const all = getRules();
    const checks = Array.from(document.querySelectorAll('#rule-list .rule-check'));
    const keep = all.filter((_, i) => !(checks[i] && checks[i].checked));
    if (keep.length === all.length) return;
    saveRules(keep);
    ruleTip(`已移出 ${all.length - keep.length} 个程序`);
  };
  $('btn-rule-fg').onclick = async () => {
    try {
      const res = await window.pl.foregroundProcess();
      if (res && res.ok && res.exe) {
        const m = res.exe;
        const next = getRules().filter((r) => r.match.toLowerCase() !== m.toLowerCase());
        next.push({ match: m, trigger: 'focus' });
        saveRules(next);
        ruleTip(`已记住：${m}（默认只要焦点即触发，可在列表中调整）`);
      } else {
        ruleTip('未检测到可记录的外部程序，请先打开目标程序再点此按钮');
      }
    } catch (_) { ruleTip('当前运行环境不支持读取前台程序'); }
  };

  $('s-gpu').onchange = async () => {
    const dev = $('s-gpu').value;
    const label = $('s-gpu').selectedOptions[0].textContent.split(' · ')[0];
    // 预测切换后自动采用的核心模型，便于重启提示明确告知
    const cores = enabledCoreModels();
    const map = cfg.device_core_models || {};
    let nextCore = String(map[dev] || '');
    if (!cores.includes(nextCore)) {
      nextCore = cores.includes(cfg.core_model) ? cfg.core_model : (cores[0] || 'yolov8n');
    }
    cfg.compute_device = dev;
    cfg.core_model = nextCore;
    $('v-gpu').textContent = label;
    patchConfig({ compute_device: dev });
    try {
      await window.pl.restartDialog({
        title: '需要重启以切换推理设备',
        message: `推理设备将切换为「${label}」，该设备记忆的核心模型为「${coreModelName(nextCore)}」。\n\n` +
                 '切换推理设备（及随之采用的核心模型）需要重启程序以重新加载 ONNX 推理会话。点击下方按钮立即重启，重启期间存在检测会短暂暂停。'
      });
      await window.pl.restart();
    } catch (e) { /* ignore */ }
  };

  // 控制台：核心人体模型选择（按推理设备分别记忆，切换需重启）
  $('s-core').onchange = async () => {
    const core = $('s-core').value;
    if (core !== 'yolov8s' && core !== 'yolov8n') return;
    cfg.core_model = core;
    $('v-core').textContent = coreModelName(core);
    patchConfig({ core_model: core });
    try {
      await window.pl.restartDialog({
        title: '需要重启以切换核心模型',
        message: `核心人体模型将切换为「${coreModelName(core)}」（仅作用于当前推理设备，其它设备保持各自记忆的核心模型）。\n\n` +
                 '切换核心模型需要重启程序以重新加载 ONNX 推理会话。点击下方按钮立即重启，重启期间存在检测会短暂暂停。'
      });
      await window.pl.restart();
    } catch (e) { /* ignore */ }
  };

  // 开机自启
  $('c-autostart').onclick = async () => {
    if (autostartBusy) return;
    autostartBusy = true;
    const want = !autostart;
    setSwitch($('c-autostart'), want);
    syncStartupDelayLock();
    try {
      const res = await window.pl.setAutostart(want);
      if (!res.ok) {
        setSwitch($('c-autostart'), autostart);
        syncStartupDelayLock();
        $('learn-box').textContent = `开机自启设置失败：${res.reason || '仅安装包模式支持'}`;
      } else {
        autostart = !!res.openAtLogin;
        setSwitch($('c-autostart'), autostart);
        syncStartupDelayLock();
      }
    } finally {
      autostartBusy = false;
    }
  };
  $('c-autolearn').onchange = () => patchConfig({ auto_learn: $('c-autolearn').checked });

  // 学习与复核
  $('btn-learn').onclick = () => {
    if (learnBusy) return;
    learnBusy = true;
    lastLearnSummary = '';
    $('btn-learn').disabled = true;
    $('btn-learn').textContent = '学习中…';
    $('learn-progress').hidden = false;
    $('learn-progress-bar').style.width = '0%';
    $('learn-box').textContent = '正在启动样本回放学习…';
    send({ cmd: 'learn' });
  };
  $('btn-apply').onclick = async () => {
    if (!rec) return;
    patchConfig({ yolo_conf: rec.yolo_conf, min_neighbors: rec.min_neighbors });
    $('learn-box').textContent += '\n已应用推荐参数并写入 config.json。';
    // 应用推荐之后再询问是否保留留样；自动学习不会主动弹窗
    if (learnSampleTotal > 0) {
      const keep = await window.pl.askKeepSamples({ total: learnSampleTotal });
      if (!keep) send({ cmd: 'clear_samples' });
    }
  };
  $('btn-review').onclick = () => {
    const open = $('review-panel').hidden;
    $('review-panel').hidden = !open;
    if (open) { reviewView = 'raw'; send({ cmd: 'review', action: 'list' }); }
  };
  $('btn-review-close').onclick = () => { $('review-panel').hidden = true; };
  $('btn-review-prev').onclick = () => {
    if (reviewIndex > 0) { reviewIndex -= 1; renderReviewList(reviewItems); loadReviewThumb(); }
  };
  $('btn-review-next').onclick = () => {
    if (reviewIndex < reviewItems.length - 1) { reviewIndex += 1; renderReviewList(reviewItems); loadReviewThumb(); }
  };
  $('btn-review-view').onclick = () => {
    reviewView = reviewView === 'raw' ? 'annot' : 'raw';
    loadReviewThumb();
  };
  document.addEventListener('keydown', (e) => {
    if ($('review-panel').hidden) return;
    if (e.target && (e.target.tagName === 'SELECT' || e.target.tagName === 'INPUT')) return;
    if (e.key === 'ArrowLeft' && reviewIndex > 0) $('btn-review-prev').click();
    else if (e.key === 'ArrowRight' && reviewIndex < reviewItems.length - 1) $('btn-review-next').click();
  });
  $('btn-open-samples').onclick = () => window.pl.openDir('samples');
  $('btn-clear-samples').onclick = async () => {
    const ok = await window.pl.confirm({ total: sampleTotal });
    if (ok) send({ cmd: 'clear_samples' });
  };
  $('btn-open-log').onclick = () => window.pl.openDir('log');
  $('btn-about-samples').onclick = () => window.pl.openDir('samples');
  $('btn-github').onclick = () => window.pl.openUrl('https://github.com/buzhirui/presencelock-native');
  if ($('btn-gitee')) $('btn-gitee').onclick = () => window.pl.openUrl('https://gitee.com/buzhirui/presencelock-native');
  if ($('update-source-select')) {
    $('update-source-select').onchange = () => {
      patchConfig({ update_source: $('update-source-select').value });
    };
  }
  if ($('auto-update-switch')) {
    $('auto-update-switch').onclick = () => {
      const want = cfg.auto_update === false;
      patchConfig({ auto_update: want });
      setSwitch($('auto-update-switch'), want);
    };
  }
  if ($('btn-check-update')) {
    $('btn-check-update').onclick = () => {
      $('update-status').textContent = '正在检查更新…';
      window.pl.checkUpdate().catch(() => {});
    };
  }
  if ($('btn-apply-update')) {
    $('btn-apply-update').onclick = () => {
      $('update-status').textContent = '正在安装更新…';
      window.pl.applyUpdate().catch(() => {});
    };
  }

  // 首次运行引导 / 更新须知 / 全新模型选择
  $('btn-setup-finish').onclick = () => {
    const keys = checkedModelKeys($('setup-model-list'));
    if (!keys.some((k) => k === 'yolov8s' || k === 'yolov8n')) {
      $('setup-foot-tip').textContent = '请至少勾选一个核心人体模型（YOLOv8n 或 YOLOv8s）';
      return;
    }
    $('btn-setup-finish').disabled = true;
    $('setup-progress').hidden = false;
    $('setup-progress-label').textContent = '正在保存配置并下载所选模型…';
    send({ cmd: 'finishOnboarding', models: keys });
  };
  $('btn-setup-ack').onclick = () => {
    $('btn-setup-ack').disabled = true;
    send({ cmd: 'ackWhatsNew' });
  };

  // 模型管理：随时重新选择、增删模型；动态生效，必要时强制重启
  $('btn-model-refresh').onclick = () => loadModelManager();
  $('btn-model-save').onclick = async () => {
    const keys = checkedModelKeys($('model-manager-list'));
    if (!keys.some((k) => k === 'yolov8s' || k === 'yolov8n')) {
      $('model-manager-tip').textContent = '请至少启用一个核心人体模型（YOLOv8n 或 YOLOv8s），再保存。';
      return;
    }
    const btn = $('btn-model-save');
    btn.disabled = true;
    try {
      const res = await window.pl.saveModels({ models: keys });
      if (!res || !res.ok) {
        $('model-manager-tip').textContent = '保存失败：' + ((res && res.reason) || '请至少启用一个核心人体模型。');
        return;
      }
      if (res.needs_restart) {
        await window.pl.restartDialog({
          title: '需要重启以应用模型配置',
          message: (res.restart_reason || '模型配置变更需要重启程序才能生效。') +
                   '\n\n点击下方按钮立即重启，重启期间存在检测会短暂暂停。'
        });
        await window.pl.restart();
        return;
      }
      const dl = res.to_download || [];
      $('model-manager-tip').textContent = dl.length
        ? '已保存并立即生效；新增模型正在后台下载，完成后自动启用。实际使用哪个核心模型、检测组合与推理设备请在控制台选择。'
        : '已保存并立即生效；模型启停状态已更新，控制台可选的核心模型与检测组合已同步。';
      cfg.installed_models = res.installed || keys;
      if (res.core_model) cfg.core_model = res.core_model;
      if (res.model_preset) cfg.model_preset = res.model_preset;
      syncPresetRow();
      syncCoreRow();
      syncGPURow();
      loadModelManager();
    } catch (e) {
      $('model-manager-tip').textContent = '保存模型配置时发生错误，请重试。';
    } finally {
      btn.disabled = false;
    }
  };
  if ($('btn-about-changelog')) {
    $('btn-about-changelog').onclick = () => send({ cmd: 'showWhatsNew' });
  }
}

// 切换浅色/深色主题样式
function applyTheme(dark) {
  document.documentElement.classList.toggle('dark', !!dark);
}

if (window.matchMedia) {
  applyTheme(window.matchMedia('(prefers-color-scheme: dark)').matches);
}
// 注册双消息通道并通知宿主前端已就绪
function initBridge() {
  if (!window.pl || window.__plUiReady) return;
  window.__plUiReady = true;
  window.pl.onData(handleMessage);
  window.pl.onTheme((msg) => applyTheme(msg && msg.dark));
  window.pl.info().then((info) => applyTheme(info && info.dark)).catch(() => {});
  bindEvents();
  send({ cmd: '__ui_ready' });  // 通知 C++ 宿主可以推送 hello 与初始状态
}
window.__plBridgeInit = initBridge;
if (window.pl) initBridge();
