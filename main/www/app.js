// Clockbox web UI client. Talks to /api/* endpoints; cJSON on the device
// side. Firmware upload always requires HTTP Basic auth; settings access
// uses a signed login cookie when authentication is enabled.

const $ = (id) => document.getElementById(id);
const fmt2 = (n) => String(n).padStart(2, '0');

// Cookie-authenticated writes carry a non-simple header. A cross-origin
// page cannot add it without a successful CORS preflight, which Clockbox
// does not permit. Redirect expired sessions to the login page without
// invoking the browser's HTTP Basic prompt.
const nativeFetch = window.fetch.bind(window);
window.fetch = async (input, init = {}) => {
  const options = {...init};
  const method = (options.method || 'GET').toUpperCase();
  if (method !== 'GET' && method !== 'HEAD') {
    const headers = new Headers(options.headers || {});
    headers.set('X-Clockbox-Request', '1');
    options.headers = headers;
  }
  const response = await nativeFetch(input, options);
  if (response.status === 401) location.replace('/login');
  return response;
};

function rgb565ToHex(v) {
  const r = ((v >> 11) & 0x1F) << 3;
  const g = ((v >> 5)  & 0x3F) << 2;
  const b =  (v        & 0x1F) << 3;
  return '#' + [r,g,b].map(x => fmt2(x.toString(16))).join('');
}
function hexToRgb565(hex) {
  const m = /^#?([0-9a-f]{6})$/i.exec(hex);
  if (!m) return 0;
  const n = parseInt(m[1], 16);
  const r = (n >> 16) & 0xFF, g = (n >> 8) & 0xFF, b = n & 0xFF;
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

// ----- tabs -----
document.querySelectorAll('nav button').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('nav button').forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    document.querySelectorAll('section.tab').forEach(s => s.classList.add('hidden'));
    $('tab-' + btn.dataset.tab).classList.remove('hidden');
  });
});
document.querySelector('nav button').click();

function flash(id) {
  const el = $(id); el.textContent = 'saved';
  setTimeout(() => el.textContent = '', 1500);
}

// ----- status polling -----
async function pollStatus() {
  try {
    const r = await fetch('/api/status'); if (!r.ok) return;
    const s = await r.json();
    const leds = {wifi: 'led-wifi', ntp: 'led-ntp', rtc: 'led-rtc', weather: 'led-wx', ota: 'led-ota'};
    for (const k in leds) $(leds[k]).classList.toggle('on', !!s[k]);
    $('now-time').textContent = s.time || '';
    $('alarm-flag').classList.toggle('hidden', !s.alarm_active);
  } catch (e) {}
}
setInterval(pollStatus, 2000); pollStatus();

// ----- display tab -----
async function loadDisplay() {
  const s = await (await fetch('/api/settings')).json();
  $('display_mode').value = s.display_mode;
  $('brightness').value = s.brightness;
  $('brightness_v').value = s.brightness;
  $('color').value = rgb565ToHex(s.color);
  $('hide_status_leds').checked = !!s.hide_status_leds;
  populateTz(s);
  $('owm_city').value = s.owm_city;
  $('owm_state').value = s.owm_state;
  $('owm_country').value = s.owm_country || 'US';
  $('auto_tz').checked = !!s.auto_tz;
  $('auto_location').checked = !!s.auto_location;
  applyAutoLocationUi();
  applyAutoTzUi();
  loadAlarms(s.alarms);
  loadPresets(s.presets);
}
$('brightness').addEventListener('input', e => $('brightness_v').value = e.target.value);
$('save_display').addEventListener('click', async () => {
  const body = {
    display_mode: +$('display_mode').value,
    brightness: +$('brightness').value,
    color: hexToRgb565($('color').value),
    hide_status_leds: $('hide_status_leds').checked ? 1 : 0,
  };
  await fetch('/api/settings', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(body)});
  flash('saved_display');
});

