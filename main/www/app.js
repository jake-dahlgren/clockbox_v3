// Clockbox web UI client. Talks to /api/* endpoints; cJSON on the device
// side. All endpoints are unauthenticated on the LAN by design; only the
// firmware upload at /update requires HTTP Basic auth.

const $ = (id) => document.getElementById(id);
const fmt2 = (n) => String(n).padStart(2, '0');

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
}
$('save_location').addEventListener('click', async () => {
  const sel = $('tz_id');
  const opt = sel.options[sel.selectedIndex];
  const body = {
    owm_city: $('owm_city').value,
    owm_state: $('owm_state').value,
    tz_id: opt ? opt.value : '',
    posix_tz: opt ? opt.dataset.posix : '',
  };
  await fetch('/api/settings', {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(body)});
  flash('saved_location');
});

loadDisplay();
