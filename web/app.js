let authToken = localStorage.getItem('wiihome_token') || '';
let currentLang = localStorage.getItem('wiihome_lang') || 'hu';
let dict = {};
let homeNameCache = 'Wii-Home';
let dashboardView = 'rooms';
let selectedDeviceId = null;
let editingDeviceId = null;
let editingAutoId = null;
let editingAreaName = null;
let jsonModalAutoId = null;
let cachedDevices = [];
let cachedEntities = [];
let cachedAreas = [];
let cachedAutomations = [];
let cachedSysinfo = { ram_avail_kb: 65536, ram_total_kb: 90112, ram_reserve_kb: 4505, ram_usable_kb: 61031, ram_avail_pct: 70, core_mb: 4 };
let entityNameMap = {};
let lastDatalistSig = '';
let lastAreaSig = '';
let serverTime = '--:--:--';
let serverHhmm = '08:00';
let pollTimer = null;
let pollMs = 2000;
let uiHoldUntil = 0;

// Böngésző-oldali scannelési puffer (csak OK/Mentéskor megy a szerverre!)
const scanState = {
  ha:   { scanned: [], selected: new Map() },
  peer: { scanned: [], selected: new Map() }
};
let cachedExportSelected = new Set();

// =========================================================
// ZERO-RAM I18N MOTOR (szótárfájl lemezről: /lang/{hu|en}.json)
// =========================================================
function t(key, vars = null) {
  let s = (dict && Object.prototype.hasOwnProperty.call(dict, key)) ? dict[key] : key;
  if (vars) {
    for (const [k, v] of Object.entries(vars)) {
      s = s.split('{' + k + '}').join(String(v ?? ''));
    }
  }
  return s;
}

function translateServerText(txt) {
  if (!txt || currentLang === 'hu') return txt;
  const exact = {
    'Még nem futott': t('auto.never_ran'),
    'Még nem volt': 'Never',
    'Aktív': 'Active',
    'Kikapcsolva': 'Disabled',
    'Hibás működés': 'Error',
    'Indítási hiba': 'Startup error',
    'Nincs megadva': t('common.unassigned'),
    'Rendszer': t('common.system'),
    'Várakozik (6 óránként automatikus)': 'Waiting (auto every 6h)',
    'Ellenőrzésre vár...': t('upd.status_waiting')
  };
  if (exact[txt]) return exact[txt];
  let out = String(txt);
  out = out.replace(/^Fut \(port (\d+), (\d+) kliens\)$/, 'Running (port $1, $2 clients)');
  out = out.replace(/^Naprakész \(([^)]+)\)$/, 'Up to date ($1)');
  out = out.replace(/^Új Core elérhető: (.+)$/, 'New Core available: $1');
  out = out.replace(/^Új WebUI elérhető: (.+)$/, 'New WebUI available: $1');
  out = out.replace(/^Rendben \((\d+) plugin a repóban\)$/, 'OK ($1 plugins in repo)');
  out = out.replace(/^A repó még nem elérhető \(HTTP (\d+)\)$/, 'Repository not reachable yet (HTTP $1)');
  out = out.replace(/^A plugin repó még nem elérhető \(HTTP (\d+)\)$/, 'Plugin repo not reachable yet (HTTP $1)');
  out = out.replace(/^Nem érhető el a repó \(hálózati hiba\)$/, 'Repository unreachable (network error)');
  out = out.replace(/^Nem érhető el a plugin repó \(hálózati hiba\)$/, 'Plugin repo unreachable (network error)');
  out = out.replace(/^Időtúllépés \(a repó nem válaszolt 10 mp alatt\)$/, 'Timeout (repository did not respond in 10s)');
  out = out.replace(/^Időtúllépés \(a repó nem válaszolt 10 mp alatt\)$/, 'Timeout (repo did not respond in 10s)');
  out = out.replace(/\((\d+)\. lépcső\)$/, '(step $1)');
  out = out.replace(/\(teszt: (\d+)\. lépcső\)$/, '(test: step $1)');
  return out;
}

function applyStaticI18n() {
  document.documentElement.lang = currentLang;
  document.querySelectorAll('[data-i18n]').forEach(el => {
    el.textContent = t(el.dataset.i18n);
  });
  document.querySelectorAll('[data-i18n-placeholder]').forEach(el => {
    el.placeholder = t(el.dataset.i18nPlaceholder);
  });
  document.querySelectorAll('[data-i18n-title]').forEach(el => {
    el.title = t(el.dataset.i18nTitle);
  });
  document.querySelectorAll('.lang-btn').forEach(btn => {
    btn.classList.toggle('active', btn.dataset.lang === currentLang);
  });
  const lt = document.getElementById('login-title');
  if (lt) lt.textContent = t('login.title', { name: homeNameCache });
  const dh = document.getElementById('dash-hint');
  if (dh) dh.textContent = dashboardView === 'rooms' ? t('dash.hint_rooms') : t('dash.hint_all');
}

async function loadLanguage(lang, saveToServer = false) {
  const clean = (lang === 'en') ? 'en' : 'hu';
  try {
    const res = await fetch(`/lang/${clean}.json`, { cache: 'no-cache' });
    if (res.ok) {
      dict = await res.json();
      currentLang = clean;
      localStorage.setItem('wiihome_lang', clean);
    }
  } catch (_) {}

  applyStaticI18n();

  if (saveToServer) {
    try {
      await apiFetch('/api/settings/language', {
        method: 'POST',
        body: new URLSearchParams({ language: currentLang })
      });
      const msg = document.getElementById('msg-lang');
      if (msg) {
        msg.textContent = t('set.lang_saved', { lang: currentLang === 'en' ? 'English' : 'Magyar' });
        setTimeout(() => { msg.textContent = ''; }, 2500);
      }
    } catch (_) {}
  }

  // Dinamikus nezetek azonnali ujrarajzolasa az uj nyelven
  lastDatalistSig = '';
  lastAreaSig = '';
  if (!editingAutoId) resetBranchesBuilder();
  renderAreasList();
  renderDashboard();
  renderDeviceDetail();
  renderSavedTags('ha');
  renderSavedTags('peer');
  if (scanState.ha.scanned.length) { populateDomainFilter('ha'); renderScanList('ha'); }
  if (scanState.peer.scanned.length) { populateDomainFilter('peer'); renderScanList('peer'); }
  updateDummyHint();
  updateHaYamlSnippet();
  if (cachedEntities.length || cachedDevices.length) {
    await Promise.all([loadHW(), loadDashboard(), loadDevices(), loadAutomations(), loadPlugins(), loadPluginRepo(), loadUpdatesStatus(), loadBackups()]);
  }
}

async function switchLanguage(lang) {
  if (lang === currentLang && Object.keys(dict).length > 0) return;
  await loadLanguage(lang, true);
}

async function apiFetch(url, opts = {}) {
  opts.headers = opts.headers || {};
  if (authToken) opts.headers['X-WiiHome-Token'] = authToken;
  const res = await fetch(url, opts);
  if (res.status === 401) {
    showLogin();
    throw new Error('unauthorized');
  }
  const data = await res.json();
  data._httpOk = res.ok;
  return data;
}

function escHtml(s) {
  return String(s ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
}
function escAttr(s) {
  return String(s ?? '').replace(/\\/g, '\\\\').replace(/'/g, "\\'").replace(/"/g, '&quot;');
}

function showLogin() { document.getElementById('login-overlay').classList.remove('hidden'); }
function hideLogin() { document.getElementById('login-overlay').classList.add('hidden'); }

document.querySelectorAll('.tab').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('.tab, .panel').forEach(el => el.classList.remove('active'));
    btn.classList.add('active');
    document.getElementById('tab-' + btn.dataset.tab).classList.add('active');
    if (btn.dataset.tab === 'automations') loadAutomations();
    if (btn.dataset.tab === 'settings') loadAreas();
  });
});

document.querySelectorAll('#tab-settings .subtab:not(.lang-btn)').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('#tab-settings .subtab:not(.lang-btn), .subpanel').forEach(el => el.classList.remove('active'));
    btn.classList.add('active');
    document.getElementById('sub-' + btn.dataset.sub).classList.add('active');
    if (btn.dataset.sub === 'backup') loadBackups();
    if (btn.dataset.sub === 'areas') loadAreas();
  });
});

document.querySelectorAll('[data-dview]').forEach(btn => {
  btn.addEventListener('click', () => {
    dashboardView = btn.dataset.dview;
    document.querySelectorAll('[data-dview]').forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    document.getElementById('dash-rooms-view').classList.toggle('hidden', dashboardView !== 'rooms');
    document.getElementById('dash-all-view').classList.toggle('hidden', dashboardView !== 'all');
    document.getElementById('dash-hint').textContent = dashboardView === 'rooms'
      ? t('dash.hint_rooms')
      : t('dash.hint_all');
    renderDashboard();
  });
});

function isToggleCtrl(id) {
  return id.startsWith('light.') || id.startsWith('switch.') ||
         id.startsWith('input_boolean.') || id.startsWith('fan.');
}
function isControl(id) {
  return isToggleCtrl(id) || id.startsWith('climate.') || id.startsWith('cover.') ||
         id.startsWith('select.') || id.startsWith('input_select.') ||
         id.startsWith('number.') || id.startsWith('input_number.');
}
function formatLabel(e) { return e.name || e.id.split('.').slice(1).join('.').replace(/_/g, ' '); }

const WEATHER_ICONS = {
  'sunny': '☀️', 'clear-night': '🌙', 'partlycloudy': '⛅', 'cloudy': '☁️',
  'rainy': '🌧️', 'pouring': '⛈️', 'lightning': '🌩️', 'lightning-rainy': '⛈️',
  'snowy': '❄️', 'snowy-rainy': '🌨️', 'hail': '🌨️', 'fog': '🌫️',
  'windy': '💨', 'windy-variant': '💨', 'exceptional': '⚠️'
};
const HVAC_ACT_BADGE = {
  heating: 'badge-heat', cooling: 'badge-cool', idle: 'badge-off',
  off: 'badge-off', drying: 'badge-cool', fan: 'badge-core'
};

function attrLabel(k) {
  const key = 'attr.' + k;
  return Object.prototype.hasOwnProperty.call(dict, key) ? dict[key] : k;
}
function weatherInfo(st) {
  const k = String(st || '').toLowerCase();
  const icon = WEATHER_ICONS[k] || '🌤️';
  const dk = 'weather.' + k;
  const label = Object.prototype.hasOwnProperty.call(dict, dk) ? dict[dk] : (st || '--');
  return [icon, label];
}
function hvacModeLabel(m) {
  const dk = 'hvac.' + String(m || '').toLowerCase();
  return Object.prototype.hasOwnProperty.call(dict, dk) ? dict[dk] : m;
}
function hvacActInfo(act) {
  const k = String(act || '').toLowerCase();
  if (!HVAC_ACT_BADGE[k]) return null;
  return [t('hvac_act.' + k), HVAC_ACT_BADGE[k]];
}

function friendlyEntity(id) {
  if (id === 'system.time') return t('auto.time_friendly');
  if (id && id.includes('@')) {
    const [base, attr] = id.split('@');
    const bName = entityNameMap[base] || base;
    return `${bName} › ${attrLabel(attr)} (${id})`;
  }
  return entityNameMap[id] ? `${entityNameMap[id]} (${id})` : id;
}

function holdUi(ms = 2500) { uiHoldUntil = Date.now() + ms; }

async function sendEntityCommand(entity_id, cmd, value = '') {
  holdUi(1500);
  try {
    await apiFetch('/api/command', {
      method: 'POST',
      body: new URLSearchParams({ entity_id, cmd, value: String(value) })
    });
    await Promise.all([loadDashboard(), loadDevices(), loadAutomations()]);
  } catch (_) {}
}

function stepClimateTemp(entity_id, delta, minT, maxT, curTarget) {
  let next = Math.round((curTarget + delta) * 10) / 10;
  if (!Number.isNaN(minT)) next = Math.max(minT, next);
  if (!Number.isNaN(maxT)) next = Math.min(maxT, next);
  sendEntityCommand(entity_id, 'set_temperature', next.toFixed(1));
}

function renderExtraAttrChips(attrs, skipSet) {
  if (!attrs) return '';
  const chips = [];
  for (const [k, v] of Object.entries(attrs)) {
    if (skipSet.has(k) || v === '' || v === undefined) continue;
    if (k.endsWith('_unit') || k === 'unit_of_measurement' || k === 'device_class' ||
        k === 'state_class' || k === 'hvac_modes' || k === 'options' || k === 'preset_modes' ||
        k === 'min_temp' || k === 'max_temp' || k === 'target_temp_step' || k === 'min' || k === 'max' || k === 'step') continue;
    chips.push(`<span class="attr-chip">${escHtml(attrLabel(k))}: <b>${escHtml(v)}</b></span>`);
    if (chips.length >= 6) break;
  }
  return chips.length ? `<div class="attr-chips">${chips.join('')}</div>` : '';
}

function nextMinuteHhmm() {
  const m = String(serverHhmm || '').match(/^(\d{1,2}):(\d{2})$/);
  let total = m ? (parseInt(m[1], 10) * 60 + parseInt(m[2], 10) + 1) % 1440 : 480;
  const hh = String(Math.floor(total / 60)).padStart(2, '0');
  const mm = String(total % 60).padStart(2, '0');
  return `${hh}:${mm}`;
}