// ----- alarms -----
const DAYS = ['S','M','T','W','T','F','S'];
function loadAlarms(arr) {
  const tb = document.querySelector('#alarms_tbl tbody'); tb.innerHTML = '';
  for (let i = 0; i < 7; i++) {
    const a = arr[i] || {enabled:0,hour:7,minute:0,days_mask:0,message:''};
    const tr = document.createElement('tr');
    tr.innerHTML = `<td>${i+1}</td>
      <td><input type="checkbox" data-k="enabled" ${a.enabled?'checked':''}></td>
      <td><input type="time" data-k="time" value="${fmt2(a.hour)}:${fmt2(a.minute)}"></td>
      ${DAYS.map((_,d) => `<td><input type="checkbox" data-d="${d}" ${(a.days_mask>>d)&1?'checked':''}></td>`).join('')}
      <td><input type="text" class="msg" data-k="message" maxlength="64" value="${(a.message||'').replace(/"/g,'&quot;')}"></td>`;
    tb.appendChild(tr);
  }
}
$('save_alarms').addEventListener('click', async () => {
  const rows = document.querySelectorAll('#alarms_tbl tbody tr');
  const alarms = Array.from(rows).map(tr => {
    const [hh, mm] = tr.querySelector('[data-k=time]').value.split(':').map(Number);
    let mask = 0;
    tr.querySelectorAll('[data-d]').forEach(cb => { if (cb.checked) mask |= 1 << +cb.dataset.d; });
    return {
      enabled: tr.querySelector('[data-k=enabled]').checked ? 1 : 0,
      hour: hh|0, minute: mm|0,
      days_mask: mask,
      message: tr.querySelector('[data-k=message]').value.slice(0, 64),
    };
  });
  await fetch('/api/alarms', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify({alarms})});
  flash('saved_alarms');
});

// ----- presets -----
const MODES = ['T+Wx','T only','T+Date'];
function loadPresets(arr) {
  const tb = document.querySelector('#presets_tbl tbody'); tb.innerHTML = '';
  for (let i = 0; i < 4; i++) {
    const p = arr[i] || {name:'',color:0,display_mode:0,hide_status_leds:0,brightness:5};
    const tr = document.createElement('tr');
    tr.innerHTML = `<td>${i+1}</td>
      <td><input type="text" data-k="name" maxlength="15" value="${(p.name||'').replace(/"/g,'&quot;')}"></td>
      <td><select data-k="display_mode">${MODES.map((m,j)=>`<option value="${j}" ${p.display_mode==j?'selected':''}>${m}</option>`).join('')}</select></td>
      <td><input type="color" data-k="color" value="${rgb565ToHex(p.color)}"></td>
      <td><input type="checkbox" data-k="hide_status_leds" ${p.hide_status_leds?'checked':''}></td>
      <td><input type="number" data-k="brightness" min="1" max="5" value="${p.brightness||5}"></td>
      <td><button class="apply" data-i="${i}">Apply</button></td>`;
    tb.appendChild(tr);
  }
  document.querySelectorAll('#presets_tbl .apply').forEach(b => {
    b.addEventListener('click', async () => {
      await fetch('/api/preset/apply?n=' + b.dataset.i, {method:'POST'});
      flash('saved_presets');
      loadDisplay();
    });
  });
}
$('save_presets').addEventListener('click', async () => {
  const rows = document.querySelectorAll('#presets_tbl tbody tr');
  const presets = Array.from(rows).map(tr => ({
    name: tr.querySelector('[data-k=name]').value.slice(0,15),
    display_mode: +tr.querySelector('[data-k=display_mode]').value,
    color: hexToRgb565(tr.querySelector('[data-k=color]').value),
    hide_status_leds: tr.querySelector('[data-k=hide_status_leds]').checked ? 1 : 0,
    brightness: +tr.querySelector('[data-k=brightness]').value,
  }));
  await fetch('/api/presets', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify({presets})});
  flash('saved_presets');
});

