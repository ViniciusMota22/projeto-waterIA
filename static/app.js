const $ = (id) => document.getElementById(id);
const state = { latest: null, alerts: [], settings: {}, refreshing: false };

function fmtTime(value, seconds = true) {
  if (!value) return '—';
  const date = new Date(value);
  if (Number.isNaN(date.getTime())) return '—';
  return new Intl.DateTimeFormat('pt-BR', { dateStyle: 'short', timeStyle: seconds ? 'medium' : 'short' }).format(date);
}
function fmt(value, digits = 1) { return Number(value).toLocaleString('pt-BR', { minimumFractionDigits: digits, maximumFractionDigits: digits }); }
async function api(url, options = {}) {
  const response = await fetch(url, { headers: { 'Content-Type': 'application/json', ...(options.headers || {}) }, ...options });
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(data.error || `Erro HTTP ${response.status}`);
  return data;
}

function renderStatus(data, count) {
  const latest = data.latest;
  state.latest = latest;
  const online = data.online === true;
  $('online-label').textContent = online ? 'ESP32 online' : latest ? 'Sem sinal recente' : 'Aguardando ESP32';
  $('status-text').textContent = online ? 'Monitoramento ativo' : latest ? 'Sem leitura recente' : 'Aguardando ESP32';
  $('live-dot').classList.toggle('online', online);
  $('status-dot').classList.toggle('online', online);
  $('side-dot').classList.toggle('online', online);
  document.querySelector('.live-pill').classList.toggle('online', online);
  document.querySelector('.main').classList.toggle('is-stale', !!latest && !online);
  $('last-update').textContent = latest ? fmtTime(latest.created_at) : 'Aguardando dados';
  $('sample-count').textContent = `${count} ${count === 1 ? 'leitura' : 'leituras'}`;
  if (!latest) {
    $('level-cm').textContent = '—';
    $('level-pct').textContent = '—';
    $('distance').textContent = '—';
    $('liters').textContent = '—';
    $('level-progress').style.width = '0%';
    $('tank-fill').style.height = '0%';
    $('tank-pct').textContent = '—';
    $('tank-liters').textContent = '—';
    $('tank-height').textContent = '—';
    $('capacity-label').textContent = `${fmt(state.settings.capacity_liters || 10, 1)} L`;
    return;
  }
  $('level-cm').textContent = fmt(latest.level_cm);
  $('level-pct').textContent = fmt(latest.level_pct, 0);
  $('distance').textContent = fmt(latest.distance_cm);
  $('liters').textContent = `${fmt(latest.liters, 1)} L`;
  $('level-progress').style.width = `${latest.level_pct}%`;
  $('tank-fill').style.height = `${latest.level_pct}%`;
  $('tank-pct').textContent = `${fmt(latest.level_pct, 0)}%`;
  $('tank-liters').innerHTML = `${fmt(latest.liters, 1)} <small>L</small>`;
  $('tank-height').innerHTML = `${fmt(latest.level_cm)} <small>cm</small>`;
  $('capacity-label').textContent = `${fmt(state.settings.capacity_liters || 10, 1)} L`;
}

function renderChart(rows) {
  const grid = $('chart-grid'), line = $('chart-line'), area = $('chart-area'), points = $('chart-points');
  const W = 760, H = 260, left = 44, right = 750, top = 12, bottom = 226;
  grid.innerHTML = '';
  [100, 75, 50, 25, 0].forEach((value) => {
    const y = top + (100 - value) / 100 * (bottom - top);
    const horizontal = document.createElementNS('http://www.w3.org/2000/svg', 'line');
    horizontal.setAttribute('x1', left); horizontal.setAttribute('x2', right); horizontal.setAttribute('y1', y); horizontal.setAttribute('y2', y); horizontal.setAttribute('class', 'chart-grid-line'); grid.appendChild(horizontal);
    const label = document.createElementNS('http://www.w3.org/2000/svg', 'text');
    label.setAttribute('x', 2); label.setAttribute('y', y + 3); label.setAttribute('class', 'chart-label'); label.textContent = `${value}%`; grid.appendChild(label);
  });
  const clean = rows.filter((r) => Number.isFinite(Number(r.level_pct)));
  $('chart-empty').classList.toggle('hidden', clean.length > 0);
  $('chart-period').textContent = clean.length ? `${clean.length} pontos` : 'Aguardando medições';
  if (!clean.length) { line.setAttribute('d', ''); area.setAttribute('d', ''); points.innerHTML = ''; $('axis-start').textContent = $('axis-mid').textContent = $('axis-end').textContent = '—'; return; }
  const coords = clean.map((row, index) => {
    const x = clean.length === 1 ? (left + right) / 2 : left + index / (clean.length - 1) * (right - left);
    const y = top + (100 - Math.max(0, Math.min(100, Number(row.level_pct)))) / 100 * (bottom - top);
    return { x, y, row };
  });
  const d = coords.map((p, i) => `${i ? 'L' : 'M'}${p.x.toFixed(1)},${p.y.toFixed(1)}`).join(' ');
  line.setAttribute('d', d); line.setAttribute('class', 'chart-line-path');
  area.setAttribute('d', `${d} L${coords.at(-1).x.toFixed(1)},${bottom} L${coords[0].x.toFixed(1)},${bottom} Z`);
  points.innerHTML = '';
  if (clean.length <= 36) coords.forEach((p) => {
    const circle = document.createElementNS('http://www.w3.org/2000/svg', 'circle'); circle.setAttribute('cx', p.x); circle.setAttribute('cy', p.y); circle.setAttribute('r', 3); circle.setAttribute('class', 'chart-point'); points.appendChild(circle);
  });
  $('axis-start').textContent = fmtTime(clean[0].created_at, false);
  $('axis-mid').textContent = clean.length > 2 ? fmtTime(clean[Math.floor(clean.length / 2)].created_at, false) : '';
  $('axis-end').textContent = fmtTime(clean.at(-1).created_at, false);
}

