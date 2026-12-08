'use strict';

const $ = (id) => document.getElementById(id);
const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

let status = null;
let pairing = null;
let pomodoroStatus = null;
let activeTab = 'status';
let networksLoaded = false;
let toastTimer = null;
let selectedSsid = '';
let selectedSecure = true;
let settingsDirty = false;

const tabPaths = { status: '/', wifi: '/wifi', pair: '/pair', settings: '/settings' };

function toast(message) {
  const node = $('toast');
  node.textContent = message;
  node.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { node.hidden = true; }, 1800);
}

async function api(path, options) {
  const response = await fetch(path, options);
  const text = await response.text();
  let data = null;
  try { data = text ? JSON.parse(text) : null; } catch (e) { data = null; }
  if (!response.ok) {
    const message = data && data.error ? data.error : 'HTTP ' + response.status;
    throw new Error(message);
  }
  return data;
}

function setText(id, value) {
  const node = $(id);
  if (node) node.textContent = value == null || value === '' ? '—' : value;
}

function stripScheme(url) {
  return String(url || '').replace(/^https?:\/\//, '').replace(/\/+$/, '');
}

function showTab(tab, updateUrl) {
  activeTab = tab;
  $$('[data-page]').forEach((page) => { page.hidden = page.dataset.page !== tab; });
  $$('.tab').forEach((button) => button.classList.toggle('is-on', button.dataset.tab === tab));
  $('appScroll').scrollTop = 0;
  if (updateUrl !== false) {
    const path = tabPaths[tab] || '/';
    try { history.replaceState(null, '', path); } catch (e) { /* 忽略 */ }
  }
  if (tab === 'wifi' && !networksLoaded) scanNetworks();
  if (tab === 'settings' && status && !settingsDirty) fillSettings(status, true);
  if (tab === 'pair' && status) renderPairing();
}

function setPill(node, text, kind) {
  if (!node) return;
  node.className = 'pill' + (kind ? ' ' + kind : '');
  node.innerHTML = '<i></i>';
  node.appendChild(document.createTextNode(text));
}

function applyStatus(s) {
  status = s;
  const p = s.pairing || {};
  pairing = p;
  const bound = p.state === 'bound';
  const pending = p.state === 'pairing';

  setText('deviceName', p.device_name || 'dibao');
  setText('deviceSub', s.device_id || s.hardware_id || '设备配网');
  const pill = $('connPill');
  if (bound) setPill(pill, '已绑定', 'ok');
  else if (s.wifi_status === 2) setPill(pill, '在线', 'ok');
  else if (s.wifi_mode === 1) setPill(pill, '配网中', 'warn');
  else setPill(pill, '离线', '');

  $('pendingBanner').hidden = !pending;
  if (pending) setText('pendingCode', p.pairing_code || '------');
  $('boundBanner').hidden = !bound;
  if (bound) setText('boundText', p.user_name ? '用户 ' + p.user_name : '设备已归属账号');
  $('setupBanner').hidden = pending || bound;
  if (!pending && !bound) {
    let message = p.message || '请配置网络和服务器';
    if (s.wifi_status !== 2) message = '请先连接 WiFi';
    else if (!s.api_base_url) message = '请填写服务器地址';
    setText('setupText', message);
  }

  const title = s.title || (bound ? '等待内容' : '设备还没有内容');
  setText('heroTitle', title);
  setText('heroMeta', s.published_at ? '发布于 ' + s.published_at : (bound ? '设备已绑定，等待推送' : '完成绑定后开始显示'));
  setText('statusSsid', s.ssid || '未连接');
  setText('statusIp', s.ip || (s.wifi_mode === 1 ? '配网热点 192.168.4.1' : '未连接'));
  setText('statusServer', s.api_base_url ? stripScheme(s.api_base_url) : '未配置');
  setText('statusServerState', s.api_base_url ? (s.wifi_status === 2 ? '已连接' : '等待网络') : '未配置');
  setText('infoDevice', s.device_id || '未注册');
  setText('infoFirmware', s.firmware || '—');
  setText('infoModel', s.model || '—');
  setText('infoIp', s.ip || (s.wifi_mode === 1 ? '192.168.4.1' : '—'));
  setText('infoConfig', s.config_state || '—');

  setText('currentSsid', s.ssid || '未连接');
  setText('currentIp', s.ip ? s.ip + (s.ssid ? ' · 已连接' : '') : '请选择 WiFi');
  setText('wifiPageState', s.wifi_status === 2 ? '已连接' : (s.wifi_mode === 1 ? '配网模式' : '未连接'));
  setPill($('currentPill'), s.wifi_status === 2 ? '已连接' : '未连接', s.wifi_status === 2 ? 'ok' : '');
  if (!settingsDirty && document.activeElement !== $('serverInput')) $('serverInput').value = s.api_base_url || '';
  if (!settingsDirty) fillSettings(s);
  if (s.pomodoro) {
    pomodoroStatus = s.pomodoro;
    renderPomodoro();
  }
  renderPairing();
}

function renderPomodoro() {
  const p = pomodoroStatus || {};
  const enrolled = Boolean(p.enrolled);
  const advertising = Boolean(p.advertising);
  const remaining = Math.max(0, Math.round((p.enroll_remaining_ms || 0) / 1000));
  const name = p.device_name || 'Dibao-XXXX';
  setText('focusDeviceName', name);

  const stateNode = $('focusState');
  const hintNode = $('focusHint');
  const pill = $('focusPill');
  const enroll = $('focusEnroll');
  const clear = $('focusClear');
  if (!stateNode) return;

  if (advertising) {
    stateNode.textContent = '等待 iPhone 配对';
    hintNode.textContent = remaining > 0
      ? '剩余 ' + remaining + ' 秒，在 iPhone「设置 → 蓝牙」中选择 ' + name
      : '配对窗口即将结束';
    setPill(pill, '配对中', 'warn');
    enroll.textContent = '等待配对…';
    enroll.disabled = true;
  } else if (enrolled) {
    stateNode.textContent = p.present ? '已检测到手机' : '已配对手机';
    hintNode.textContent = p.fingerprint ? 'IRK 指纹 ' + p.fingerprint : '手机密钥只保存在设备本地';
    setPill(pill, p.present ? '在场' : '已配对', 'ok');
    enroll.textContent = '重新配对';
    enroll.disabled = false;
  } else {
    stateNode.textContent = '未配对手机';
    hintNode.textContent = p.enabled === false
      ? '功能未启用：请先在 dibao 用户管理页的「专注」中开启'
      : '配对后设备会通过蓝牙判断你在不在附近';
    setPill(pill, '未配对', '');
    enroll.textContent = '开始配对手机';
    enroll.disabled = p.initialized === false;
  }
  clear.hidden = !enrolled || advertising;
  if (p.pending_sessions > 0) {
    hintNode.textContent += ' · 待上传 ' + p.pending_sessions + ' 条会话';
  }
}

function renderPairing() {
  if (!status) return;
  const p = status.pairing || {};
  const bound = p.state === 'bound';
  const pending = p.state === 'pairing';
  $('pairPending').hidden = !pending;
  $('boundCard').hidden = !bound;
  $('pairMessage').hidden = pending || bound;
  $('pairStateText').textContent = bound ? '已绑定' : (pending ? '等待确认' : '未连接');
  setText('pairDeviceName', p.device_name || 'dibao 设备');
  setText('pairDeviceId', status.device_id || status.hardware_id || '—');
  const statePill = $('deviceStatePill');
  if (bound) {
    setPill(statePill, '已绑定', 'ok');
    setText('boundUserName', p.user_name ? '已绑定 ' + p.user_name : '已绑定');
    setText('boundDeviceName', p.device_name || '设备可以开始使用');
  } else if (pending) {
    setPill(statePill, '待绑定', 'warn');
    setText('pairCode', p.pairing_code || '------');
    const base = p.server_url || status.api_base_url || '';
    const code = p.pairing_code || '';
    const open = $('openBind');
    if (base && code) {
      const link = base.replace(/\/+$/, '') + '/pair?code=' + encodeURIComponent(code);
      open.href = link;
      open.style.pointerEvents = '';
      open.style.opacity = '';
      setText('bindLink', stripScheme(link));
    } else {
      open.href = '#';
      open.style.pointerEvents = 'none';
      open.style.opacity = '.5';
      setText('bindLink', '等待服务器地址');
    }
  } else {
    setPill(statePill, p.state === 'registering' ? '注册中' : '未绑定', '');
    setText('pairMessageText', p.message || (p.state === 'setup' ? '请先配置服务器地址' : '等待设备注册…'));
  }
}

function fillSettings(s, force) {
  if (!s) return;
  if (!force && settingsDirty) return;
  const seconds = Math.round((s.next_interval_ms || 60000) / 1000);
  if (document.activeElement !== $('customSec')) $('customSec').value = seconds;
  $$('.chip[data-sec]').forEach((chip) => chip.classList.toggle('is-on', Number(chip.dataset.sec) === seconds));
  const flip = Number(s.display_flip || 0);
  $$('#flipSeg button').forEach((button) => button.classList.toggle('is-on', Number(button.dataset.flip) === flip));
}

async function refresh() {
  try {
    const s = await api('/api/status');
    applyStatus(s);
  } catch (e) {
    setPill($('connPill'), '离线', '');
  }
}

function signalBars(rssi) {
  const value = Number(rssi);
  if (value >= -55) return 4;
  if (value >= -67) return 3;
  if (value >= -78) return 2;
  return 1;
}

function renderNetworks(list) {
  const container = $('wifiList');
  container.innerHTML = '';
  if (!list.length) {
    container.innerHTML = '<div class="empty">没有扫描到网络，可手动添加</div>';
    return;
  }
  list.sort((a, b) => Number(b.rssi) - Number(a.rssi));
  list.forEach((network) => {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'wifi-item';
    button.dataset.ssid = network.ssid;
    button.dataset.secure = network.secure ? 'true' : 'false';
    const bars = signalBars(network.rssi);
    const current = status && status.ssid === network.ssid;
    if (current) button.classList.add('is-current');
    button.innerHTML =
      '<span class="bars s' + bars + '"><span></span><span></span><span></span><span></span></span>' +
      '<span class="ssid"></span>' +
      (current ? '<span class="tag">已连接</span>' : '') +
      (network.secure ? '<svg class="icon sm lock" aria-hidden="true"><use href="#i-lock"/></svg>' : '<span class="tag">开放</span>');
    button.querySelector('.ssid').textContent = network.ssid;
    button.addEventListener('click', () => openWifiSheet(network.ssid, Boolean(network.secure)));
    container.appendChild(button);
  });
}

async function scanNetworks() {
  networksLoaded = true;
  const button = $('rescan');
  button.textContent = '扫描中…';
  $('wifiList').innerHTML = '<div class="empty">正在扫描…</div>';
  try {
    const data = await api('/api/wifi/scan');
    renderNetworks((data && data.networks) || []);
  } catch (e) {
    $('wifiList').innerHTML = '<div class="empty">扫描失败，请重试</div>';
  } finally {
    button.textContent = '重新扫描';
  }
}

function openWifiSheet(ssid, secure) {
  selectedSsid = ssid;
  selectedSecure = secure;
  $('sheetSsid').textContent = ssid;
  $('sheetMeta').textContent = secure ? '输入密码后连接' : '开放网络，可直接连接';
  $('sheetPassField').hidden = !secure;
  $('sheetPass').value = '';
  $('sheetPass').classList.remove('is-error');
  $('sheetError').hidden = true;
  $('connectWifi').disabled = false;
  $('connectWifi').textContent = '连接';
  $('wifiSheet').hidden = false;
  if (secure) setTimeout(() => $('sheetPass').focus(), 80);
}

function closeWifiSheet() {
  $('wifiSheet').hidden = true;
}

async function connectNetwork(ssid, password) {
  const button = $('connectWifi');
  button.disabled = true;
  button.textContent = '连接中…';
  try {
    await api('/api/wifi', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ ssid: ssid, password: password }),
    });
    closeWifiSheet();
    toast('正在连接 ' + ssid);
    for (let i = 0; i < 20; i++) {
      await sleep(1000);
      try {
        const s = await api('/api/status');
        applyStatus(s);
        if (s.wifi_status === 2 && s.ssid === ssid) {
          toast('已连接 ' + ssid);
          networksLoaded = false;
          if (activeTab === 'wifi') scanNetworks();
          return;
        }
      } catch (e) { /* 设备切换网络时页面可能短暂断开 */ }
    }
    toast('连接超时，请检查密码后重试');
  } catch (e) {
    toast(e.message || '连接失败');
  } finally {
    button.disabled = false;
    button.textContent = '连接';
  }
}

