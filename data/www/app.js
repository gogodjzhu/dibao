async function api(path, options) {
  const opts = options || {};
  const res = await fetch(path, Object.assign({ headers: { 'Content-Type': 'application/json' } }, opts));
  const text = await res.text();
  let data = null;
  try { data = text ? JSON.parse(text) : null; } catch (e) { data = null; }
  if (!res.ok) throw new Error((data && data.error) || ('HTTP ' + res.status));
  return data;
}
function el(id) { return document.getElementById(id); }
function setText(id, value) { const node = el(id); if (node) node.textContent = value == null || value === '' ? '—' : value; }
function setBadge(id, text, kind) {
  const node = el(id); if (!node) return;
  node.textContent = text; node.className = 'badge' + (kind ? ' ' + kind : '');
}
function show(id, visible) { const node = el(id); if (node) node.classList.toggle('hidden', !visible); }
function statusLine(id, message, kind) {
  const node = el(id); if (!node) return;
  node.textContent = message; node.className = 'statusbar' + (kind ? ' ' + kind : '');
}
function copyText(value) {
  if (navigator.clipboard) return navigator.clipboard.writeText(value);
  const area = document.createElement('textarea'); area.value = value; document.body.appendChild(area); area.select();
  document.execCommand('copy'); area.remove(); return Promise.resolve();
}
function wifiState(w) {
  const names = ['空闲', '连接中', '已连接', '已断开', '配网模式'];
  return names[w] || '未知';
}