// ----- location / tz -----
function applyAutoTzUi() {
  const auto = $('auto_tz').checked;
  $('tz_id').disabled = auto;
}
function applyAutoLocationUi() {
  const auto = $('auto_location').checked;
  $('owm_city').disabled = auto;
  $('owm_state').disabled = auto;
  $('owm_country').disabled = auto;
}
async function populateTz(s) {
  const tzs = await (await fetch('/api/tz_list')).json();
  const sel = $('tz_id'); sel.innerHTML = '';
  tzs.zones.forEach(z => {
    const opt = document.createElement('option');
    opt.value = z.id; opt.textContent = z.label;
    opt.dataset.posix = z.posix;
    if (z.id === s.tz_id) opt.selected = true;
    sel.appendChild(opt);
  });
  // If the device picked an IANA zone that isn't in our hand-curated
  // table, the dropdown won't have a matching option; surface the
  // current value as a non-selectable hint so the user still sees what
  // is in effect.
  if (s.tz_id && !Array.from(sel.options).some(o => o.value === s.tz_id)) {
    const opt = document.createElement('option');
    opt.value = s.tz_id;
    opt.textContent = s.tz_id + ' (auto)';
    opt.selected = true;
    sel.appendChild(opt);
  }
}
$('auto_tz').addEventListener('change', applyAutoTzUi);
$('auto_location').addEventListener('change', applyAutoLocationUi);
$('save_location').addEventListener('click', async () => {
  const sel = $('tz_id');
  const opt = sel.options[sel.selectedIndex];
  const body = {
    auto_tz:       $('auto_tz').checked ? 1 : 0,
    auto_location: $('auto_location').checked ? 1 : 0,
    owm_city:      $('owm_city').value,
    owm_state:     $('owm_state').value,
    owm_country:   $('owm_country').value.trim().toUpperCase(),
  };
  // Only send TZ if the user can edit it; otherwise the auto-TZ task
  // owns it and overwriting from the (disabled) dropdown could undo a
  // fresh lookup.
  if (!$('auto_tz').checked && opt) {
    body.tz_id    = opt.value;
    body.posix_tz = opt.dataset.posix;
  }
  await fetch('/api/settings', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(body)});
  flash('saved_location');
  // Re-poll so the user sees freshly auto-detected values after a save
  // that enables auto-mode.
  setTimeout(loadDisplay, 1500);
});

// ----- wifi -----
async function loadWifi() {
  const w = await (await fetch('/api/wifi')).json();
  const st = $('wifi_status');
  st.textContent = w.ap_mode
    ? 'AP provisioning mode active (no STA connection).'
    : (w.active_ssid ? ('Connected to: ' + w.active_ssid) : 'Not connected.');
  const tb = document.querySelector('#wifi_tbl tbody'); tb.innerHTML = '';
  (w.networks || []).forEach((n, i) => {
    const tr = document.createElement('tr');
    tr.dataset.slot = n.slot;
    tr.dataset.hasPassword = n.has_password ? '1' : '0';
    const ssidCell = `<td><input type="text" class="wifi-ssid" maxlength="32" value="${(n.ssid||'').replace(/"/g,'&quot;')}"></td>`;
    let pwCell;
    if (n.ssid && n.has_password) {
      pwCell = `<td>
        <button type="button" class="wifi-change-pw">Change Password</button>
        <input type="password" class="wifi-pw hidden" maxlength="64" autocomplete="new-password">
      </td>`;
    } else {
      // Blank slot OR existing entry with no PW set: show the field directly.
      pwCell = `<td><input type="password" class="wifi-pw" maxlength="64" placeholder="(open network)" autocomplete="new-password"></td>`;
    }
    tr.innerHTML = `<td>${i+1}</td>${ssidCell}${pwCell}
      <td><input type="checkbox" class="wifi-enabled" ${n.in_use?'checked':''}></td>
      <td><button type="button" class="wifi-forget" ${(!n.ssid)?'disabled':''}>Forget</button></td>`;
    tb.appendChild(tr);
  });
  document.querySelectorAll('.wifi-change-pw').forEach(btn => {
    btn.addEventListener('click', () => {
      const tr = btn.closest('tr');
      btn.classList.add('hidden');
      const inp = tr.querySelector('.wifi-pw');
      inp.classList.remove('hidden');
      inp.dataset.touched = '1';
      inp.focus();
    });
  });
  document.querySelectorAll('.wifi-forget').forEach(btn => {
    btn.addEventListener('click', async () => {
      const tr = btn.closest('tr');
      if (!confirm('Forget network "' + tr.querySelector('.wifi-ssid').value + '"?')) return;
      await fetch('/api/wifi/forget?n=' + tr.dataset.slot, {method:'POST'});
      loadWifi();
    });
  });
}
$('save_wifi').addEventListener('click', async () => {
  const rows = document.querySelectorAll('#wifi_tbl tbody tr');
  const networks = Array.from(rows).map(tr => {
    const slot = +tr.dataset.slot;
    const ssid = tr.querySelector('.wifi-ssid').value.trim();
    const enabled = tr.querySelector('.wifi-enabled').checked;
    const pwInput = tr.querySelector('.wifi-pw');
    const hadPw = tr.dataset.hasPassword === '1';
    const entry = { slot, ssid, in_use: !!(enabled && ssid) };
    // Password rules:
    //  - blank/new slot (hadPw=false): always send what's in the box
    //    (empty string = open network; non-empty = set PW).
    //  - existing slot with PW: only send password if the user clicked
    //    Change Password (input.dataset.touched). Otherwise preserve.
    const visible = !pwInput.classList.contains('hidden');
    if (!hadPw || (hadPw && visible && pwInput.dataset.touched)) {
      entry.password = pwInput.value;
    }
    return entry;
  }).filter(e => e.ssid || (tr => false)); // keep all rows; server handles empties
  // Only persist rows with a non-empty SSID, or rows that the user
  // explicitly turned in_use off on (which is implicit since we always
  // send all 4 rows and the server erases empty+disabled slots).
  await fetch('/api/wifi', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify({networks})});
  flash('saved_wifi');
  // Reload so password fields collapse back into "Change Password" form.
  setTimeout(loadWifi, 500);
});
$('scan_wifi').addEventListener('click', async () => {
  const out = $('scan_results');
  out.textContent = 'Scanning...';
  try {
    const r = await fetch('/api/wifi/scan', {method:'POST'});
    const j = await r.json();
    if (!j.results || !j.results.length) { out.textContent = 'No networks found.'; return; }
    out.innerHTML = '<strong>Visible networks:</strong><br>' +
      j.results.map(n => `${n.ssid} (${n.rssi} dBm${n.auth ? '' : ', open'})`).join('<br>');
  } catch (e) { out.textContent = 'Scan failed.'; }
});
document.querySelector('nav button[data-tab=wifi]').addEventListener('click', loadWifi);