function normalizeServer(raw) {
  let value = String(raw || '').trim();
  if (!value) return { error: '请输入服务器地址' };
  if (!/^https?:\/\//i.test(value)) {
    const isLocal = /^(localhost|\d{1,3}(\.\d{1,3}){3})(:\d+)?(\/|$)/i.test(value);
    value = (isLocal ? 'http://' : 'https://') + value;
  }
  let url;
  try { url = new URL(value); } catch (e) { return { error: '地址格式不正确' }; }
  if (!/^https?:$/.test(url.protocol) || !url.hostname || /\s/.test(url.hostname)) {
    return { error: '地址格式不正确' };
  }
  return { value: url.protocol + '//' + url.host };
}

function setServerHint(message, kind) {
  const hint = $('serverHint');
  hint.textContent = message;
  hint.className = 'hint' + (kind ? ' ' + kind : '');
}

function currentFlip() {
  const active = document.querySelector('#flipSeg button.is-on');
  return active ? Number(active.dataset.flip) : 0;
}

function setFlip(value) {
  $$('#flipSeg button').forEach((button) => button.classList.toggle('is-on', Number(button.dataset.flip) === Number(value)));
}

$$('.tab').forEach((button) => button.addEventListener('click', () => showTab(button.dataset.tab)));
$$('[data-go]').forEach((button) => button.addEventListener('click', () => showTab(button.dataset.go)));

