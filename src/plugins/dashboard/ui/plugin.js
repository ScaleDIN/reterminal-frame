// Dashboard plugin: its settings. The place search and the time zone rule are worked out here in the browser.
App.plugin((() => {
  const $ = K.$;
  let app, ed, cfg = null, place = null, zone = null, hits = [], loading = false;

  // ---------------------------------------------------------------- time zone name -> POSIX rule for the frame
  function offsets(name) {
    const f = new Intl.DateTimeFormat('en-US', { timeZone: name, hourCycle: 'h23', year: 'numeric', month: 'numeric', day: 'numeric', hour: 'numeric', minute: 'numeric', second: 'numeric' });
    return (t) => {  // seconds east of UTC at t (s)
      const p = {}; f.formatToParts(t * 1000).forEach((x) => { p[x.type] = +x.value; });
      return Date.UTC(p.year, p.month - 1, p.day, p.hour, p.minute, p.second) / 1000 - t;
    };
  }
  function posix(name, year = new Date().getUTCFullYear()) {
    const off = offsets(name), DAY = 86400, first = Date.UTC(year, 0, 1) / 1000, end = Date.UTC(year + 6, 0, 1) / 1000;
    const hms = (s) => { const a = Math.abs(s), m = Math.floor(a / 60) % 60; return (s < 0 ? '-' : '') + Math.floor(a / 3600) + (m ? ':' + K.p2(m) : ''); };
    const abbr = (o) => '<' + (o < 0 ? '-' : '+') + K.p2(Math.floor(Math.abs(o) / 3600)) + (o % 3600 ? K.p2(Math.abs(o) / 60 % 60) : '') + '>' + hms(-o);
    const up = [], down = [];
    for (let t = first, o = off(t); t < end; t += DAY) {
      const n = off(t + DAY);
      if (n === o) continue;
      let a = t, b = t + DAY;
      while (b - a > 1) { const m = Math.floor((a + b) / 2); if (off(m) === o) a = m; else b = m; }
      (n > o ? up : down).push(b + o);  // the wall clock at the moment it changes
      o = n;
    }
    const now = off(Date.now() / 1000);
    if (!up.length && !down.length) return abbr(now);
    const rule = (list) => {  // "last Sunday of March at 2:00", the same every year; "Thursday 24:00" is written that way
      if (list.length !== 6) return null;
      for (const back of [0, DAY]) {
        const d = list.map((t) => {
          const x = new Date((t - back) * 1000), day = x.getUTCDate(), len = new Date(Date.UTC(x.getUTCFullYear(), x.getUTCMonth() + 1, 0)).getUTCDate();
          return { m: x.getUTCMonth() + 1, w: x.getUTCDay(), n: Math.ceil(day / 7), last: day + 7 > len, s: ((t % DAY) + DAY) % DAY + back };
        });
        const same = (k) => d.every((x) => x[k] === d[0][k]);
        if (!same('m') || !same('w') || !same('s')) continue;
        const n = d.every((x) => x.last) ? 5 : same('n') ? d[0].n : 0;
        if (n) return `,M${d[0].m}.${n}.${d[0].w}/${hms(d[0].s)}`;
      }
      return null;
    };
    const on = rule(up), of = rule(down);
    if (!on || !of) return null;  // no yearly rule (Morocco, ...)
    const o = [off(first), off(first + 182 * DAY)];
    return abbr(Math.min(...o)) + abbr(Math.max(...o)) + on + of;
  }
  const here = () => Intl.DateTimeFormat().resolvedOptions().timeZone || 'UTC';
  function setZone(name) {
    let tz = posix(name);
    const odd = !tz;
    if (odd) { const o = offsets(name)(Date.now() / 1000), m = Math.abs(o) / 60; tz = `<${o < 0 ? '-' : '+'}${K.p2(Math.floor(m / 60))}>${o < 0 ? '' : '-'}${Math.floor(m / 60)}:${K.p2(m % 60)}`; }
    zone = { zone: name, tz };
    if (odd) $('daMsg').textContent = `${name} changes its clock irregularly: today's offset is used, so save again after the next change.`;
    changed();
  }

  // ---------------------------------------------------------------- form
  const changed = () => {
    const d = ed.dirty() || !!place || !!(zone && cfg && zone.zone !== cfg.zone);
    $('daSave').disabled = !d;
    $('daUndo').style.visibility = d ? 'visible' : 'hidden';
    $('daPlace').textContent = (place || cfg || {}).place || 'none chosen';
    $('daZone').textContent = (zone && zone.zone) || (cfg && cfg.zone) || '—';
    $('daZoneB').style.visibility = $('daZone').textContent === here() ? 'hidden' : 'visible';
  };
  function fill() {
    const F = $('daForm'), b = (x) => (x ? 1 : 0);
    ed.fill({ weather: b(cfg.weather), calendar: b(cfg.calendar), home: b(cfg.home), status: b(cfg.status), fahrenheit: b(cfg.fahrenheit), ha_url: cfg.ha_url, entities: cfg.entities, links: '', ha_token: '' });
    $('daLinks').textContent = cfg.links ? `(${cfg.links} saved; paste to replace)` : '';
    F.links.placeholder = cfg.links ? '•••• saved' : 'https://calendar.google.com/calendar/ical/…/basic.ics';
    F.ha_token.placeholder = cfg.ha_token ? 'saved' : '';
    if (!cfg.zone && !zone) setZone(here());
    changed();
  }
  async function load() {
    if (loading) return;
    loading = true;
    try { cfg = await K.getJSON('/p/dashboard/config.json'); fill(); } catch (e) { $('daMsg').textContent = 'Could not load the settings (asleep?)'; }
    loading = false;
  }
  async function find() {
    const q = $('daFind').value.trim();
    if (q.length < 2) return;
    $('daMsg').textContent = '';
    $('daFindGo').disabled = true;
    try {
      const r = await fetch('https://geocoding-api.open-meteo.com/v1/search?count=8&language=en&name=' + encodeURIComponent(q));
      hits = (await r.json()).results || [];
      $('daHits').innerHTML = `<option value="">${hits.length ? 'Choose…' : 'Nothing found'}</option>` + hits.map((h, i) => `<option value="${i}">${K.esc([h.name, h.admin1, h.country].filter(Boolean).join(', '))}</option>`).join('');
      $('daHitsL').hidden = false;
    } catch (e) { $('daMsg').textContent = 'The place search needs internet in this browser.'; }
    $('daFindGo').disabled = false;
  }
  async function save(e) {
    e.preventDefault();
    const F = $('daForm'), data = {};
    ['weather', 'calendar', 'home', 'status', 'fahrenheit', 'entities'].forEach((k) => { data[k] = F[k].value; });
    data.ha_url = F.ha_url.value.trim();
    if (F.links.value.trim()) data.links = F.links.value;
    if (F.ha_token.value.trim()) data.ha_token = F.ha_token.value.trim();
    if (place) Object.assign(data, { lat: place.lat, lon: place.lon, place: place.place });
    if (zone) Object.assign(data, zone);
    if (!(await app.act('/p/dashboard/config', data, $('daMsg'), 'Saved.'))) return;
    place = zone = null;
    F.links.value = F.ha_token.value = '';
    ed.clear();
    await load();
    $('daMsg').textContent = 'Saved. “Show it now” at the top puts it on the screen.';
  }

  return {
    key: 'dashboard',
    posix,
    init(a) {
      app = a;
      ed = K.edits($('daForm'), changed);
      $('daFind').addEventListener('input', () => { delete $('daFind').dataset.edited; changed(); });
      $('daHits').addEventListener('input', () => {
        delete $('daHits').dataset.edited;
        const h = hits[$('daHits').value];
        if (!h) return changed();
        place = { lat: h.latitude.toFixed(2), lon: h.longitude.toFixed(2), place: h.name };
        if ($('daForm').weather.value === '0' && !cfg.place) { $('daForm').weather.value = '1'; $('daForm').weather.dataset.edited = '1'; }
        if (h.timezone) setZone(h.timezone); else changed();
      });
      if (location.hash === '#dashboard') load();
      $('daFindGo').onclick = find;
      $('daFind').onkeydown = (e) => { if (e.key === 'Enter') { e.preventDefault(); find(); } };
      $('daZoneB').onclick = () => setZone(here());
      $('daForm').onsubmit = save;
      $('daUndo').onclick = () => { place = zone = null; $('daHitsL').hidden = true; $('daFind').value = ''; $('daMsg').textContent = ''; ed.clear(); fill(); };
      $('daShow').onclick = () => app.act('/show', { key: 'dashboard', step: 'same' }, $('daShowMsg'), 'Getting the values, then the screen changes: about a minute.');
      $('daUse').onclick = () => app.act('/settings', { source: 'dashboard' }, $('daShowMsg'), 'The schedule and the buttons now show the dashboard.');
    },
    status(s) {
      const p = s.plugins.find((x) => x.key === 'dashboard'), on = s.settings.source === 'dashboard';
      $('daShow').disabled = s.refreshing;
      $('daUse').hidden = on;
      $('daState').innerHTML = (on ? 'The schedule shows the dashboard.' : 'The schedule shows something else now.') + (p && p.problem ? ` <b class="bad">${K.esc(p.problem)}</b>` : '');
    },
    shown() { if (ed && !ed.dirty() && !place) load(); },  // the first time may come before init
  };
})());