// ----- advanced tab -----
function renderApiKey(hasKey) {
  const row = $('apikey_row');
  if (hasKey) {
    row.innerHTML = '<button type="button" id="apikey_change">Change API Key</button>' +
      '<input type="text" id="apikey_input" class="hidden" maxlength="47" autocomplete="off">';
    $('apikey_change').addEventListener('click', () => {
      $('apikey_change').classList.add('hidden');
      const inp = $('apikey_input');
      inp.classList.remove('hidden');
      inp.dataset.touched = '1';
      inp.focus();
    });
  } else {
    row.innerHTML = '<input type="text" id="apikey_input" maxlength="47" ' +
      'autocomplete="off" placeholder="(not set)">';
    $('apikey_input').dataset.touched = '1';
  }
}
async function loadAdvanced() {
  const s = await (await fetch('/api/settings')).json();
  $('hostname').value = s.hostname || '';
  renderApiKey(!!s.has_owm_api_key);
  // reset transient confirm UI any time we (re)enter the tab
  $('reboot_confirm_row').classList.add('hidden');
  $('factory_confirm_row').classList.add('hidden');
  $('factory_confirm_input').value = '';
  $('saved_reboot').textContent = '';
  $('saved_factory').textContent = '';
}
$('save_advanced').addEventListener('click', async () => {
  const body = {};
  const host = $('hostname').value.trim();
  if (host) body.hostname = host;
  const inp = $('apikey_input');
  const key = inp ? inp.value.trim() : '';
  if (inp && inp.dataset.touched === '1' && key) {
    body.owm_api_key = key;
  }
  const r = await fetch('/api/settings', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify(body),
  });
  if (r.ok) {
    const result = await r.json();
    if (body.owm_api_key && result.weather_refresh_attempted) {
      $('saved_advanced').textContent = result.weather_refresh_ok
        ? 'saved; weather updated'
        : 'key saved; weather refresh failed';
      setTimeout(() => $('saved_advanced').textContent = '', 3500);
    } else if (body.owm_api_key) {
      $('saved_advanced').textContent = 'key saved; weather refresh pending';
      setTimeout(() => $('saved_advanced').textContent = '', 3500);
    } else {
      flash('saved_advanced');
    }
    setTimeout(loadAdvanced, 500);
  } else {
    $('saved_advanced').textContent = 'save failed';
  }
});

// reboot button: two-step confirm
$('reboot_btn').addEventListener('click', () => {
  $('reboot_confirm_row').classList.remove('hidden');
  $('saved_reboot').textContent = '';
});
$('reboot_cancel').addEventListener('click', () => {
  $('reboot_confirm_row').classList.add('hidden');
});
$('reboot_confirm').addEventListener('click', async () => {
  $('reboot_confirm_row').classList.add('hidden');
  $('saved_reboot').textContent = 'rebooting...';
  try {
    await fetch('/api/reboot', {method:'POST'});
  } catch (e) { /* the connection will drop; that's expected */ }
});