$('serverInput').addEventListener('blur', () => {
  const result = normalizeServer($('serverInput').value);
  if (result.error) {
    $('serverInput').classList.add('is-error');
    setServerHint(result.error, 'error');
    return;
  }
  $('serverInput').value = result.value;
  settingsDirty = true;
  $('serverInput').classList.remove('is-error');
  setServerHint('已整理为根地址', 'ok');
});
$('serverInput').addEventListener('input', () => {
  settingsDirty = true;
  $('serverInput').classList.remove('is-error');
  setServerHint('只填域名也可以，保存时会整理成根地址');
});

$$('.chip[data-sec]').forEach((chip) => {
  chip.addEventListener('click', () => {
    settingsDirty = true;
    $$('.chip[data-sec]').forEach((item) => item.classList.toggle('is-on', item === chip));
    $('customSec').value = chip.dataset.sec;
  });
});
$('customSec').addEventListener('input', () => {
  settingsDirty = true;
  const value = Number($('customSec').value);
  $$('.chip[data-sec]').forEach((item) => item.classList.toggle('is-on', Number(item.dataset.sec) === value));
});

$('flipSeg').addEventListener('click', (event) => {
  const button = event.target.closest('button[data-flip]');
  if (button) {
    settingsDirty = true;
    setFlip(button.dataset.flip);
  }
});