function renderEntityCard(e, showHiddenBadge = false) {
  const label = escHtml(formatLabel(e));
  const a = e.attrs || {};
  const hiddenTag = (showHiddenBadge && e.show_in_room === false)
    ? `<span class="badge-hidden">${escHtml(t('dash.hidden_badge'))}</span>`
    : '';
  const dummyTag = e.is_dummy ? '<span class="badge-core">DUMMY</span>' : '';

  if (e.id.startsWith('weather.')) {
    const wInfo = weatherInfo(e.state);
    const tUnit = a.temperature_unit || '°C';
    const wUnit = a.wind_speed_unit || 'km/h';
    const pUnit = a.pressure_unit || 'hPa';
    const tempDisplay = (a.temperature !== undefined && a.temperature !== '') ? `${a.temperature} ${tUnit}` : '--';

    const chips = [];
    if (a.apparent_temperature) chips.push(`<span class="attr-chip">🌡️ ${escHtml(t('wchip.feels'))}: <b>${escHtml(a.apparent_temperature)} ${escHtml(tUnit)}</b></span>`);
    if (a.humidity)       chips.push(`<span class="attr-chip">💧 ${escHtml(t('wchip.hum'))}: <b>${escHtml(a.humidity)}%</b></span>`);
    if (a.wind_speed)     chips.push(`<span class="attr-chip">💨 ${escHtml(t('wchip.wind'))}: <b>${escHtml(a.wind_speed)} ${escHtml(wUnit)}</b></span>`);
    if (a.pressure)       chips.push(`<span class="attr-chip">🧭 ${escHtml(t('wchip.press'))}: <b>${escHtml(a.pressure)} ${escHtml(pUnit)}</b></span>`);
    if (a.cloud_coverage) chips.push(`<span class="attr-chip">☁️ ${escHtml(t('wchip.cloud'))}: <b>${escHtml(a.cloud_coverage)}%</b></span>`);
    if (a.uv_index)       chips.push(`<span class="attr-chip">☀️ ${escHtml(t('wchip.uv'))}: <b>${escHtml(a.uv_index)}</b></span>`);
    if (a.dew_point)      chips.push(`<span class="attr-chip">💦 ${escHtml(t('wchip.dew'))}: <b>${escHtml(a.dew_point)} ${escHtml(tUnit)}</b></span>`);

    return `
      <div class="card card-rich">
        <div class="card-head-row">
          <div class="card-title">${label}</div>
          <span class="weather-cond">${wInfo[0]} ${escHtml(wInfo[1])}</span>
        </div>
        <div class="weather-main"><div class="card-val">${escHtml(tempDisplay)}</div></div>
        ${chips.length ? `<div class="attr-chips">${chips.join('')}</div>` : ''}
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  if (e.id.startsWith('climate.')) {
    const curTemp = a.current_temperature !== undefined ? `${a.current_temperature} °C` : '--';
    const tgtNum = parseFloat(a.temperature);
    const hasTgt = !Number.isNaN(tgtNum);
    const minT = parseFloat(a.min_temp);
    const maxT = parseFloat(a.max_temp);
    const step = parseFloat(a.target_temp_step) || 0.5;
    const actInfo = hvacActInfo(a.hvac_action);
    const actBadge = actInfo ? `<span class="${actInfo[1]}">${escHtml(actInfo[0])}</span>` : '';
    const isHeating = String(a.hvac_action || '').toLowerCase() === 'heating' || String(e.state).toLowerCase() === 'heat';

    const modes = (a.hvac_modes || 'off,heat,auto').split(',').map(m => m.trim()).filter(Boolean);
    const modeBtns = modes.map(m => {
      const active = String(e.state).toLowerCase() === m.toLowerCase();
      const cls = active ? `active mode-${m}` : '';
      return `<button type="button" class="mode-btn ${cls}" onclick="sendEntityCommand('${escAttr(e.id)}','set_hvac_mode','${escAttr(m)}')">${escHtml(hvacModeLabel(m))}</button>`;
    }).join('');
    const extra = renderExtraAttrChips(a, new Set(['current_temperature', 'temperature', 'hvac_action']));

    return `
      <div class="card card-rich ${isHeating ? 'is-on' : ''}">
        <div class="card-head-row">
          <div class="card-title">${label}</div>
          ${actBadge}
        </div>
        <div class="clim-temps">
          <div class="clim-cur">${escHtml(t('dash.current_temp'))}<br><b>${escHtml(curTemp)}</b></div>
          ${hasTgt ? `
            <div class="clim-step">
              <button type="button" class="ghost sm" onclick="stepClimateTemp('${escAttr(e.id)}',-${step},${Number.isNaN(minT)?5:minT},${Number.isNaN(maxT)?35:maxT},${tgtNum})">−</button>
              <span class="clim-target">${tgtNum.toFixed(1)}°</span>
              <button type="button" class="ghost sm" onclick="stepClimateTemp('${escAttr(e.id)}',${step},${Number.isNaN(minT)?5:minT},${Number.isNaN(maxT)?35:maxT},${tgtNum})">+</button>
            </div>` : `<div class="card-val">${escHtml(hvacModeLabel(e.state))}</div>`}
        </div>
        <div class="clim-modes">${modeBtns}</div>
        ${extra}
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  if (e.id.startsWith('cover.')) {
    const pos = a.current_position !== undefined ? ` (${a.current_position}%)` : '';
    const ck = 'cover.' + String(e.state || '').toLowerCase();
    const stTxt = (Object.prototype.hasOwnProperty.call(dict, ck) ? dict[ck] : e.state) + pos;
    const isOpen = String(e.state).toLowerCase() === 'open';
    return `
      <div class="card card-rich ${isOpen ? 'is-on' : ''}">
        <div class="card-title">${label}</div>
        <div class="card-val" style="font-size:18px;">${escHtml(stTxt)}</div>
        <div class="ctrl-row">
          <button type="button" class="ghost sm" style="flex:1;" onclick="sendEntityCommand('${escAttr(e.id)}','open_cover','')">${escHtml(t('cover.btn_open'))}</button>
          <button type="button" class="ghost sm" onclick="sendEntityCommand('${escAttr(e.id)}','stop_cover','')">■</button>
          <button type="button" class="ghost sm" style="flex:1;" onclick="sendEntityCommand('${escAttr(e.id)}','close_cover','')">${escHtml(t('cover.btn_close'))}</button>
        </div>
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  if (e.id.startsWith('select.') || e.id.startsWith('input_select.')) {
    const opts = (a.options || '').split(',').map(x => x.trim()).filter(Boolean);
    const selHtml = opts.length
      ? `<select onfocus="holdUi(8000)" onchange="sendEntityCommand('${escAttr(e.id)}','select_option',this.value)">
          ${opts.map(o => `<option value="${escHtml(o)}" ${o === e.state ? 'selected' : ''}>${escHtml(o)}</option>`).join('')}
         </select>`
      : `<div class="card-val" style="font-size:18px;">${escHtml(e.state)}</div>`;
    return `
      <div class="card card-rich">
        <div class="card-title">${label}</div>
        ${selHtml}
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  if (e.id.startsWith('number.') || e.id.startsWith('input_number.')) {
    const u = a.unit_of_measurement ? ` ${a.unit_of_measurement}` : '';
    const step = a.step || '1';
    const inpId = 'num-' + e.id.replace(/[^a-zA-Z0-9_-]/g, '_');
    return `
      <div class="card card-rich">
        <div class="card-title">${label}</div>
        <div class="card-val" style="font-size:18px;">${escHtml(e.state)}${escHtml(u)}</div>
        <div class="ctrl-row">
          <input id="${inpId}" type="number" step="${escHtml(step)}" value="${escHtml(e.state)}" onfocus="holdUi(8000)" style="flex:1; padding:5px 8px;">
          <button type="button" class="sm" onclick="sendEntityCommand('${escAttr(e.id)}','set_value',document.getElementById('${inpId}').value)">${escHtml(t('common.ok'))}</button>
        </div>
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  if (isToggleCtrl(e.id)) {
    const on = String(e.state).toLowerCase() === 'on';
    let sliderHtml = '';
    if (e.id.startsWith('light.') && a.brightness !== undefined && a.brightness !== '') {
      const bVal = Math.max(0, Math.min(255, parseInt(a.brightness, 10) || 0));
      const pct = Math.round((bVal / 255) * 100);
      sliderHtml = `
        <div class="slider-row" onclick="event.stopPropagation()">
          <span class="card-sub">☀️</span>
          <input type="range" min="0" max="255" value="${bVal}"
                 onpointerdown="holdUi(8000)"
                 oninput="holdUi(5000); this.nextElementSibling.textContent=Math.round(this.value/2.55)+'%'"
                 onchange="sendEntityCommand('${escAttr(e.id)}','set_brightness',this.value)">
          <span class="slider-val">${pct}%</span>
        </div>`;
    } else if (e.id.startsWith('fan.') && a.percentage !== undefined && a.percentage !== '') {
      const pVal = Math.max(0, Math.min(100, parseInt(a.percentage, 10) || 0));
      sliderHtml = `
        <div class="slider-row" onclick="event.stopPropagation()">
          <span class="card-sub">💨</span>
          <input type="range" min="0" max="100" value="${pVal}"
                 onpointerdown="holdUi(8000)"
                 oninput="holdUi(5000); this.nextElementSibling.textContent=this.value+'%'"
                 onchange="sendEntityCommand('${escAttr(e.id)}','set_percentage',this.value)">
          <span class="slider-val">${pVal}%</span>
        </div>`;
    }
    const extra = renderExtraAttrChips(a, new Set(['brightness', 'percentage']));
    return `
      <div class="card card-rich clickable ${on ? 'is-on' : ''}" onclick="toggleEntity('${escAttr(e.id)}')">
        <div class="card-title">${label}${dummyTag}</div>
        <div class="card-val">${escHtml(on ? t('common.on') : t('common.off'))}</div>
        ${sliderHtml}
        ${extra}
        <div class="card-sub">${escHtml(e.id)}</div>
        ${hiddenTag}
      </div>`;
  }

  const extra = renderExtraAttrChips(a, new Set());
  return `
    <div class="card card-rich">
      <div class="card-title">${label}${dummyTag}</div>
      <div class="card-val">${escHtml(e.state)}</div>
      ${extra}
      <div class="card-sub">${escHtml(e.id)}</div>
      ${hiddenTag}
    </div>`;
}

async function loadHW() {
  try {
    const d = await apiFetch('/api/sysinfo');
    cachedSysinfo = d;
    if (d.time) serverTime = d.time;
    if (d.hhmm) serverHhmm = d.hhmm;
    document.getElementById('hw-bar').textContent =
      `⏰ ${serverTime} | CPU: ${d.cpu}% | RAM: ${d.ram_used}/${d.ram_total} MB | Core: ${d.core_mb} MB | Lua: ${d.lua_kb} KB`;
    const clk = document.getElementById('live-clock-val');
    if (clk) clk.textContent = serverTime;

    document.getElementById('sys-details').innerHTML = `
      <div class="card"><div class="card-sub">${escHtml(t('set.hw_clock'))}</div><div class="card-val">${escHtml(serverTime)}</div></div>
      <div class="card"><div class="card-sub">${escHtml(t('set.hw_cpu'))}</div><div class="card-val">${d.cpu}%</div></div>
      <div class="card"><div class="card-sub">${escHtml(t('set.hw_ram', { pct: d.ram_avail_pct }))}</div><div class="card-val">${d.ram_used} / ${d.ram_total} MB</div></div>
      <div class="card"><div class="card-sub">${escHtml(t('set.hw_core'))}</div><div class="card-val">${d.core_mb} MB</div></div>
      <div class="card"><div class="card-sub">${escHtml(t('set.hw_lua'))}</div><div class="card-val">${d.lua_kb} KB (${escHtml(t('set.hw_clients', { n: d.mqtt_clients }))})</div></div>
    `;
    if (!document.getElementById('ha-config-panel').classList.contains('hidden')) updateRamGuardUI('ha');
    if (!document.getElementById('wii-api-config-panel').classList.contains('hidden')) updateRamGuardUI('peer');
  } catch (_) {}
}

function renderDashboard() {
  if (Date.now() < uiHoldUntil) return;
  const entities = cachedEntities;
  if (dashboardView === 'rooms') {
    const groups = new Map();
    const visible = entities.filter(e => e.show_in_room !== false);
    for (const a of cachedAreas) groups.set(a.name, []);
    for (const e of visible) {
      const r = e.area || 'Nincs megadva';
      if (!groups.has(r)) groups.set(r, []);
      groups.get(r).push(e);
    }

    const orderedKeys = [...groups.keys()].filter(k => k !== 'Nincs megadva');
    if (groups.has('Nincs megadva')) orderedKeys.push('Nincs megadva');

    let html = '';
    for (const room of orderedKeys) {
      const list = groups.get(room) || [];
      if (!list.length) continue;
      list.sort((a, b) => (isControl(b.id) ? 1 : 0) - (isControl(a.id) ? 1 : 0));
      const roomDisp = translateServerText(room);
      html += `
        <div class="room-section">
          <h2 class="room-heading">${escHtml(roomDisp)} <span class="room-count">${list.length}</span></h2>
          <div class="grid">${list.map(e => renderEntityCard(e, false)).join('')}</div>
        </div>`;
    }
    document.getElementById('dash-rooms-view').innerHTML =
      html || `<div class="empty">${escHtml(t('dash.empty_rooms'))}</div>`;
  } else {
    const controls = [], sensors = [];
    for (const e of entities) {
      if (isControl(e.id)) controls.push(renderEntityCard(e, true));
      else sensors.push(renderEntityCard(e, true));
    }
    document.getElementById('controls-grid').innerHTML =
      controls.length ? controls.join('') : `<div class="empty">${escHtml(t('dash.no_controls'))}</div>`;
    document.getElementById('sensors-grid').innerHTML =
      sensors.length ? sensors.join('') : `<div class="empty">${escHtml(t('dash.no_sensors'))}</div>`;
  }
}

async function loadDashboard() {
  try {
    cachedEntities = await apiFetch('/api/states');
    const pills = [];
    entityNameMap = {};
    let sigParts = [currentLang];
    let dlHtml = `<option value="system.time">${escHtml(t('auto.clock_entity'))}</option>`;
    for (const e of cachedEntities) {
      const lbl = formatLabel(e);
      const a = e.attrs || {};
      entityNameMap[e.id] = lbl;
      sigParts.push(e.id + '=' + lbl);
      dlHtml += `<option value="${escHtml(e.id)}">${escHtml(lbl)}</option>`;

      for (const [ak] of Object.entries(a)) {
        if (ak.endsWith('_unit') || ak === 'unit_of_measurement' || ak === 'device_class' ||
            ak === 'hvac_modes' || ak === 'options' || ak === 'preset_modes' ||
            ak === 'min_temp' || ak === 'max_temp' || ak === 'target_temp_step') continue;
        const compId = `${e.id}@${ak}`;
        sigParts.push(compId);
        dlHtml += `<option value="${escHtml(compId)}">${escHtml(lbl)} › ${escHtml(attrLabel(ak))}</option>`;
      }

      if (isToggleCtrl(e.id)) {
        const on = String(e.state).toLowerCase() === 'on';
        pills.push(`<div class="live-pill ${on ? 'is-on' : ''}"><span>${escHtml(lbl)}:</span><b>${escHtml(on ? t('common.on') : t('common.off'))}</b></div>`);
      } else if (e.id.startsWith('weather.') && a.temperature !== undefined) {
        pills.push(`<div class="live-pill"><span>${escHtml(lbl)}:</span><b>${escHtml(a.temperature)}${escHtml(a.temperature_unit || '°C')} · ${escHtml(weatherInfo(e.state)[1])}</b></div>`);
      } else if (e.id.startsWith('climate.')) {
        const ct = a.current_temperature !== undefined ? `${a.current_temperature}°` : '--';
        const tt = a.temperature !== undefined ? ` → ${a.temperature}°` : '';
        pills.push(`<div class="live-pill ${e.state !== 'off' ? 'is-on' : ''}"><span>${escHtml(lbl)}:</span><b>${escHtml(ct + tt)} (${escHtml(hvacModeLabel(e.state))})</b></div>`);
      } else {
        pills.push(`<div class="live-pill"><span>${escHtml(lbl)}:</span><b>${escHtml(e.state)}</b></div>`);
      }
    }
    const sig = sigParts.join('|');
    if (sig !== lastDatalistSig) {
      lastDatalistSig = sig;
      const dl = document.getElementById('entity-datalist');
      if (dl) dl.innerHTML = dlHtml;
    }
    renderDashboard();

    const strip = document.getElementById('auto-live-strip');
    if (strip) {
      const clockPill = `<div class="live-pill"><span>${escHtml(t('auto.clock_label'))}</span><b id="live-clock-val">${escHtml(serverTime)}</b></div>`;
      strip.innerHTML = clockPill + pills.join('');
    }
  } catch (_) {}
}

// --- HELYISÉGEK ---
async function loadAreas() {
  try {
    cachedAreas = await apiFetch('/api/areas');
    const sig = currentLang + ':' + cachedAreas.map(a => a.name).join('|');
    if (sig !== lastAreaSig) {
      lastAreaSig = sig;
      const dl = document.getElementById('area-datalist');
      if (dl) {
        dl.innerHTML = cachedAreas.map(a => `<option value="${escHtml(a.name)}">`).join('')
          + `<option value="Nincs megadva">${escHtml(t('common.unassigned'))}</option>`;
      }
    }
    renderAreasList();
  } catch (_) {}
}

function renderAreasList() {
  const el = document.getElementById('areas-list');
  if (!el) return;
  if (!cachedAreas.length) {
    el.innerHTML = `<div class="empty">${escHtml(t('area.empty'))}</div>`;
    return;
  }
  el.innerHTML = cachedAreas.map(a => {
    if (editingAreaName === a.name) {
      return `
        <div class="list-item">
          <input id="edit-area-input" value="${escHtml(a.name)}" style="flex:1; max-width:320px;">
          <div class="item-btns">
            <button class="sm" onclick="saveAreaRename('${escAttr(a.name)}')">${escHtml(t('common.save'))}</button>
            <button class="ghost sm" onclick="cancelAreaRename()">${escHtml(t('common.cancel'))}</button>
          </div>
        </div>`;
    }
    return `
      <div class="list-item">
        <div>
          <strong>${escHtml(a.name)}</strong>
          <div class="card-sub">${escHtml(t('area.counts', { d: a.devices, e: a.entities }))}</div>
        </div>
        <div class="item-btns">
          <button class="ghost sm" onclick="startAreaRename('${escAttr(a.name)}')">${escHtml(t('common.rename'))}</button>
          <button class="danger sm" onclick="deleteArea('${escAttr(a.name)}')">${escHtml(t('common.delete'))}</button>
        </div>
      </div>`;
  }).join('');
}

function startAreaRename(name) { editingAreaName = name; renderAreasList(); }
function cancelAreaRename() { editingAreaName = null; renderAreasList(); }
async function saveAreaRename(oldName) {
  const newName = document.getElementById('edit-area-input').value.trim();
  if (!newName) return;
  await apiFetch('/api/areas/rename', { method: 'POST', body: new URLSearchParams({ old_name: oldName, new_name: newName }) });
  editingAreaName = null;
  await Promise.all([loadAreas(), loadDevices(), loadDashboard()]);
}
async function deleteArea(name) {
  if (!confirm(t('area.confirm_del', { name }))) return;
  await apiFetch('/api/areas/delete', { method: 'POST', body: new URLSearchParams({ name }) });
  await Promise.all([loadAreas(), loadDevices(), loadDashboard()]);
}

document.getElementById('btn-area-add').onclick = async () => {
  const inp = document.getElementById('new-area-name');
  const name = inp.value.trim();
  if (!name) return;
  const res = await apiFetch('/api/areas/add', { method: 'POST', body: new URLSearchParams({ name }) });
  inp.value = '';
  const msg = document.getElementById('msg-area');
  msg.textContent = res.ok ? t('area.added', { name }) : t('area.exists');
  setTimeout(() => msg.textContent = '', 2500);
  await loadAreas();
};

// --- DUMMY ENTITÁSOK ---
function updateDummyHint() {
  const sel = document.getElementById('dum-type');
  const st = document.getElementById('dum-state');
  if (!sel || !st) return;
  if (sel.value === 'sensor') {
    if (st.value === 'off' || st.value === 'on') st.value = '0';
    st.placeholder = t('dum.state_ph_sensor');
  } else {
    if (st.value !== 'on' && st.value !== 'off') st.value = 'off';
    st.placeholder = t('dum.state_ph_ctrl');
  }
}

function openDummyModal() {
  document.getElementById('dum-err').textContent = '';
  document.getElementById('dum-name').value = '';
  document.getElementById('dum-id').value = '';
  document.getElementById('dum-area').value = '';
  document.getElementById('dum-type').value = 'switch';
  document.getElementById('dum-state').value = 'off';
  document.getElementById('dum-show').checked = true;
  updateDummyHint();
  document.getElementById('dummy-modal').classList.remove('hidden');
}

function closeDummyModal() { document.getElementById('dummy-modal').classList.add('hidden'); }

document.getElementById('btn-dummy-create').onclick = async () => {
  const type = document.getElementById('dum-type').value;
  const name = document.getElementById('dum-name').value.trim();
  const id = document.getElementById('dum-id').value.trim();
  const area = document.getElementById('dum-area').value.trim();
  const state = document.getElementById('dum-state').value.trim();
  const show = document.getElementById('dum-show').checked ? '1' : '0';

  if (!name && !id) {
    document.getElementById('dum-err').textContent = t('dum.err_name');
    return;
  }
  const res = await apiFetch('/api/dummies/add', {
    method: 'POST',
    body: new URLSearchParams({ type, id, name, area, state, show_in_room: show })
  });
  if (!res.ok) {
    document.getElementById('dum-err').textContent = t('dum.err_create');
    return;
  }
  closeDummyModal();
  selectedDeviceId = 'dev_virtual';
  editingDeviceId = null;
  await Promise.all([loadAreas(), loadDashboard(), loadDevices()]);
};

async function setDummySensorValue(id) {
  const inp = document.getElementById('dum-val-' + id);
  if (!inp) return;
  await apiFetch('/api/dummies/set', { method: 'POST', body: new URLSearchParams({ id, state: inp.value.trim() }) });
  await Promise.all([loadDashboard(), loadDevices(), loadAutomations()]);
}

async function deleteDummyEntity(id) {
  if (!confirm(t('dev.confirm_delete_dummy', { id }))) return;
  await apiFetch('/api/dummies/delete', { method: 'POST', body: new URLSearchParams({ id }) });
  await Promise.all([loadAreas(), loadDashboard(), loadDevices()]);
}

// --- ESZKÖZÖK ---
async function loadDevices() {
  try {
    cachedDevices = await apiFetch('/api/devices');
    const listEl = document.getElementById('devices-list');
    if (!cachedDevices.length) {
      listEl.innerHTML = `<div class="empty">${escHtml(t('dev.none'))}</div>`;
      document.getElementById('device-detail').innerHTML = `<div class="empty">${escHtml(t('dev.none_show'))}</div>`;
      return;
    }
    if (!selectedDeviceId || !cachedDevices.some(d => d.id === selectedDeviceId)) {
      selectedDeviceId = cachedDevices[0].id;
    }
    listEl.innerHTML = cachedDevices.map(d => `
      <div class="device-item ${d.id === selectedDeviceId ? 'selected' : ''}" onclick="selectDevice('${escAttr(d.id)}')">
        <div class="card-title">${escHtml(d.name)}${d.is_virtual ? '<span class="badge-core">DUMMY</span>' : ''}</div>
        <div class="device-meta">
          <span>${escHtml(translateServerText(d.area))}</span>
          <span>${escHtml(t('dev.entities_count', { n: d.entities.length }))}</span>
        </div>
      </div>`).join('');

    if (editingDeviceId !== selectedDeviceId && Date.now() >= uiHoldUntil) {
      renderDeviceDetail();
    }
  } catch (_) {}
}

function selectDevice(id) { editingDeviceId = null; selectedDeviceId = id; loadDevices(); }
function startEditDevice(id) { editingDeviceId = id; renderDeviceDetail(); }
function cancelEditDevice() { editingDeviceId = null; renderDeviceDetail(); }

async function saveDeviceEdits(id) {
  const dev = cachedDevices.find(d => d.id === id);
  if (dev && !dev.is_virtual) {
    const devName = document.getElementById('edit-dev-name').value.trim();
    const devArea = document.getElementById('edit-dev-area').value.trim();
    await apiFetch('/api/devices/rename', { method: 'POST', body: new URLSearchParams({ id, name: devName, area: devArea }) });
  }
  const rows = document.querySelectorAll('.ent-edit-row');
  for (const row of rows) {
    const eid = row.dataset.eid;
    const ename = row.querySelector('.edit-ent-name').value.trim();
    const show = row.querySelector('.edit-ent-show').checked ? '1' : '0';
    const areaInp = row.querySelector('.edit-ent-area');
    const body = new URLSearchParams({ id: eid, name: ename, show_in_room: show });
    if (areaInp) body.set('area', areaInp.value.trim());
    await apiFetch('/api/entities/update', { method: 'POST', body });
  }
  editingDeviceId = null;
  await Promise.all([loadAreas(), loadDashboard(), loadDevices(), loadAutomations()]);
}

function renderDeviceDetail() {
  const dev = cachedDevices.find(d => d.id === selectedDeviceId);
  const box = document.getElementById('device-detail');
  if (!dev || !box) return;

  if (editingDeviceId === dev.id) {
    const devFields = dev.is_virtual ? '' : `
      <div class="form-row">
        <label style="flex:2;">${escHtml(t('dev.name_label'))}
          <input id="edit-dev-name" value="${escHtml(dev.name)}">
        </label>
        <label style="flex:1;">${escHtml(t('dev.area_label'))}
          <input id="edit-dev-area" list="area-datalist" value="${escHtml(dev.area)}">
        </label>
      </div>`;

    const entRows = dev.entities.map(e => `
      <div class="ent-edit-row" data-eid="${escHtml(e.id)}">
        <div class="form-row">
          <label style="flex:2;">${escHtml(e.id)}
            <input class="edit-ent-name" value="${escHtml(formatLabel(e))}">
          </label>
          ${e.is_dummy ? `
            <label style="flex:1;">${escHtml(t('dev.area_label'))}
              <input class="edit-ent-area" list="area-datalist" value="${escHtml(e.area || '')}">
            </label>` : ''}
        </div>
        <div style="display:flex; justify-content:space-between; align-items:center; flex-wrap:wrap; gap:8px;">
          <label class="checkbox-row" style="font-size:12px;">
            <input class="edit-ent-show" type="checkbox" ${e.show_in_room !== false ? 'checked' : ''}>
            ${escHtml(t('dev.show_in_room'))}
          </label>
          ${e.is_dummy ? `<button type="button" class="danger sm" onclick="deleteDummyEntity('${escAttr(e.id)}')">${escHtml(t('dev.delete_dummy'))}</button>` : ''}
        </div>
      </div>
    `).join('');

    box.innerHTML = `
      <div class="detail-header">
        <div>
          <h3>${escHtml(dev.is_virtual ? t('dev.edit_dummy_title') : t('dev.edit_title'))}</h3>
          <div class="detail-meta">${escHtml(t('dev.edit_area_hint'))}</div>
        </div>
      </div>
      <div style="display:flex; flex-direction:column; gap:12px;">
        ${devFields}
        <h2>${escHtml(t('dev.ent_settings'))}</h2>
        ${entRows || `<div class="empty">${escHtml(t('dev.no_entity'))}</div>`}
        <div class="form-actions" style="margin-top:8px;">
          <button onclick="saveDeviceEdits('${escAttr(dev.id)}')">${escHtml(t('common.save'))}</button>
          <button class="ghost" onclick="cancelEditDevice()">${escHtml(t('common.cancel'))}</button>
        </div>
      </div>
    `;
    return;
  }

  let entHtml = '';
  if (!dev.entities.length) {
    entHtml = dev.is_virtual
      ? `<div class="empty">${escHtml(t('dev.no_dummies'))}</div>`
      : `<div class="empty">${escHtml(t('dev.no_entities'))}</div>`;
  } else {
    entHtml = `<div class="grid">${dev.entities.map(e => {
      if (e.is_dummy && !isControl(e.id)) {
        const hiddenTag = e.show_in_room === false ? `<span class="badge-hidden">${escHtml(t('dash.hidden_badge'))}</span>` : '';
        return `
          <div class="card">
            <div class="card-title">${escHtml(formatLabel(e))}<span class="badge-core">DUMMY</span></div>
            <div class="card-val">${escHtml(e.state)}</div>
            <div class="card-sub">${escHtml(e.id)} | ${escHtml(translateServerText(e.area))}</div>
            ${hiddenTag}
            <div class="form-row" style="margin-top:4px;">
              <input id="dum-val-${escHtml(e.id)}" value="${escHtml(e.state)}" style="flex:1; padding:5px 8px;">
              <button class="sm" onclick="setDummySensorValue('${escAttr(e.id)}')">${escHtml(t('common.set'))}</button>
            </div>
          </div>`;
      }
      return renderEntityCard(e, true);
    }).join('')}</div>`;
  }

  box.innerHTML = `
    <div class="detail-header">
      <div>
        <h3>${escHtml(dev.name)}</h3>
        <div class="detail-meta">${escHtml(t('dev.meta_line', { model: dev.model, area: translateServerText(dev.area), id: dev.id }))}</div>
      </div>
      <div class="item-btns">
        ${dev.is_virtual ? `<button class="sm" onclick="openDummyModal()">${escHtml(t('dev.add_dummy_short'))}</button>` : ''}
        <button class="ghost sm" onclick="startEditDevice('${escAttr(dev.id)}')">${escHtml(t('common.edit'))}</button>
      </div>
    </div>
    <h2>${escHtml(t('dev.entities_hdr', { n: dev.entities.length }))}</h2>
    ${entHtml}
  `;
}

async function toggleEntity(id) {
  try {
    await apiFetch('/api/toggle/' + encodeURIComponent(id));
    await Promise.all([loadDashboard(), loadDevices(), loadMqttLog(), loadAutomations()]);
  } catch (_) {}
}

// --- AUTOMATIZMUSOK ---
function encodeBranchesArray(branches) {
  const clean = s => String(s || '').trim().replace(/[|;~]/g, ' ');
  return branches.map(b => [
    clean(b.trigger_entity), clean(b.op || '=='), clean(b.threshold),
    clean(b.cond2_logic), clean(b.cond2_entity), clean(b.cond2_op || '>='), clean(b.cond2_threshold),
    clean(b.action_type || 'set_state'), clean(b.action_target), clean(b.action_value)
  ].join('~')).join(';');
}

function updateActionValueHint(selectEl) {
  const box = selectEl.closest('.branch-box');
  const valInp = box.querySelector('.b-aval');
  if (selectEl.value === 'toggle') {
    valInp.placeholder = t('auto.act_val_ph_toggle');
    valInp.style.opacity = '0.5';
  } else if (selectEl.value === 'mqtt_publish') {
    valInp.placeholder = t('auto.act_val_ph_mqtt');
    valInp.style.opacity = '1';
  } else if (selectEl.value === 'command') {
    valInp.placeholder = t('auto.act_val_ph_cmd');
    valInp.style.opacity = '1';
  } else {
    valInp.placeholder = t('auto.act_val_ph_set');
    valInp.style.opacity = '1';
  }
}

function syncBranchTriggerUI(box, prefillTime = false) {
  const mode = box.querySelector('.b-trig-mode').value;
  const trigWrap = box.querySelector('.b-trig-wrap');
  const trigInp = box.querySelector('.b-trig');
  const opSel = box.querySelector('.b-op');
  const thrInp = box.querySelector('.b-thr');
  const thrLbl = box.querySelector('.b-thr-lbl');

  if (mode === 'time') {
    trigWrap.classList.add('hidden');
    trigInp.value = 'system.time';
    if (opSel.value === 'between') {
      thrInp.type = 'text';
      thrLbl.textContent = t('auto.val_time_range');
      thrInp.placeholder = '22:00-06:00';
      if (prefillTime && !thrInp.value.includes('-')) thrInp.value = '18:00-23:00';
    } else {
      thrInp.type = 'time';
      thrLbl.textContent = t('auto.val_time');
      thrInp.placeholder = '07:30';
      if (prefillTime && !/^\d{2}:\d{2}$/.test(thrInp.value)) thrInp.value = nextMinuteHhmm();
    }
  } else {
    trigWrap.classList.remove('hidden');
    if (trigInp.value === 'system.time') trigInp.value = '';
    thrInp.type = 'text';
    thrLbl.textContent = opSel.value === 'between' ? t('auto.val_range') : t('auto.val');
    thrInp.placeholder = opSel.value === 'between' ? '21.0-23.0' : '22.0';
  }
}

function createBranchElement(index, data = null) {
  const div = document.createElement('div');
  div.className = 'branch-box';
  const title = index === 0 ? t('auto.step1_title') : t('auto.stepn_title', { n: index + 1 });
  const delBtn = index > 0
    ? `<button type="button" class="danger sm" onclick="this.closest('.branch-box').remove(); renumberBranches();">${escHtml(t('auto.del_branch'))}</button>`
    : '';

  div.innerHTML = `
    <div class="branch-head">
      <span class="branch-title">${escHtml(title)}</span>
      ${delBtn}
    </div>
    <div class="form-row">
      <label style="flex:1; min-width:130px;">${escHtml(t('auto.trig_type'))}
        <select class="b-trig-mode" onchange="syncBranchTriggerUI(this.closest('.branch-box'), true)">
          <option value="entity">${escHtml(t('auto.trig_entity_opt'))}</option>
          <option value="time">${escHtml(t('auto.trig_time_opt'))}</option>
        </select>
      </label>
      <label class="b-trig-wrap" style="flex:2;">${escHtml(t('auto.trig_entity'))}
        <input class="b-trig" list="entity-datalist" placeholder="sensor.teszt_homerseklet">
      </label>
      <label style="flex:1; min-width:110px;">${escHtml(t('auto.cond'))}
        <select class="b-op" onchange="syncBranchTriggerUI(this.closest('.branch-box'), true)">
          <option value="==">${escHtml(t('auto.op_eq'))}</option>
          <option value="between">${escHtml(t('auto.op_between'))}</option>
          <option value=">=">&gt;=</option>
          <option value=">">&gt;</option>
          <option value="<=">&lt;=</option>
          <option value="<">&lt;</option>
          <option value="!=">!=</option>
        </select>
      </label>
      <label style="flex:1; min-width:120px;"><span class="b-thr-lbl">${escHtml(t('auto.val'))}</span>
        <input class="b-thr" placeholder="22.0">
      </label>
    </div>
    <div class="form-row">
      <label style="flex:1;">${escHtml(t('auto.cond2'))}
        <select class="b-c2logic" onchange="this.closest('.branch-box').querySelector('.c2-fields').classList.toggle('hidden', !this.value)">
          <option value="">${escHtml(t('common.none'))}</option>
          <option value="AND">${escHtml(t('auto.cond2_and'))}</option>
          <option value="OR">${escHtml(t('auto.cond2_or'))}</option>
        </select>
      </label>
      <div class="c2-fields form-row hidden" style="flex:3;">
        <label style="flex:2;">${escHtml(t('auto.cond2_ent'))}
          <input class="b-c2ent" list="entity-datalist" placeholder="${escHtml(t('auto.cond2_ent_ph'))}">
        </label>
        <label style="flex:1;">${escHtml(t('auto.cond'))}
          <select class="b-c2op">
            <option value="between">${escHtml(t('auto.op_between'))}</option>
            <option value=">=">&gt;=</option>
            <option value=">">&gt;</option>
            <option value="<=">&lt;=</option>
            <option value="<">&lt;</option>
            <option value="==">==</option>
            <option value="!=">!=</option>
          </select>
        </label>
        <label style="flex:1;">${escHtml(t('auto.val'))}
          <input class="b-c2thr" placeholder="${escHtml(t('auto.cond2_thr_ph'))}">
        </label>
      </div>
    </div>
    <div class="form-row">
      <label style="flex:1;">${escHtml(t('auto.action'))}
        <select class="b-atype" onchange="updateActionValueHint(this)">
          <option value="set_state">${escHtml(t('auto.act_set'))}</option>
          <option value="toggle">${escHtml(t('auto.act_toggle'))}</option>
          <option value="command">${escHtml(t('auto.act_cmd'))}</option>
          <option value="mqtt_publish">${escHtml(t('auto.act_mqtt'))}</option>
        </select>
      </label>
      <label style="flex:2;">${escHtml(t('auto.target'))}
        <input class="b-atarget" list="entity-datalist" placeholder="switch.teszt_rele_1">
      </label>
      <label style="flex:1;">${escHtml(t('auto.act_val'))}
        <input class="b-aval" placeholder="${escHtml(t('auto.act_val_ph_set'))}">
      </label>
    </div>
  `;

  if (data) {
    const isTime = data.trigger_entity === 'system.time';
    div.querySelector('.b-trig-mode').value = isTime ? 'time' : 'entity';
    div.querySelector('.b-trig').value = data.trigger_entity || '';
    div.querySelector('.b-op').value = data.op || (isTime ? '==' : '>=');
    syncBranchTriggerUI(div, false);
    div.querySelector('.b-thr').value = data.threshold || '';
    div.querySelector('.b-c2logic').value = data.cond2_logic || '';
    if (data.cond2_logic) {
      div.querySelector('.c2-fields').classList.remove('hidden');
      div.querySelector('.b-c2ent').value = data.cond2_entity || '';
      div.querySelector('.b-c2op').value = data.cond2_op || '>=';
      div.querySelector('.b-c2thr').value = data.cond2_threshold || '';
    }
    const atSel = div.querySelector('.b-atype');
    atSel.value = data.action_type || 'set_state';
    div.querySelector('.b-atarget').value = data.action_target || '';
    div.querySelector('.b-aval').value = data.action_value || '';
    updateActionValueHint(atSel);
  } else {
    div.querySelector('.b-op').value = '>=';
    syncBranchTriggerUI(div, false);
  }
  return div;
}

function renumberBranches() {
  document.querySelectorAll('#branches-container .branch-box').forEach((box, idx) => {
    box.querySelector('.branch-title').textContent =
      idx === 0 ? t('auto.step1_title') : t('auto.stepn_title', { n: idx + 1 });
  });
}

function resetBranchesBuilder() {
  editingAutoId = null;
  document.getElementById('auto-form-title').textContent = t('auto.form_new');
  document.getElementById('btn-auto-add').textContent = t('auto.save_rule');
  document.getElementById('btn-auto-cancel').classList.add('hidden');
  document.getElementById('auto-name').value = '';
  const cont = document.getElementById('branches-container');
  cont.innerHTML = '';
  cont.appendChild(createBranchElement(0));
}

function editAutomation(id) {
  const rule = cachedAutomations.find(a => a.id === id);
  if (!rule) return;
  editingAutoId = id;
  document.getElementById('auto-form-title').textContent = t('auto.form_edit', { name: rule.name });
  document.getElementById('btn-auto-add').textContent = t('auto.save_changes');
  document.getElementById('btn-auto-cancel').classList.remove('hidden');
  document.getElementById('auto-name').value = rule.name;
  const cont = document.getElementById('branches-container');
  cont.innerHTML = '';
  (rule.branches || []).forEach((b, idx) => cont.appendChild(createBranchElement(idx, b)));
  window.scrollTo({ top: 0, behavior: 'smooth' });
}

function openJsonModal(id = null) {
  jsonModalAutoId = id;
  document.getElementById('json-err').textContent = '';
  if (id) {
    const rule = cachedAutomations.find(a => a.id === id);
    if (!rule) return;
    document.getElementById('json-modal-title').textContent = t('json.modal_edit', { name: rule.name });
    document.getElementById('json-editor').value = JSON.stringify({ name: rule.name, enabled: rule.enabled, branches: rule.branches }, null, 2);
  } else {
    document.getElementById('json-modal-title').textContent = t('json.modal_new');
    document.getElementById('json-editor').value = JSON.stringify({
      name: currentLang === 'en' ? 'Evening Light (18:00 ON / 23:00 OFF)' : 'Esti világítás (18:00 BE / 23:00 KI)',
      enabled: true,
      branches: [
        { trigger_entity: "system.time", op: "between", threshold: "18:00-22:59", cond2_logic: "", cond2_entity: "", cond2_op: ">=", cond2_threshold: "", action_type: "set_state", action_target: "light.nappali_hangulat", action_value: "on" },
        { trigger_entity: "system.time", op: "between", threshold: "23:00-17:59", cond2_logic: "", cond2_entity: "", cond2_op: ">=", cond2_threshold: "", action_type: "set_state", action_target: "light.nappali_hangulat", action_value: "off" }
      ]
    }, null, 2);
  }
  document.getElementById('json-modal').classList.remove('hidden');
}

function closeJsonModal() { document.getElementById('json-modal').classList.add('hidden'); jsonModalAutoId = null; }

document.getElementById('btn-auto-json-new').onclick = () => openJsonModal(null);

document.getElementById('btn-auto-demos').onclick = async () => {
  const res = await apiFetch('/api/automations/load_demos', { method: 'POST' });
  const msg = document.getElementById('msg-auto');
  msg.textContent = res.added > 0 ? t('auto.demos_added', { n: res.added }) : t('auto.demos_exists');
  setTimeout(() => msg.textContent = '', 2500);
  loadAutomations();
};

document.getElementById('btn-json-save').onclick = async () => {
  const errEl = document.getElementById('json-err');
  errEl.textContent = '';
  let obj;
  try { obj = JSON.parse(document.getElementById('json-editor').value); }
  catch (e) { errEl.textContent = t('json.err_syntax', { err: e.message }); return; }
  if (!obj || !obj.name || !Array.isArray(obj.branches) || !obj.branches.length) {
    errEl.textContent = t('json.err_schema');
    return;
  }
  const body = new URLSearchParams({ name: String(obj.name), enabled: obj.enabled === false ? '0' : '1', branches: encodeBranchesArray(obj.branches) });
  let res;
  if (jsonModalAutoId) { body.set('id', jsonModalAutoId); res = await apiFetch('/api/automations/update', { method: 'POST', body }); }
  else { res = await apiFetch('/api/automations/add', { method: 'POST', body }); }
  if (!res.ok) { errEl.textContent = t('json.err_save', { err: res.error || '?' }); return; }
  closeJsonModal();
  loadAutomations();
};

document.getElementById('btn-add-branch').onclick = () => {
  const cont = document.getElementById('branches-container');
  cont.appendChild(createBranchElement(cont.children.length));
};
document.getElementById('btn-auto-cancel').onclick = resetBranchesBuilder;

async function loadAutomations() {
  try {
    cachedAutomations = await apiFetch('/api/automations');
    const el = document.getElementById('automations-list');
    if (!cachedAutomations.length) {
      el.innerHTML = `<div class="empty">${escHtml(t('auto.empty'))}</div>`;
      return;
    }
    el.innerHTML = cachedAutomations.map(a => {
      const badge = a.enabled
        ? `<span class="badge-on">${escHtml(t('auto.badge_active'))}</span>`
        : `<span class="badge-off">${escHtml(t('auto.badge_off'))}</span>`;
      const branchesHtml = (a.branches || []).map((b, idx) => {
        const kw = idx === 0 ? t('auto.kw_if') : t('auto.kw_elif');
        const isActive = a.enabled && a.active_branch === idx;
        const activeTag = isActive ? ` <span class="badge-on">${escHtml(t('auto.badge_running'))}</span>` : '';
        const op1 = b.op === 'between' ? t('auto.op_between_short') : b.op;
        const op2 = b.cond2_op === 'between' ? t('auto.op_between_short') : b.cond2_op;
        const c2 = (b.cond2_logic && b.cond2_entity)
          ? ` <b>${escHtml(b.cond2_logic)}</b> <code>${escHtml(friendlyEntity(b.cond2_entity))} ${escHtml(op2)} ${escHtml(b.cond2_threshold)}</code>`
          : '';
        let act = '';
        if (b.action_type === 'toggle') act = `toggle(${friendlyEntity(b.action_target)})`;
        else if (b.action_type === 'command') act = `${friendlyEntity(b.action_target)} › ${b.action_value}`;
        else if (b.action_type === 'mqtt_publish') act = `MQTT[${b.action_target}] = ${b.action_value}`;
        else act = `${friendlyEntity(b.action_target)} = ${b.action_value}`;
        return `<div class="branch-summary ${isActive ? 'branch-active' : ''}"><b>${escHtml(kw)}</b> <code>${escHtml(friendlyEntity(b.trigger_entity))} ${escHtml(op1)} ${escHtml(b.threshold)}</code>${c2} → <code>${escHtml(act)}</code>${activeTag}</div>`;
      }).join('');

      const testBtns = (a.branches || []).map((_, idx) =>
        `<button class="sm ${idx === 0 ? '' : 'ghost'}" onclick="runAutomation('${escAttr(a.id)}', ${idx})">${escHtml(t('auto.test_n', { n: idx + 1 }))}</button>`
      ).join('');

      return `
        <div class="list-item">
          <div style="flex:1;">
            <strong>${escHtml(a.name)}</strong>${badge}
            ${branchesHtml}
            <div class="card-sub" style="margin-top:6px;">${escHtml(t('auto.last_run', { ts: translateServerText(a.last_triggered) }))}</div>
          </div>
          <div class="item-btns">
            <button class="ghost sm" onclick="toggleAutomation('${escAttr(a.id)}')">${escHtml(a.enabled ? t('auto.turn_off') : t('auto.turn_on'))}</button>
            <button class="ghost sm" onclick="editAutomation('${escAttr(a.id)}')">${escHtml(t('common.edit'))}</button>
            <button class="ghost sm" onclick="openJsonModal('${escAttr(a.id)}')">{ } JSON</button>
            ${testBtns}
            <button class="danger sm" onclick="deleteAutomation('${escAttr(a.id)}')">${escHtml(t('common.delete'))}</button>
          </div>
        </div>`;
    }).join('');
  } catch (_) {}
}

document.getElementById('btn-auto-add').onclick = async () => {
  const name = document.getElementById('auto-name').value.trim();
  if (!name) return alert(t('auto.alert_name'));
  const branches = [];
  document.querySelectorAll('#branches-container .branch-box').forEach(box => {
    const mode = box.querySelector('.b-trig-mode').value;
    const trig = mode === 'time' ? 'system.time' : box.querySelector('.b-trig').value.trim();
    const atg  = box.querySelector('.b-atarget').value.trim();
    if (trig && atg) {
      branches.push({
        trigger_entity: trig, op: box.querySelector('.b-op').value, threshold: box.querySelector('.b-thr').value.trim(),
        cond2_logic: box.querySelector('.b-c2logic').value, cond2_entity: box.querySelector('.b-c2ent').value.trim(),
        cond2_op: box.querySelector('.b-c2op').value, cond2_threshold: box.querySelector('.b-c2thr').value.trim(),
        action_type: box.querySelector('.b-atype').value, action_target: atg, action_value: box.querySelector('.b-aval').value.trim()
      });
    }
  });
  if (!branches.length) return alert(t('auto.alert_branch'));

  const body = new URLSearchParams({ name, branches: encodeBranchesArray(branches) });
  let res;
  if (editingAutoId) { body.set('id', editingAutoId); res = await apiFetch('/api/automations/update', { method: 'POST', body }); }
  else { res = await apiFetch('/api/automations/add', { method: 'POST', body }); }
  if (!res.ok) return alert(t('auto.alert_save_err', { err: res.error || '?' }));

  resetBranchesBuilder();
  const msg = document.getElementById('msg-auto');
  msg.textContent = t('auto.saved_branches', { n: branches.length });
  setTimeout(() => msg.textContent = '', 2500);
  loadAutomations();
};

async function toggleAutomation(id) {
  await apiFetch('/api/automations/toggle', { method: 'POST', body: new URLSearchParams({ id }) });
  loadAutomations();
}
async function runAutomation(id, branchIdx = 0) {
  await apiFetch('/api/automations/run', { method: 'POST', body: new URLSearchParams({ id, branch: String(branchIdx) }) });
  await Promise.all([loadDashboard(), loadDevices(), loadAutomations(), loadMqttLog()]);
}
async function deleteAutomation(id) {
  if (!confirm(t('auto.confirm_del'))) return;
  if (editingAutoId === id) resetBranchesBuilder();
  await apiFetch('/api/automations/delete', { method: 'POST', body: new URLSearchParams({ id }) });
  loadAutomations();
}

// --- PLUGINEK + CORE & WEBUI FRISSÍTÉSKÖZPONT ---
function closePluginPanels() {
  document.querySelectorAll('.plugin-cfg-panel').forEach(p => p.classList.add('hidden'));
}

async function openPluginPanel(panelName) {
  closePluginPanels();
  if (panelName === 'mqtt_broker') {
    document.getElementById('mqtt-config-panel').classList.remove('hidden');
    loadMqttLog();
  } else if (panelName === 'ha_bridge') {
    document.getElementById('ha-config-panel').classList.remove('hidden');
    await loadHaConfig();
  } else if (panelName === 'wii_api_bridge') {
    document.getElementById('wii-api-config-panel').classList.remove('hidden');
    await loadWiiApiConfig();
  }
}

let updatePollHandle = null;
let waitingForRestart = false;

function jumpToUpdates() {
  document.querySelectorAll('.tab, .panel').forEach(el => el.classList.remove('active'));
  document.querySelector('.tab[data-tab="settings"]')?.classList.add('active');
  document.getElementById('tab-settings')?.classList.add('active');
  document.querySelectorAll('#tab-settings .subtab:not(.lang-btn), .subpanel').forEach(el => el.classList.remove('active'));
  document.querySelector('#tab-settings .subtab[data-sub="general"]')?.classList.add('active');
  document.getElementById('sub-general')?.classList.add('active');
  loadUpdatesStatus();
}

function jumpToPluginsTab() {
  document.querySelectorAll('#tab-settings .subtab:not(.lang-btn), .subpanel').forEach(el => el.classList.remove('active'));
  document.querySelector('#tab-settings .subtab[data-sub="plugins"]')?.classList.add('active');
  document.getElementById('sub-plugins')?.classList.add('active');
  loadPlugins();
  loadPluginRepo();
  loadPluginCatalog();
}

function startRestartReconnectLoop() {
  if (waitingForRestart) return;
  waitingForRestart = true;
  const msg = document.getElementById('msg-core-upd');
  if (msg) msg.textContent = t('upd.msg_restarting');
  const timer = setInterval(async () => {
    try {
      const r = await fetch('/api/auth/status', { cache: 'no-store' });
      if (r.ok) { clearInterval(timer); location.reload(); }
    } catch (_) {}
  }, 2000);
}

function setStatusBadge(el, state, checking, downloading, restarting, avail, remVer) {
  if (!el) return;
  if (restarting)               { el.className = 'badge-upd';  el.textContent = t('upd.badge_restarting'); }
  else if (downloading)         { el.className = 'badge-upd';  el.textContent = t('upd.badge_downloading'); }
  else if (checking)            { el.className = 'badge-core'; el.textContent = t('upd.badge_checking'); }
  else if (state === 'error')   { el.className = 'badge-err';  el.textContent = t('upd.badge_error'); }
  else if (state === 'updated') { el.className = 'badge-on';   el.textContent = t('upd.badge_updated'); }
  else if (avail)               { el.className = 'badge-upd';  el.textContent = t('upd.badge_new', { ver: remVer || '' }); }
  else                          { el.className = 'badge-on';   el.textContent = t('upd.badge_ok'); }
}

async function loadUpdatesStatus() {
  try {
    const data = await apiFetch('/api/updates/status');
    const c  = data.core || {};
    const w  = data.webui || {};
    const p  = data.plugins || {};
    const pr = p.repo || {};

    const tc = document.getElementById('top-core-badge');
    if (tc && c.current_version) tc.textContent = 'Core v' + c.current_version;
    const tw = document.getElementById('top-webui-badge');
    if (tw && w.current_version) tw.textContent = 'UI v' + w.current_version;

    // 1. CORE
    const verEl = document.getElementById('upd-core-ver');
    if (verEl && c.current_version) verEl.textContent = 'v' + c.current_version;
    const archEl = document.getElementById('upd-core-arch');
    if (archEl && c.arch) archEl.textContent = c.arch;

    setStatusBadge(document.getElementById('upd-core-badge'), c.state, c.checking, c.downloading, c.restarting, c.update_available, c.remote_version);
    document.getElementById('box-upd-core')?.classList.toggle('upd-card-avail', Boolean(c.update_available));

    const cInstBtn = document.getElementById('btn-core-install');
    if (cInstBtn) {
      const show = Boolean(c.update_available && c.download_url && !c.downloading && !c.restarting && !w.downloading);
      cInstBtn.classList.toggle('hidden', !show);
      if (c.remote_version) cInstBtn.textContent = t('upd.btn_core_install', { ver: c.remote_version });
    }
    const cRbBtn = document.getElementById('btn-core-rollback');
    if (cRbBtn) cRbBtn.classList.toggle('hidden', !c.has_backup || Boolean(c.downloading || c.restarting));

    const cSt = document.getElementById('upd-core-status');
    if (cSt) cSt.textContent = translateServerText(c.status || '--');
    const cNotes = document.getElementById('upd-core-notes');
    if (cNotes) {
      cNotes.textContent = c.notes ? t('upd.notes_prefix', { notes: c.notes }) : '';
      cNotes.classList.toggle('hidden', !c.notes);
    }
    const cLast = document.getElementById('upd-core-last');
    if (cLast) cLast.textContent = t('upd.last_check', { ts: translateServerText(c.last_check || '--') });

    // 2. WEBUI
    const wVerEl = document.getElementById('upd-webui-ver');
    if (wVerEl && w.current_version) wVerEl.textContent = 'v' + w.current_version;
    setStatusBadge(document.getElementById('upd-webui-badge'), w.state, w.checking, w.downloading, false, w.update_available, w.remote_version);
    document.getElementById('box-upd-webui')?.classList.toggle('upd-card-avail', Boolean(w.update_available));

    const wInstBtn = document.getElementById('btn-webui-install');
    if (wInstBtn) {
      const show = Boolean(w.update_available && w.download_url && !w.downloading && !c.downloading && !c.restarting);
      wInstBtn.classList.toggle('hidden', !show);
      if (w.remote_version) wInstBtn.textContent = t('upd.btn_webui_install', { ver: w.remote_version });
    }
    const wRbBtn = document.getElementById('btn-webui-rollback');
    if (wRbBtn) wRbBtn.classList.toggle('hidden', !w.has_backup || Boolean(w.downloading || c.downloading));

    const wSt = document.getElementById('upd-webui-status');
    if (wSt) wSt.textContent = translateServerText(w.status || '--');
    const wNotes = document.getElementById('upd-webui-notes');
    if (wNotes) {
      wNotes.textContent = w.notes ? t('upd.notes_prefix', { notes: w.notes }) : '';
      wNotes.classList.toggle('hidden', !w.notes);
    }
    const wLast = document.getElementById('upd-webui-last');
    if (wLast) wLast.textContent = t('upd.last_check', { ts: translateServerText(w.last_check || '--') });

    // 3. PLUGINS
    const pCnt = p.updates_available || 0;
    const pBadge = document.getElementById('upd-plug-badge');
    if (pBadge) {
      if (p.checking)     { pBadge.className = 'badge-core'; pBadge.textContent = t('upd.badge_checking'); }
      else if (pCnt > 0)  { pBadge.className = 'badge-upd';  pBadge.textContent = t('upd.badge_plug_cnt', { n: pCnt }); }
      else                { pBadge.className = 'badge-on';   pBadge.textContent = t('upd.badge_ok'); }
    }
    document.getElementById('box-upd-plugins')?.classList.toggle('upd-card-avail', pCnt > 0);

    const pStEl = document.getElementById('upd-plug-status');
    if (pStEl) {
      pStEl.textContent = p.checking
        ? t('upd.plug_checking')
        : (pCnt > 0 ? t('upd.plug_avail', { n: pCnt }) : translateServerText(pr.status || t('upd.plug_ok')));
    }
    const pLastEl = document.getElementById('upd-plug-last');
    if (pLastEl) pLastEl.textContent = t('upd.last_check', { ts: translateServerText(pr.last_check || '--') });
    const pJumpBtn = document.getElementById('btn-jump-plugins');
    if (pJumpBtn) {
      pJumpBtn.classList.toggle('hidden', pCnt === 0);
      pJumpBtn.textContent = t('upd.btn_open_plugins', { n: pCnt });
    }

    const repoInp = document.getElementById('cfg-core-repo');
    if (repoInp && document.activeElement !== repoInp && c.repo_url !== undefined) repoInp.value = c.repo_url;
    const cAutoCb = document.getElementById('cfg-core-auto');
    if (cAutoCb && document.activeElement !== cAutoCb && c.auto_update !== undefined) cAutoCb.checked = Boolean(c.auto_update);
    const wAutoCb = document.getElementById('cfg-webui-auto');
    if (wAutoCb && document.activeElement !== wAutoCb && w.auto_update !== undefined) wAutoCb.checked = Boolean(w.auto_update);

    const topPill = document.getElementById('topbar-upd-pill');
    if (topPill) {
      const parts = [];
      if (c.update_available) parts.push(`Core v${c.remote_version}`);
      if (w.update_available) parts.push(`UI v${w.remote_version}`);
      if (pCnt > 0) parts.push(t('upd.top_plug', { n: pCnt }));
      topPill.classList.toggle('hidden', parts.length === 0);
      if (parts.length > 0) topPill.textContent = '⬆ ' + parts.join(' + ');
    }

    if (c.restarting) startRestartReconnectLoop();
    return data;
  } catch (_) {
    return null;
  }
}

document.getElementById('btn-check-all-updates').onclick = async () => {
  const btn = document.getElementById('btn-check-all-updates');
  const msg = document.getElementById('msg-core-upd');
  const err = document.getElementById('err-core-upd');
  err.textContent = '';
  msg.textContent = t('upd.msg_checking');
  btn.disabled = true;

  try {
    await apiFetch('/api/updates/check_all', { method: 'POST' });
    let ticks = 0;
    if (updatePollHandle) clearInterval(updatePollHandle);
    updatePollHandle = setInterval(async () => {
      ticks++;
      const st = await loadUpdatesStatus();
      const stillBusy = st && ((st.core && st.core.checking) || (st.plugins && st.plugins.checking));
      if (!stillBusy || ticks >= 15) {
        clearInterval(updatePollHandle);
        updatePollHandle = null;
        btn.disabled = false;
        await Promise.all([loadPlugins(), loadPluginRepo()]);
        msg.textContent = t('upd.msg_done');
        setTimeout(() => { if (!waitingForRestart) msg.textContent = ''; }, 3000);
      }
    }, 800);
  } catch (e) {
    btn.disabled = false;
    msg.textContent = '';
    err.textContent = t('common.error_prefix', { err: e.message });
  }
};

document.getElementById('btn-save-core-upd').onclick = async () => {
  const err = document.getElementById('err-core-upd');
  const msg = document.getElementById('msg-core-upd');
  err.textContent = '';
  const body = new URLSearchParams({
    core_repo_url: document.getElementById('cfg-core-repo').value.trim(),
    core_auto_update: document.getElementById('cfg-core-auto').checked ? '1' : '0',
    webui_auto_update: document.getElementById('cfg-webui-auto').checked ? '1' : '0'
  });
  await apiFetch('/api/updates/config', { method: 'POST', body });
  await loadUpdatesStatus();
  msg.textContent = t('upd.msg_saved');
  setTimeout(() => msg.textContent = '', 2500);
};

document.getElementById('btn-core-install').onclick = async () => {
  if (!confirm(t('upd.confirm_core'))) return;
  const err = document.getElementById('err-core-upd');
  const msg = document.getElementById('msg-core-upd');
  err.textContent = '';
  msg.textContent = t('upd.msg_core_start');
  const res = await apiFetch('/api/updates/core/install', { method: 'POST' });
  if (!res.ok) { msg.textContent = ''; err.textContent = res.error || '?'; return; }
  const dlTimer = setInterval(async () => {
    const st = await loadUpdatesStatus();
    if (!st || !st.core) return;
    if (st.core.restarting) { clearInterval(dlTimer); startRestartReconnectLoop(); }
    else if (!st.core.downloading) {
      clearInterval(dlTimer);
      if (st.core.state === 'error') { msg.textContent = ''; err.textContent = st.core.status; }
    }
  }, 1000);
};

document.getElementById('btn-core-rollback').onclick = async () => {
  if (!confirm(t('upd.confirm_core_rb'))) return;
  const err = document.getElementById('err-core-upd');
  err.textContent = '';
  const res = await apiFetch('/api/updates/core/rollback', { method: 'POST' });
  if (!res.ok) { err.textContent = res.error || '?'; return; }
  startRestartReconnectLoop();
};

document.getElementById('btn-webui-install').onclick = async () => {
  if (!confirm(t('upd.confirm_webui'))) return;
  const err = document.getElementById('err-core-upd');
  const msg = document.getElementById('msg-core-upd');
  err.textContent = '';
  msg.textContent = t('upd.msg_webui_start');
  const res = await apiFetch('/api/updates/webui/install', { method: 'POST' });
  if (!res.ok) { msg.textContent = ''; err.textContent = res.error || '?'; return; }
  const dlTimer = setInterval(async () => {
    const st = await loadUpdatesStatus();
    if (!st || !st.webui) return;
    if (!st.webui.downloading) {
      clearInterval(dlTimer);
      if (st.webui.state === 'updated') {
        msg.textContent = t('upd.msg_webui_done');
        setTimeout(() => location.reload(), 1200);
      } else if (st.webui.state === 'error') {
        msg.textContent = '';
        err.textContent = st.webui.status;
      }
    }
  }, 800);
};

document.getElementById('btn-webui-rollback').onclick = async () => {
  if (!confirm(t('upd.confirm_webui_rb'))) return;
  const err = document.getElementById('err-core-upd');
  err.textContent = '';
  const res = await apiFetch('/api/updates/webui/rollback', { method: 'POST' });
  if (!res.ok) { err.textContent = res.error || '?'; return; }
  location.reload();
};

async function loadPluginRepo() {
  try {
    const data = await apiFetch('/api/plugins/repo');
    const inp = document.getElementById('cfg-plugin-repo');
    if (inp && document.activeElement !== inp) inp.value = data.repo_url || '';
    const st = document.getElementById('repo-status-line');
    if (st && data.repo) {
      st.textContent = t('plug.repo_status', {
        last: translateServerText(data.repo.last_check),
        status: translateServerText(data.repo.status)
      });
    }
  } catch (_) {}
}

async function updatePlugin(id, name, builtin, updAvail, remVer, updUrl) {
  if (builtin) {
    if (updAvail) {
      alert(t('plug.alert_builtin_new', { ver: remVer }));
    } else {
      await checkPluginUpdatesNow();
      alert(t('plug.alert_builtin_ok', { name }));
    }
    return;
  }
  if (!updUrl) {
    await checkPluginUpdatesNow();
    alert(t('plug.alert_no_url', { name }));
    return;
  }
  const promptMsg = updAvail
    ? t('plug.confirm_upd', { name, ver: remVer })
    : t('plug.confirm_reinstall', { name });
  if (!confirm(promptMsg)) return;

  const res = await apiFetch('/api/plugins/update', {
    method: 'POST',
    body: new URLSearchParams({ id, url: updUrl })
  });
  if (res.ok) {
    alert(t('plug.alert_upd_ok', { name }));
    await refreshAll();
  } else {
    alert(t('plug.alert_upd_err', { err: res.error || '?' }));
  }
}

let _plugAutoChecked = false;

function switchPluginTab(tabName) {
  ['installed', 'official', 'external'].forEach(k => {
    document.getElementById('plugtab-' + k)?.classList.toggle('hidden', k !== tabName);
  });
  document.querySelectorAll('.plug-tab-btn').forEach(btn => {
    btn.classList.toggle('active', btn.dataset.ptab === tabName);
  });
  if (tabName !== 'installed') closePluginPanels();
  loadPluginCatalog(tabName !== 'installed');
}

function renderCatalogCards(items, isOfficial) {
  if (!items || !items.length) {
    return `<div class="card-sub">${escHtml(isOfficial ? t('plug.official_empty') : t('plug.ext_empty'))}</div>`;
  }
  return items.map(it => {
    const srcBadge = isOfficial
      ? `<span class="badge-official">${escHtml(t('plug.badge_official'))}</span>`
      : `<span class="badge-ext">${escHtml(t('plug.badge_external'))}</span>`;
    const instBadge = it.installed
      ? (it.update_available
          ? `<span class="badge-upd">${escHtml(t('plug.badge_new', { ver: it.version }))}</span>`
          : `<span class="badge-on">${escHtml(t('plug.badge_installed'))}</span>`)
      : '';
    const extraMeta = [
      it.author ? `${t('plug.author')}: ${it.author}` : '',
      it.category ? it.category : '',
      !isOfficial && it.repo_url ? it.repo_url : ''
    ].filter(Boolean).join(' · ');

    let actionBtn = '';
    if (!it.installed) {
      actionBtn = `<button class="sm" onclick="installCatalogPlugin('${escAttr(it.id)}','${escAttr(it.url)}','${escAttr(it.name)}',false,'${escAttr(it.version)}',this)">${escHtml(t('common.install'))}</button>`;
    } else if (it.update_available) {
      actionBtn = `<button class="btn-update-avail sm" onclick="installCatalogPlugin('${escAttr(it.id)}','${escAttr(it.url)}','${escAttr(it.name)}',true,'${escAttr(it.version)}',this)">${escHtml(t('plug.btn_upd_avail', { ver: it.version }))}</button>`;
    } else {
      actionBtn = `<button class="ghost sm" onclick="installCatalogPlugin('${escAttr(it.id)}','${escAttr(it.url)}','${escAttr(it.name)}',true,'${escAttr(it.version)}',this)">${escHtml(t('plug.btn_reinstall'))}</button>`;
    }

    const verLine = it.installed
      ? t('plug.cat_ver_inst', { ver: it.version, inst: it.installed_version || '?' })
      : t('plug.cat_ver', { ver: it.version });

    return `
      <div class="list-item">
        <div style="flex:1; min-width:240px;">
          <strong>${escHtml(it.name)}</strong> <span class="card-sub">(${escHtml(it.id)})</span>${srcBadge}${instBadge}
          ${it.desc ? `<div class="card-sub">${escHtml(it.desc)}</div>` : ''}
          <div class="card-sub">${escHtml(verLine)}${extraMeta ? ' | ' + escHtml(extraMeta) : ''}</div>
        </div>
        <div class="item-btns">${actionBtn}</div>
      </div>`;
  }).join('');
}

function applyCatalogData(cat) {
  if (!cat) return;
  const offList = cat.official || [];
  const extList = cat.external || [];
  const offCnt = document.getElementById('ptab-off-cnt');
  const extCnt = document.getElementById('ptab-ext-cnt');
  if (offCnt) offCnt.textContent = offList.length;
  if (extCnt) extCnt.textContent = extList.length;

  const offSt = document.getElementById('official-repo-status');
  if (offSt && cat.official_status) {
    offSt.textContent = t('plug.repo_status', {
      last: translateServerText(cat.official_status.last_check),
      status: translateServerText(cat.official_status.status)
    });
  }
  const extSt = document.getElementById('external-repo-status');
  if (extSt && cat.external_status) {
    extSt.textContent = t('plug.ext_status', {
      last: translateServerText(cat.external_status.last_check),
      status: translateServerText(cat.external_status.status)
    });
  }

  const offEl = document.getElementById('official-catalog-list');
  if (offEl) offEl.innerHTML = renderCatalogCards(offList, true);
  const extEl = document.getElementById('external-catalog-list');
  if (extEl) extEl.innerHTML = renderCatalogCards(extList, false);

  const reposEl = document.getElementById('external-repos-list');
  if (reposEl) {
    const urls = cat.external_repos || [];
    reposEl.innerHTML = urls.length
      ? urls.map(u => `
          <div class="ext-repo-row">
            <span>${escHtml(u)}</span>
            <button type="button" class="danger sm" onclick="removeExternalRepo('${escAttr(u)}')">${escHtml(t('common.delete'))}</button>
          </div>`).join('')
      : `<div class="card-sub">${escHtml(t('plug.ext_no_repos'))}</div>`;
  }
}

async function loadPluginCatalog(autoFetchIfEmpty = false) {
  try {
    const cat = await apiFetch('/api/plugins/catalog');
    applyCatalogData(cat);
    if (autoFetchIfEmpty && !_plugAutoChecked &&
        (!cat.official || cat.official.length === 0) &&
        cat.official_status && cat.official_status.last_check === 'Még nem volt') {
      _plugAutoChecked = true;
      await checkPluginUpdatesNow();
    }
  } catch (_) {}
}

async function installCatalogPlugin(id, url, name, isUpdate, ver, btnEl) {
  if (isUpdate && !confirm(t('plug.confirm_upd', { name, ver }))) return;
  const origTxt = btnEl ? btnEl.textContent : '';
  if (btnEl) { btnEl.disabled = true; btnEl.textContent = t('plug.installing'); }
  try {
    const res = await apiFetch('/api/plugins/install', {
      method: 'POST',
      body: new URLSearchParams({ id, url })
    });
    if (res.ok) {
      alert(isUpdate ? t('plug.alert_upd_ok', { name }) : t('plug.alert_inst_ok', { name }));
      await refreshAll();
      await loadPluginCatalog();
    } else {
      alert(t('plug.alert_upd_err', { err: res.error || '?' }));
    }
  } catch (e) {
    alert(t('plug.alert_upd_err', { err: e.message }));
  } finally {
    if (btnEl) { btnEl.disabled = false; btnEl.textContent = origTxt; }
  }
}

async function removeExternalRepo(url) {
  if (!confirm(t('plug.ext_confirm_rm', { url }))) return;
  const res = await apiFetch('/api/plugins/external_repos/remove', {
    method: 'POST',
    body: new URLSearchParams({ url })
  });
  if (res.catalog) applyCatalogData(res.catalog);
  else await loadPluginCatalog();
  await loadPlugins();
}

async function checkPluginUpdatesNow() {
  const st = document.getElementById('repo-status-line');
  const offSt = document.getElementById('official-repo-status');
  const extSt = document.getElementById('external-repo-status');
  if (st) st.textContent = t('plug.repo_checking');
  if (offSt) offSt.textContent = t('plug.repo_checking');
  if (extSt) extSt.textContent = t('plug.repo_checking');
  try {
    const res = await apiFetch('/api/plugins/check_updates', { method: 'POST' });
    if (st && res.repo) {
      st.textContent = t('plug.repo_status', {
        last: translateServerText(res.repo.last_check),
        status: translateServerText(res.repo.status)
      });
    }
    if (res.catalog) applyCatalogData(res.catalog);
    else await loadPluginCatalog();
    await loadPlugins();
  } catch (e) {
    if (st) st.textContent = t('common.error_prefix', { err: e.message });
  }
}

document.getElementById('btn-check-updates').onclick = checkPluginUpdatesNow;
document.getElementById('btn-refresh-official').onclick = checkPluginUpdatesNow;
document.getElementById('btn-refresh-external').onclick = checkPluginUpdatesNow;
document.getElementById('btn-add-ext-repo').onclick = async () => {
  const inp = document.getElementById('ext-repo-url');
  const url = inp.value.trim();
  if (!url) return alert(t('plug.ext_url_req'));
  const res = await apiFetch('/api/plugins/external_repos/add', {
    method: 'POST',
    body: new URLSearchParams({ url })
  });
  if (!res.ok) return alert(res.error || t('plug.alert_dl_err'));
  inp.value = '';
  if (res.catalog) applyCatalogData(res.catalog);
  else await loadPluginCatalog();
  await loadPlugins();
};
document.getElementById('btn-save-repo').onclick = async () => {
  const repo_url = document.getElementById('cfg-plugin-repo').value.trim();
  const st = document.getElementById('repo-status-line');
  if (st) st.textContent = t('plug.repo_saving');
  const res = await apiFetch('/api/plugins/repo/save', {
    method: 'POST',
    body: new URLSearchParams({ repo_url })
  });
  if (st && res.repo) {
    st.textContent = t('plug.repo_status', {
      last: translateServerText(res.repo.last_check),
      status: translateServerText(res.repo.status)
    });
  }
  if (res.catalog) applyCatalogData(res.catalog);
  else await loadPluginCatalog();
  await loadPlugins();
};

async function loadPlugins() {
  try {
    const list = await apiFetch('/api/plugins');
    document.getElementById('plugins-list').innerHTML = list.map(p => {
      const boxCls = p.has_error
        ? 'list-item plugin-box-error'
        : (!p.enabled ? 'list-item plugin-box-disabled' : 'list-item');

      const coreBadge = p.builtin
        ? `<span class="badge-core">${escHtml(t('plug.badge_builtin'))}</span>`
        : (p.source === 'official'
            ? `<span class="badge-official">${escHtml(t('plug.badge_official'))}</span>`
            : (p.source === 'external'
                ? `<span class="badge-ext">${escHtml(t('plug.badge_external'))}</span>`
                : ''));
      const stateBadge = p.has_error
        ? `<span class="badge-err">${escHtml(t('plug.badge_err'))}</span>`
        : (p.enabled
            ? `<span class="badge-on">${escHtml(t('plug.badge_on'))}</span>`
            : `<span class="badge-off">${escHtml(t('plug.badge_off'))}</span>`);
      const updBadge = p.update_available
        ? `<span class="badge-upd">${escHtml(t('plug.badge_new', { ver: p.remote_version }))}</span>`
        : '';

      const toggleCls = p.enabled ? 'btn-state-on sm' : 'btn-state-off sm';
      const toggleLabel = p.enabled ? t('plug.btn_on') : t('plug.btn_off');
      const toggleTip = p.enabled ? t('plug.tip_off') : t('plug.tip_on');
      const toggleBtn = `<button class="${toggleCls}" title="${escHtml(toggleTip)}" onclick="togglePlugin('${escAttr(p.id)}')">${escHtml(toggleLabel)}</button>`;

      const updCls = p.update_available ? 'btn-update-avail sm' : 'ghost sm';
      const updLabel = p.update_available ? t('plug.btn_upd_avail', { ver: p.remote_version }) : t('common.update');
      const updBtn = `<button class="${updCls}" onclick="updatePlugin('${escAttr(p.id)}','${escAttr(p.name)}',${p.builtin ? 'true' : 'false'},${p.update_available ? 'true' : 'false'},'${escAttr(p.remote_version || '')}','${escAttr(p.update_url || '')}')">${escHtml(updLabel)}</button>`;

      const cfgBtn = p.configurable
        ? `<button class="sm" onclick="openPluginPanel('${escAttr(p.config_panel)}')">${escHtml(t('common.configure'))}</button>`
        : '';
      const delBtn = p.removable
        ? `<button class="danger sm" onclick="deletePlugin('${escAttr(p.id)}', '${escAttr(p.name)}')">${escHtml(t('common.delete'))}</button>`
        : '';

      const descLine = p.desc ? `<div class="card-sub">${escHtml(p.desc)}</div>` : '';
      const errBox = p.has_error && p.error
        ? `<div class="plugin-error-msg">${escHtml(t('plug.err_box', { err: p.error }))}</div>`
        : '';

      return `
        <div class="${boxCls}">
          <div style="flex:1; min-width:240px;">
            <strong>${escHtml(p.name)}</strong>${coreBadge}${stateBadge}${updBadge}
            ${descLine}
            <div class="card-sub">${escHtml(t('plug.meta_line', { status: translateServerText(p.status), ver: p.version }))}</div>
            ${errBox}
          </div>
          <div class="item-btns">${toggleBtn}${cfgBtn}${updBtn}${delBtn}</div>
        </div>`;
    }).join('');
  } catch (_) {}
}

async function togglePlugin(id) {
  await apiFetch('/api/plugins/toggle', { method: 'POST', body: new URLSearchParams({ id }) });
  await refreshAll();
}

async function deletePlugin(id, name) {
  if (!confirm(t('plug.confirm_del', { name, id }))) return;
  closePluginPanels();
  await apiFetch('/api/plugins/delete?id=' + encodeURIComponent(id));
  await refreshAll();
  await loadPluginCatalog();
}

document.getElementById('btn-install').onclick = async () => {
  const id = document.getElementById('pid').value.trim();
  const url = document.getElementById('purl').value.trim();
  if (!id || !url) return alert(t('plug.alert_install_fields'));
  const r = await apiFetch(`/api/plugins/install?id=${encodeURIComponent(id)}&url=${encodeURIComponent(url)}`);
  if (!r.ok) alert(t('plug.alert_dl_err'));
  refreshAll();
};

// --- 5% RAM TARTALÉK FIGYELŐ + BÖNGÉSZŐS SCANNELŐ ---
function getRamBudget(kind) {
  const simWii = document.getElementById(kind + '-sim-wii')?.checked || false;
  const selCount = scanState[kind].selected.size;
  const kbPerEntity = 16;

  let totalKb, availKb;
  if (simWii) {
    totalKb = 88 * 1024;
    const usedSimKb = Math.round((cachedSysinfo.core_mb || 4) * 1024) + 28 * 1024;
    availKb = Math.max(0, totalKb - usedSimKb);
  } else {
    totalKb = cachedSysinfo.ram_total_kb || (88 * 1024);
    availKb = cachedSysinfo.ram_avail_kb || (60 * 1024);
  }

  const reserveKb = Math.floor(totalKb * 0.05);
  const usableKb = Math.max(0, availKb - reserveKb);
  const maxAllowed = Math.floor(usableKb / kbPerEntity);
  const estKb = selCount * kbPerEntity;
  const projectedAvailKb = Math.max(0, availKb - estKb);
  const projectedPct = totalKb > 0 ? (100.0 * projectedAvailKb / totalKb) : 0;
  const atLimit = selCount >= maxAllowed;

  return { simWii, totalKb, availKb, reserveKb, usableKb, maxAllowed, selCount, estKb, projectedAvailKb, projectedPct, atLimit };
}

function updateRamGuardUI(kind) {
  const b = getRamBudget(kind);
  const txt = document.getElementById(kind + '-ram-text');
  const bar = document.getElementById(kind + '-ram-bar');
  const warn = document.getElementById(kind + '-ram-warn');
  if (!txt || !bar) return;

  const usedPct = Math.min(100, Math.max(0, 100 - b.projectedPct));
  txt.textContent = t('ram.status', {
    sim: b.simWii ? t('ram.sim_prefix') : '',
    sel: b.selCount,
    max: b.maxAllowed,
    kb: b.estKb,
    pct: b.projectedPct.toFixed(1),
    res: (b.reserveKb / 1024).toFixed(1)
  });
  bar.style.width = `${usedPct.toFixed(1)}%`;
  bar.style.background = b.projectedPct <= 6 ? 'var(--danger)' : (b.projectedPct <= 15 ? 'var(--warn)' : 'var(--on)');
  warn.textContent = b.atLimit ? t('ram.limit_warn') : '';
}

function renderSavedTags(kind) {
  const map = scanState[kind].selected;
  const cntEl = document.getElementById(kind + '-saved-cnt');
  const box = document.getElementById(kind + '-saved-list');
  if (!cntEl || !box) return;
  cntEl.textContent = String(map.size);
  if (!map.size) {
    box.innerHTML = `<span class="empty">${escHtml(t('scan.none_selected'))}</span>`;
    return;
  }
  let html = '';
  for (const [eid, name] of map.entries()) {
    html += `<div class="saved-tag"><span><b>${escHtml(name)}</b> <span class="card-sub">(${escHtml(eid)})</span></span><button type="button" onclick="removeSelectedEntity('${kind}','${escAttr(eid)}')">✕</button></div>`;
  }
  box.innerHTML = html;
}

function removeSelectedEntity(kind, eid) {
  scanState[kind].selected.delete(eid);
  renderSavedTags(kind);
  renderScanList(kind);
}

function toggleScanEntity(kind, eid, name, checked) {
  const b = getRamBudget(kind);
  if (checked) {
    if (b.atLimit && !scanState[kind].selected.has(eid)) { renderScanList(kind); return; }
    scanState[kind].selected.set(eid, name || eid);
  } else {
    scanState[kind].selected.delete(eid);
  }
  renderSavedTags(kind);
  renderScanList(kind);
}

function getFilteredScanned(kind) {
  const q = (document.getElementById(kind + '-search')?.value || '').trim().toLowerCase();
  const dom = document.getElementById(kind + '-domain')?.value || '';
  return scanState[kind].scanned.filter(item => {
    const eid = item.entity_id || '';
    const fn = (item.attributes && item.attributes.friendly_name) ? item.attributes.friendly_name : eid;
    if (dom && !eid.startsWith(dom + '.')) return false;
    if (q && !eid.toLowerCase().includes(q) && !fn.toLowerCase().includes(q)) return false;
    return true;
  });
}

function renderScanList(kind) {
  updateRamGuardUI(kind);
  const listEl = document.getElementById(kind + '-scan-list');
  if (!listEl) return;
  const scanned = scanState[kind].scanned;
  if (!scanned.length) return;

  const filtered = getFilteredScanned(kind);
  const b = getRamBudget(kind);
  if (!filtered.length) {
    listEl.innerHTML = `<div class="empty">${escHtml(t('scan.no_match'))}</div>`;
    return;
  }

  const slice = filtered.slice(0, 300);
  let html = slice.map(item => {
    const eid = item.entity_id || '';
    const fn = (item.attributes && item.attributes.friendly_name) ? item.attributes.friendly_name : eid;
    const isChecked = scanState[kind].selected.has(eid);
    const locked = !isChecked && b.atLimit;
    const ia = item.attributes || {};
    let statePreview = String(item.state ?? '');
    if (eid.startsWith('weather.') && ia.temperature !== undefined) {
      statePreview += ` · ${ia.temperature}${ia.temperature_unit || '°C'}`;
      if (ia.humidity !== undefined) statePreview += ` · ${ia.humidity}%`;
    } else if (eid.startsWith('climate.')) {
      if (ia.current_temperature !== undefined) statePreview += ` · ${ia.current_temperature}°`;
      if (ia.temperature !== undefined) statePreview += `→${ia.temperature}°`;
    } else if (ia.unit_of_measurement) {
      statePreview += ` ${ia.unit_of_measurement}`;
    }
    return `
      <div class="scan-row ${locked ? 'locked' : ''}">
        <label>
          <input type="checkbox" ${isChecked ? 'checked' : ''} ${locked ? 'disabled' : ''}
                 onchange="toggleScanEntity('${kind}','${escAttr(eid)}','${escAttr(fn)}',this.checked)">
          <span><strong>${escHtml(fn)}</strong> <span class="card-sub">(${escHtml(eid)})</span></span>
        </label>
        <span class="scan-state">${escHtml(statePreview)}</span>
      </div>`;
  }).join('');
  if (filtered.length > 300) {
    html += `<div class="empty" style="padding:6px;">${escHtml(t('scan.more_results', { n: filtered.length - 300 }))}</div>`;
  }
  listEl.innerHTML = html;
}

function populateDomainFilter(kind) {
  const domains = new Set();
  for (const item of scanState[kind].scanned) {
    const d = (item.entity_id || '').split('.')[0];
    if (d) domains.add(d);
  }
  const sel = document.getElementById(kind + '-domain');
  if (!sel) return;
  const prev = sel.value;
  sel.innerHTML = `<option value="">${escHtml(t('scan.all_domains', { n: scanState[kind].scanned.length }))}</option>` +
    [...domains].sort().map(d => `<option value="${escHtml(d)}">${escHtml(d)}</option>`).join('');
  if (prev) sel.value = prev;
}

function selectFilteredScan(kind) {
  const filtered = getFilteredScanned(kind);
  for (const item of filtered) {
    if (getRamBudget(kind).atLimit) break;
    const eid = item.entity_id || '';
    const fn = (item.attributes && item.attributes.friendly_name) ? item.attributes.friendly_name : eid;
    if (eid && !scanState[kind].selected.has(eid)) scanState[kind].selected.set(eid, fn);
  }
  renderSavedTags(kind);
  renderScanList(kind);
}

function clearScanSelection(kind) {
  scanState[kind].selected.clear();
  renderSavedTags(kind);
  renderScanList(kind);
}

async function runRemoteScan(kind) {
  const url = document.getElementById(kind === 'ha' ? 'ha-url' : 'peer-url').value.trim();
  const token = document.getElementById(kind === 'ha' ? 'ha-token' : 'peer-token').value.trim();
  const errEl = document.getElementById('err-' + kind);
  const msgEl = document.getElementById('msg-' + kind);
  errEl.textContent = '';
  msgEl.textContent = t('scan.in_progress');
  if (!url) {
    msgEl.textContent = '';
    errEl.textContent = t('scan.need_url');
    return;
  }
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 15000);
  try {
    const res = await apiFetch('/api/proxy/scan', {
      method: 'POST',
      body: new URLSearchParams({ url, token, kind }),
      signal: ctrl.signal
    });
    if (!Array.isArray(res)) {
      msgEl.textContent = '';
      errEl.textContent = res.error || t('scan.invalid_resp');
      return;
    }
    scanState[kind].scanned = res;
    populateDomainFilter(kind);
    document.getElementById(kind + '-scan-section').classList.remove('hidden');
    renderScanList(kind);
    msgEl.textContent = t('scan.done', { n: res.length });
  } catch (e) {
    msgEl.textContent = '';
    errEl.textContent = (e.name === 'AbortError') ? t('scan.timeout') : t('scan.err', { err: e.message });
  } finally {
    clearTimeout(timer);
  }
}

// --- HA BRIDGE CONFIG ---
async function loadHaConfig() {
  const cfg = await apiFetch('/api/ha/config');
  document.getElementById('ha-url').value = cfg.url || '';
  document.getElementById('ha-token').value = '';
  document.getElementById('ha-tok-hint').textContent = cfg.has_token ? t('ha.tok_saved') : t('ha.tok_empty');
  document.getElementById('ha-poll').value = cfg.poll_sec || 10;
  document.getElementById('ha-area').value = cfg.area || 'Home Assistant';
  scanState.ha.selected.clear();
  for (const e of (cfg.entities || [])) scanState.ha.selected.set(e.id, e.name || e.id);
  renderSavedTags('ha');
  updateRamGuardUI('ha');
}

document.getElementById('btn-ha-scan').onclick = () => runRemoteScan('ha');

document.getElementById('btn-ha-save').onclick = async () => {
  const errEl = document.getElementById('err-ha');
  const msgEl = document.getElementById('msg-ha');
  errEl.textContent = '';
  const lines = [];
  for (const [eid, name] of scanState.ha.selected.entries()) {
    lines.push(`${eid}|${name.replace(/[|\r\n]/g, ' ')}`);
  }
  const res = await apiFetch('/api/ha/save', {
    method: 'POST',
    body: new URLSearchParams({
      url: document.getElementById('ha-url').value.trim(),
      token: document.getElementById('ha-token').value.trim(),
      poll_sec: document.getElementById('ha-poll').value.trim(),
      area: document.getElementById('ha-area').value.trim(),
      entities: lines.join('\n')
    })
  });
  if (!res.ok) { errEl.textContent = res.error || '?'; return; }
  document.getElementById('ha-token').value = '';
  msgEl.textContent = t('ha.saved_msg', { n: res.count });
  setTimeout(() => msgEl.textContent = '', 3000);
  await Promise.all([loadHaConfig(), refreshAll()]);
};

// --- WII-HOME API & PEER BRIDGE ---
function generateApiToken() {
  const chars = 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789';
  let tok = 'wii_';
  for (let i = 0; i < 28; i++) tok += chars[Math.floor(Math.random() * chars.length)];
  document.getElementById('wapi-token').value = tok;
  updateHaYamlSnippet();
}

function copyTextValue(elId) {
  const val = document.getElementById(elId).value;
  if (navigator.clipboard) navigator.clipboard.writeText(val);
}

function toggleExportPicker() {
  const mode = document.getElementById('wapi-export-mode').value;
  document.getElementById('wapi-export-picker').classList.toggle('hidden', mode !== 'selected');
}

function renderExportPicker() {
  const box = document.getElementById('wapi-export-picker');
  const locals = cachedEntities.filter(e => e.device_id !== 'dev_wii_peer');
  if (!locals.length) { box.innerHTML = `<div class="empty">${escHtml(t('wapi.no_locals'))}</div>`; return; }
  box.innerHTML = locals.map(e => `
    <div class="scan-row">
      <label>
        <input type="checkbox" class="exp-ent-cb" value="${escHtml(e.id)}" ${cachedExportSelected.has(e.id) ? 'checked' : ''}>
        <span><strong>${escHtml(formatLabel(e))}</strong> <span class="card-sub">(${escHtml(e.id)})</span></span>
      </label>
      <span class="scan-state">${escHtml(e.state)}</span>
    </div>`).join('');
}

function updateHaYamlSnippet() {
  const el = document.getElementById('wapi-ha-yaml');
  if (!el) return;
  const tok = document.getElementById('wapi-token').value.trim() || 'wii-api-default-key';
  const host = location.origin;
  const hdr = currentLang === 'en'
    ? '# Home Assistant configuration.yaml example for Wii-Home:'
    : '# Home Assistant configuration.yaml példa a Wii-Home eléréséhez:';
  el.textContent =
`${hdr}
rest:
  - resource: "${host}/api/ext/states/sensor.teszt_homerseklet"
    scan_interval: 15
    headers:
      Authorization: "Bearer ${tok}"
    sensor:
      - name: "Wii-Home Temperature"
        value_template: "{{ value_json.state }}"

rest_command:
  wiihome_toggle:
    url: "${host}/api/ext/services/switch/toggle"
    method: POST
    headers:
      Authorization: "Bearer ${tok}"
      Content-Type: "application/json"
    payload: '{"entity_id": "{{ entity_id }}"}'`;
}

async function loadWiiApiConfig() {
  const cfg = await apiFetch('/api/wii_api/config');
  document.getElementById('wapi-enabled').checked = cfg.api_enabled !== false;
  document.getElementById('wapi-token').value = cfg.api_token || 'wii-api-default-key';
  document.getElementById('wapi-export-mode').value = cfg.export_mode || 'all';
  cachedExportSelected = new Set(cfg.export_entities || []);
  renderExportPicker();
  toggleExportPicker();
  updateHaYamlSnippet();

  document.getElementById('peer-url').value = cfg.peer_url || '';
  document.getElementById('peer-token').value = '';
  document.getElementById('peer-tok-hint').textContent = cfg.has_peer_token ? t('ha.tok_saved') : t('ha.tok_empty');
  document.getElementById('peer-poll').value = cfg.peer_poll_sec || 10;
  document.getElementById('peer-area').value = cfg.peer_area || 'Távoli Wii-Home';
  scanState.peer.selected.clear();
  for (const e of (cfg.peer_entities || [])) scanState.peer.selected.set(e.id, e.name || e.id);
  renderSavedTags('peer');
  updateRamGuardUI('peer');
}

function fillLoopbackPeer() {
  document.getElementById('peer-url').value = 'http://127.0.0.1:8080';
  document.getElementById('peer-token').value = document.getElementById('wapi-token').value.trim();
}

async function testOwnExtApi() {
  const tok = document.getElementById('wapi-token').value.trim();
  const out = document.getElementById('wapi-test-out');
  out.classList.remove('hidden');
  try {
    const res = await fetch('/api/ext/states', { headers: { 'Authorization': 'Bearer ' + tok } });
    out.textContent = `HTTP ${res.status}\n` + await res.text();
  } catch (e) {
    out.textContent = t('common.error_prefix', { err: e.message });
  }
}

async function saveWiiApiAll() {
  const errW = document.getElementById('err-wapi');
  const errP = document.getElementById('err-peer');
  errW.textContent = ''; errP.textContent = '';

  const expList = [];
  document.querySelectorAll('.exp-ent-cb:checked').forEach(cb => expList.push(cb.value));
  const peerLines = [];
  for (const [eid, name] of scanState.peer.selected.entries()) {
    peerLines.push(`${eid}|${name.replace(/[|\r\n]/g, ' ')}`);
  }

  const res = await apiFetch('/api/wii_api/save', {
    method: 'POST',
    body: new URLSearchParams({
      api_enabled: document.getElementById('wapi-enabled').checked ? '1' : '0',
      api_token: document.getElementById('wapi-token').value.trim(),
      export_mode: document.getElementById('wapi-export-mode').value,
      export_entities: expList.join('\n'),
      peer_url: document.getElementById('peer-url').value.trim(),
      peer_token: document.getElementById('peer-token').value.trim(),
      peer_poll_sec: document.getElementById('peer-poll').value.trim(),
      peer_area: document.getElementById('peer-area').value.trim(),
      peer_entities: peerLines.join('\n')
    })
  });
  if (!res.ok) { errW.textContent = res.error || '?'; errP.textContent = res.error || '?'; return; }
  document.getElementById('peer-token').value = '';
  const msg = t('wapi.saved_msg', { n: res.peer_count });
  document.getElementById('msg-wapi').textContent = msg;
  document.getElementById('msg-peer').textContent = msg;
  setTimeout(() => {
    document.getElementById('msg-wapi').textContent = '';
    document.getElementById('msg-peer').textContent = '';
  }, 3000);
  await Promise.all([loadWiiApiConfig(), refreshAll()]);
}

document.getElementById('btn-wapi-save').onclick = saveWiiApiAll;
document.getElementById('btn-peer-save').onclick = saveWiiApiAll;
document.getElementById('btn-peer-scan').onclick = () => runRemoteScan('peer');
document.getElementById('wapi-token').addEventListener('input', updateHaYamlSnippet);

// --- MQTT LOG & SETTINGS ---
async function loadMqttLog() {
  const panel = document.getElementById('mqtt-config-panel');
  if (panel.classList.contains('hidden')) return;
  try {
    const logs = await apiFetch('/api/mqtt/log');
    const box = document.getElementById('mqtt-log');
    box.innerHTML = logs.length
      ? logs.map(l => `<div class="log-row"><span style="color:#64748b">${escHtml(l.time)}</span><span class="${l.dir === 'IN' ? 'log-in' : 'log-out'}">[${escHtml(l.dir)}]</span><span><b>${escHtml(l.topic)}</b> = ${escHtml(l.payload)}</span></div>`).join('')
      : `<span class="empty">${escHtml(t('mqtt.log_empty'))}</span>`;
  } catch (_) {}
}

document.getElementById('btn-save-mqtt').onclick = async () => {
  const body = new URLSearchParams({
    mqtt_enabled: document.getElementById('mqtt-enabled').checked ? '1' : '0',
    mqtt_port: document.getElementById('mqtt-port').value.trim(),
    mqtt_user: document.getElementById('mqtt-user').value.trim(),
    mqtt_pass: document.getElementById('mqtt-pass').value
  });
  await apiFetch('/api/settings/mqtt', { method: 'POST', body });
  document.getElementById('mqtt-pass').value = '';
  await Promise.all([loadSettings(), loadPlugins(), loadHW()]);
  const msg = document.getElementById('msg-mqtt');
  msg.textContent = t('mqtt.saved');
  setTimeout(() => msg.textContent = '', 2500);
};

document.getElementById('btn-mqtt-pub').onclick = async () => {
  const topic = document.getElementById('mqtt-pub-topic').value.trim();
  const payload = document.getElementById('mqtt-pub-payload').value;
  const retain = document.getElementById('mqtt-pub-retain').checked ? '1' : '0';
  if (!topic) return;
  await apiFetch('/api/mqtt/publish', { method: 'POST', body: new URLSearchParams({ topic, payload, retain }) });
  const msg = document.getElementById('msg-mqtt-pub');
  msg.textContent = t('common.sent');
  setTimeout(() => msg.textContent = '', 1500);
  await Promise.all([loadDashboard(), loadDevices(), loadMqttLog(), loadAutomations()]);
};

async function loadSettings() {
  try {
    const cfg = await apiFetch('/api/settings');
    homeNameCache = cfg.home_name || 'Wii-Home';
    document.getElementById('brand-name').textContent = homeNameCache;
    document.title = homeNameCache;
    document.getElementById('cfg-home-name').value = homeNameCache;
    document.getElementById('cfg-poll-ms').value = cfg.poll_ms;
    if (cfg.timezone) document.getElementById('cfg-timezone').value = cfg.timezone;
    if (cfg.language && cfg.language !== currentLang) {
      await loadLanguage(cfg.language, false);
    }
    document.getElementById('acc-user').value = cfg.username;
    document.getElementById('acc-enabled').checked = cfg.auth_enabled;
    document.getElementById('mqtt-enabled').checked = cfg.mqtt_enabled;
    document.getElementById('mqtt-port').value = cfg.mqtt_port;
    document.getElementById('mqtt-user').value = cfg.mqtt_user;
    document.getElementById('cfg-sd-path').value = cfg.backup_sd_path;
    document.getElementById('cfg-usb-path').value = cfg.backup_usb_path;
    document.getElementById('btn-logout').classList.toggle('hidden', !cfg.auth_enabled);
    if (cfg.poll_ms !== pollMs) {
      pollMs = cfg.poll_ms;
      restartPolling();
    }
  } catch (_) {}
}

// --- BIZTONSÁGI MENTÉS ---
async function loadBackups() {
  try {
    const target = document.getElementById('backup-target').value;
    const data = await apiFetch('/api/backup/list?target=' + encodeURIComponent(target));
    document.getElementById('backup-path-info').textContent = t('bak.path_info', {
      path: data.path,
      avail: data.available ? t('bak.avail_yes') : t('bak.avail_no')
    });
    const listEl = document.getElementById('backup-list');
    listEl.innerHTML = data.files.length
      ? data.files.map(f => `
          <div class="list-item">
            <div><strong>${escHtml(f.name)}</strong><div class="card-sub">${f.size_kb} KB</div></div>
            <div class="item-btns">
              <button class="ghost" onclick="restoreBackup('${escAttr(f.name)}')">${escHtml(t('bak.restore_btn'))}</button>
              <button class="danger" onclick="deleteBackup('${escAttr(f.name)}')">${escHtml(t('common.delete'))}</button>
            </div>
          </div>`).join('')
      : `<div class="empty">${escHtml(t('bak.empty'))}</div>`;
  } catch (_) {}
}

document.getElementById('backup-target').onchange = loadBackups;
document.getElementById('btn-backup-create').onclick = async () => {
  const target = document.getElementById('backup-target').value;
  const msg = document.getElementById('msg-backup');
  msg.textContent = t('bak.creating');
  const res = await apiFetch('/api/backup/create', { method: 'POST', body: new URLSearchParams({ target }) });
  if (res.ok) { msg.textContent = t('bak.created', { file: res.file }); loadBackups(); }
  else { msg.textContent = ''; alert(t('bak.err_create', { err: res.error || '?' })); }
};
async function restoreBackup(file) {
  if (!confirm(t('bak.confirm_restore', { file }))) return;
  const target = document.getElementById('backup-target').value;
  const res = await apiFetch('/api/backup/restore', { method: 'POST', body: new URLSearchParams({ target, file }) });
  if (res.ok) { alert(t('bak.restored_ok')); refreshAll(); }
  else alert(t('bak.err_restore', { err: res.error || '?' }));
}
async function deleteBackup(file) {
  if (!confirm(t('bak.confirm_del', { file }))) return;
  const target = document.getElementById('backup-target').value;
  await apiFetch('/api/backup/delete', { method: 'POST', body: new URLSearchParams({ target, file }) });
  loadBackups();
}
document.getElementById('btn-save-bpaths').onclick = async () => {
  await apiFetch('/api/settings/backup_paths', {
    method: 'POST',
    body: new URLSearchParams({
      sd_path: document.getElementById('cfg-sd-path').value.trim(),
      usb_path: document.getElementById('cfg-usb-path').value.trim()
    })
  });
  await loadSettings(); loadBackups();
  const msg = document.getElementById('msg-bpaths');
  msg.textContent = t('bak.paths_saved');
  setTimeout(() => msg.textContent = '', 2000);
};
document.getElementById('btn-save-general').onclick = async () => {
  const body = new URLSearchParams({
    home_name: document.getElementById('cfg-home-name').value.trim(),
    poll_ms: document.getElementById('cfg-poll-ms').value.trim(),
    timezone: document.getElementById('cfg-timezone').value,
    language: currentLang
  });
  await apiFetch('/api/settings/general', { method: 'POST', body });
  await Promise.all([loadSettings(), loadHW(), loadAutomations()]);
  const msg = document.getElementById('msg-general');
  msg.textContent = t('common.saved');
  setTimeout(() => msg.textContent = '', 2000);
};
document.getElementById('btn-save-account').onclick = async () => {
  const body = new URLSearchParams({
    username: document.getElementById('acc-user').value.trim(),
    password: document.getElementById('acc-pass').value,
    auth_enabled: document.getElementById('acc-enabled').checked ? '1' : '0'
  });
  const res = await apiFetch('/api/settings/account', { method: 'POST', body });
  if (res.token) { authToken = res.token; localStorage.setItem('wiihome_token', authToken); }
  document.getElementById('acc-pass').value = '';
  await loadSettings();
  const msg = document.getElementById('msg-account');
  msg.textContent = t('acc.saved');
  setTimeout(() => msg.textContent = '', 2000);
};
document.getElementById('btn-login').onclick = async () => {
  const body = new URLSearchParams({
    username: document.getElementById('login-user').value.trim(),
    password: document.getElementById('login-pass').value
  });
  const res = await fetch('/api/auth/login', { method: 'POST', body });
  if (res.ok) {
    const data = await res.json();
    authToken = data.token;
    localStorage.setItem('wiihome_token', authToken);
    document.getElementById('login-err').textContent = '';
    document.getElementById('login-pass').value = '';
    hideLogin(); refreshAll();
  } else {
    document.getElementById('login-err').textContent = t('login.err_invalid');
  }
};
document.getElementById('btn-logout').onclick = async () => {
  await apiFetch('/api/auth/logout', { method: 'POST' });
  authToken = ''; localStorage.removeItem('wiihome_token'); showLogin();
};
document.getElementById('btn-gc').onclick = async () => { await apiFetch('/api/system/gc'); loadHW(); };
document.getElementById('btn-reload').onclick = async () => { await apiFetch('/api/system/reload'); refreshAll(); };

function restartPolling() {
  if (pollTimer) clearInterval(pollTimer);
  pollTimer = setInterval(() => {
    loadHW();
    loadDashboard();
    loadDevices();
    loadAutomations();
    loadPlugins();
    loadUpdatesStatus();
    loadMqttLog();
  }, pollMs);
}

async function refreshAll() {
  await loadAreas();
  await Promise.all([loadHW(), loadDashboard(), loadDevices(), loadAutomations(), loadPlugins(), loadPluginRepo(), loadUpdatesStatus(), loadSettings(), loadBackups(), loadMqttLog()]);
}

async function boot() {
  const status = await (await fetch('/api/auth/status', {
    headers: authToken ? { 'X-WiiHome-Token': authToken } : {}
  })).json();
  homeNameCache = status.home_name || 'Wii-Home';
  const bootLang = status.language || currentLang || 'hu';
  await loadLanguage(bootLang, false);
  resetBranchesBuilder();
  document.getElementById('brand-name').textContent = homeNameCache;
  document.getElementById('login-title').textContent = t('login.title', { name: homeNameCache });
  if (status.auth_enabled && !status.authenticated) {
    showLogin();
  } else {
    hideLogin();
    await refreshAll();
    restartPolling();
  }
}

boot();