// factory reset: text-confirm
$('factory_btn').addEventListener('click', () => {
  $('factory_confirm_row').classList.remove('hidden');
  $('factory_confirm_input').value = '';
  $('factory_confirm_input').focus();
  $('saved_factory').textContent = '';
});
$('factory_cancel').addEventListener('click', () => {
  $('factory_confirm_row').classList.add('hidden');
});
$('factory_confirm').addEventListener('click', async () => {
  const v = $('factory_confirm_input').value;
  if (v !== 'CONFIRM') {
    $('saved_factory').textContent = 'type CONFIRM exactly';
    return;
  }
  $('factory_confirm_row').classList.add('hidden');
  $('saved_factory').textContent = 'resetting...';
  try {
    await fetch('/api/factory_reset', {
      method: 'POST',
      headers: {'Content-Type':'application/json'},
      body: JSON.stringify({confirm: 'CONFIRM'}),
    });
  } catch (e) { /* connection drops on reboot */ }
});
document.querySelector('nav button[data-tab=advanced]').addEventListener('click', loadAdvanced);

// ----- security tab -----
async function loadSecurity() {
  const s = await (await fetch('/api/settings')).json();
  $('web_auth_required').checked = !!s.web_auth_required;
  $('web_auth_username').value = s.web_auth_username || '';
  $('web_auth_remember_seconds').value =
    s.web_auth_remember_seconds || 7776000;
  $('web_auth_password').value = '';
  $('saved_security').textContent = '';
}
$('save_security').addEventListener('click', async () => {
  const username = $('web_auth_username').value.trim();
  if (!username) {
    $('saved_security').textContent = 'username required';
    return;
  }
  const rememberSeconds = Number($('web_auth_remember_seconds').value);
  if (!Number.isInteger(rememberSeconds) ||
      rememberSeconds < 1 || rememberSeconds > 31536000) {
    $('saved_security').textContent =
      'duration must be 1-31536000 seconds';
    return;
  }
  const body = {
    web_auth_required: $('web_auth_required').checked ? 1 : 0,
    web_auth_username: username,
    web_auth_remember_seconds: rememberSeconds,
  };
  const pw = $('web_auth_password').value;
  if (pw) body.web_auth_password = pw;
  const r = await fetch('/api/settings', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify(body),
  });
  if (r.ok) {
    $('web_auth_password').value = '';
    $('saved_security').textContent = 'saved';
    const authState = await (await fetch('/api/auth/status')).json();
    if (authState.required && !authState.authenticated) {
      location.replace('/login');
      return;
    }
    setTimeout(() => $('saved_security').textContent = '', 3500);
  } else {
    $('saved_security').textContent = 'save failed';
  }
});
$('logout').addEventListener('click', async () => {
  await fetch('/api/auth/logout', {method: 'POST'});
  location.replace('/login');
});
$('revoke_sessions').addEventListener('click', async () => {
  if (!confirm('Sign out every trusted device?')) return;
  const r = await fetch('/api/auth/revoke', {method: 'POST'});
  if (r.ok) location.replace('/login');
});
document.querySelector('nav button[data-tab=security]').addEventListener('click', loadSecurity);

// ----- weather tab -----
async function loadWeather() {
  const s = await (await fetch('/api/settings')).json();
  // weather_fields is a uint32 on the wire; JS bitwise is signed-32 so
  // coerce through >>> 0 when reconstructing.
  const mask = (s.weather_fields || 0) >>> 0;
  const cat = s.weather_field_catalog || [];
  const root = $('weather_fields_list');
  root.innerHTML = '';
  cat.forEach(f => {
    const checked = ((mask >>> f.bit) & 1) ? 'checked' : '';
    const label = document.createElement('label');
    label.className = 'wx-field';
    label.innerHTML = `<input type="checkbox" data-bit="${f.bit}" ${checked}> ${f.label}`;
    root.appendChild(label);
  });
}
$('save_weather').addEventListener('click', async () => {
  let mask = 0 >>> 0;
  document.querySelectorAll('#weather_fields_list input[type=checkbox]').forEach(cb => {
    if (cb.checked) mask = (mask | (1 << +cb.dataset.bit)) >>> 0;
  });
  await fetch('/api/settings', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify({weather_fields: mask}),
  });
  flash('saved_weather');
});
document.querySelector('nav button[data-tab=weather]').addEventListener('click', loadWeather);

loadDisplay();