$('settingsForm').addEventListener('submit', async (event) => {
  event.preventDefault();
  const result = normalizeServer($('serverInput').value);
  if (result.error) {
    $('serverInput').classList.add('is-error');
    setServerHint(result.error, 'error');
    $('serverInput').focus();
    return;
  }
  const seconds = Math.min(600, Math.max(10, Number($('customSec').value) || 60));
  $('customSec').value = seconds;
  $('serverInput').value = result.value;
  $('serverInput').classList.remove('is-error');
  setServerHint('已整理为根地址', 'ok');
  const button = $('saveSettings');
  button.disabled = true;
  button.textContent = '保存中…';
  try {
    const reply = await api('/api/server', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        api_base_url: result.value,
        display_flip: currentFlip(),
        next_interval_sec: seconds,
      }),
    });
    settingsDirty = false;
    if (status) {
      status.api_base_url = result.value;
      status.display_flip = currentFlip();
      status.next_interval_ms = seconds * 1000;
      fillSettings(status, true);
    }
    $('savedText').hidden = false;
    toast(reply && reply.restart ? '保存成功，设备正在重启…' : '设置已保存');
    setTimeout(() => { $('savedText').hidden = true; }, 2200);
    if (reply && reply.restart) setTimeout(refresh, 2500);
  } catch (e) {
    toast(e.message || '保存失败');
  } finally {
    button.disabled = false;
    button.textContent = '保存设置';
  }
});

$('manualToggle').addEventListener('click', () => {
  const form = $('manualForm');
  form.hidden = !form.hidden;
  $('manualToggle').setAttribute('aria-expanded', String(!form.hidden));
  $('manualPlus').textContent = form.hidden ? '+' : '−';
  if (!form.hidden) $('manualSsid').focus();
});