function renderAlerts(alerts, activeAlert) {
  state.alerts = alerts;
  const pending = alerts.filter((a) => !a.acknowledged).length;
  $('alert-count').textContent = pending;
  $('history-alert-count').textContent = `${alerts.length} ${alerts.length === 1 ? 'evento' : 'eventos'}`;
  const banner = $('alert-banner');
  if (activeAlert) {
    banner.classList.remove('hidden');
    $('alert-title').textContent = activeAlert.message;
    $('alert-method').textContent = activeAlert.method === 'Isolation Forest' ? 'IA · ISOLATION FOREST' : 'DETECTOR DE QUEDA RÁPIDA';
    $('alert-reason').textContent = activeAlert.reason;
    $('alert-time').textContent = fmtTime(activeAlert.created_at);
    $('alert-ack').dataset.id = activeAlert.id;
  } else banner.classList.add('hidden');
  const list = $('alert-list');
  if (!alerts.length) {
    list.innerHTML = '<div class="empty-state"><span>✓</span><p>Nenhum alerta registrado.</p><small>Eventos de queda anormal aparecerão aqui.</small></div>';
    return;
  }
  list.innerHTML = alerts.slice(0, 8).map((a) => `<div class="alert-row"><span class="alert-row-icon">!</span><div><strong>${escapeHtml(a.message)} <span style="color:#ad7771;font-weight:500">· ${escapeHtml(a.method)}</span></strong><p>${escapeHtml(a.reason)}</p></div><time>${fmtTime(a.created_at, false)}</time></div>`).join('');
}
function escapeHtml(value) { return String(value).replace(/[&<>"']/g, (char) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[char]); }

async function refresh() {
  if (state.refreshing) return;
  state.refreshing = true;
  try {
    const limit = $('chart-range').value;
    const [status, rows, alerts] = await Promise.all([api('/api/status'), api(`/api/readings?limit=${limit}`), api('/api/alerts')]);
    state.settings = status.settings || {};
    renderStatus(status, status.reading_count ?? rows.length);
    renderChart(rows);
    renderAlerts(alerts, status.alert);
  } catch (error) {
    $('online-label').textContent = 'Backend desconectado';
    $('status-text').textContent = 'Backend desconectado';
    document.querySelector('.live-pill').classList.remove('online');
    $('live-dot').classList.remove('online'); $('status-dot').classList.remove('online'); $('side-dot').classList.remove('online');
  } finally { state.refreshing = false; }
}

function openModal() {
  const form = $('settings-form');
  Object.entries(state.settings).forEach(([key, value]) => { if (form.elements[key]) form.elements[key].value = value; });
  $('settings-feedback').textContent = '';
  $('calibration-modal').classList.remove('hidden');
}
function closeModal() { $('calibration-modal').classList.add('hidden'); }
$('calibration-open').addEventListener('click', openModal);
$('calibration-close').addEventListener('click', closeModal);
$('calibration-cancel').addEventListener('click', closeModal);
$('calibration-modal').addEventListener('click', (event) => { if (event.target === $('calibration-modal')) closeModal(); });
$('settings-form').addEventListener('submit', async (event) => {
  event.preventDefault();
  const form = new FormData(event.currentTarget);
  const payload = Object.fromEntries([...form.entries()].map(([key, value]) => [key, Number(value)]));
  try {
    state.settings = await api('/api/settings', { method: 'PUT', body: JSON.stringify(payload) });
    $('settings-feedback').style.color = '#329775'; $('settings-feedback').textContent = 'Calibração salva.';
    await refresh(); setTimeout(closeModal, 450);
  } catch (error) { $('settings-feedback').style.color = '#c5534c'; $('settings-feedback').textContent = error.message; }
});
$('alert-ack').addEventListener('click', async (event) => {
  const id = event.currentTarget.dataset.id;
  if (!id) return;
  try { await api(`/api/alerts/${id}/ack`, { method: 'POST', body: '{}' }); await refresh(); } catch (error) { console.warn(error); }
});
$('chart-range').addEventListener('change', refresh);
refresh();
setInterval(refresh, 2500);