$('manualConnect').addEventListener('click', () => {
  const ssid = $('manualSsid').value.trim();
  if (!ssid) {
    $('manualSsid').classList.add('is-error');
    $('manualSsid').focus();
    return;
  }
  connectNetwork(ssid, $('manualPass').value);
});

$('rescan').addEventListener('click', () => { networksLoaded = false; scanNetworks(); });
$('closeWifiSheet').addEventListener('click', closeWifiSheet);
$('cancelWifi').addEventListener('click', closeWifiSheet);
$('wifiSheet').addEventListener('click', (event) => {
  if (event.target === $('wifiSheet')) closeWifiSheet();
});
$('connectWifi').addEventListener('click', () => {
  if (selectedSecure && !$('sheetPass').value.trim()) {
    $('sheetError').hidden = false;
    $('sheetPass').classList.add('is-error');
    $('sheetPass').focus();
    return;
  }
  connectNetwork(selectedSsid, $('sheetPass').value);
});

$('refreshCode').addEventListener('click', async () => {
  try {
    await api('/api/pairing/refresh', { method: 'POST', body: '{}' });
    toast('正在刷新配对码');
    setTimeout(refresh, 900);
  } catch (e) {
    toast(e.message || '刷新失败');
  }
});

async function copyText(text) {
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      return true;
    }
  } catch (e) { /* 回退 */ }
  try {
    const area = document.createElement('textarea');
    area.value = text;
    area.style.position = 'fixed';
    area.style.opacity = '0';
    document.body.appendChild(area);
    area.select();
    const ok = document.execCommand('copy');
    area.remove();
    return ok;
  } catch (e) {
    return false;
  }
}

$('copyBind').addEventListener('click', async () => {
  const link = $('openBind').href;
  const code = pairing && pairing.pairing_code ? pairing.pairing_code : '';
  const text = link && link !== '#' ? link : code;
  if (!text) {
    toast('还没有配对码');
    return;
  }
  const ok = await copyText(text);
  toast(ok ? '已复制' : '复制失败，请长按选择');
});

$('openBind').addEventListener('click', (event) => {
  if (!pairing || pairing.state !== 'pairing') {
    event.preventDefault();
    toast('设备还没有配对码');
  }
});

$('focusEnroll').addEventListener('click', async () => {
  const button = $('focusEnroll');
  button.disabled = true;
  try {
    const reply = await api('/api/pomodoro/enroll', { method: 'POST', body: '{}' });
    if (reply && reply.ok === false) throw new Error(reply.error || '打开配对失败');
    toast('已打开配对窗口，请在 iPhone 蓝牙设置中选择设备');
    setTimeout(refresh, 400);
  } catch (e) {
    toast(e.message || '打开配对失败');
    button.disabled = false;
  }
});

$('focusClear').addEventListener('click', async () => {
  if (!window.confirm('清除手机配对？需要重新配对才能继续探测。')) return;
  try {
    const reply = await api('/api/pomodoro/clear', { method: 'POST', body: '{}' });
    if (reply && reply.ok === false) throw new Error(reply.error || '清除失败');
    toast('已清除手机配对');
    setTimeout(refresh, 400);
  } catch (e) {
    toast(e.message || '清除失败');
  }
});

$('resetBtn').addEventListener('click', () => { $('resetSheet').hidden = false; });
$('closeReset').addEventListener('click', () => { $('resetSheet').hidden = true; });
$('cancelReset').addEventListener('click', () => { $('resetSheet').hidden = true; });
$('resetSheet').addEventListener('click', (event) => {
  if (event.target === $('resetSheet')) $('resetSheet').hidden = true;
});
$('confirmReset').addEventListener('click', async () => {
  $('resetSheet').hidden = true;
  toast('正在恢复出厂设置…');
  try {
    await fetch('/api/reset', { method: 'POST' });
  } catch (e) { /* 设备可能已经开始重启 */ }
  setTimeout(() => { location.href = '/'; }, 2600);
});

function initialTab() {
  const path = location.pathname.replace(/\/+$/, '') || '/';
  if (path === '/wifi') return 'wifi';
  if (path === '/pair') return 'pair';
  if (path === '/settings' || path === '/server' || path === '/reset') return 'settings';
  return 'status';
}

async function boot() {
  const tab = initialTab();
  showTab(tab, false);
  await refresh();
  if (location.pathname.replace(/\/+$/, '') === '/reset') {
    $('resetSheet').hidden = false;
  }
  setInterval(refresh, 2000);
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) refresh();
  });
}

boot();
