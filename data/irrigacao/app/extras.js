// extras.js — o que o aplicativo tem além do painel local: zonas favoritas na tela inicial e histórico de irrigações.
'use strict';
(function () {
  // ===== Zonas favoritas =====
  const favs = () => (Login.active() || {}).fav || {}; // id da zona → minutos da última abertura
  const saveFavs = (fav) => Login.put({ ...Login.active(), fav });
  const maxMin = (z) => num(z.maxMin) || 120;

  const star = (id) => `<button class="btn ghost sm" data-fav="${id}" aria-pressed="${id in favs()}" aria-label="Favorita na tela inicial">${id in favs() ? '★' : '☆'}</button>`;
  function favsHtml() {
    const rows = arr(data && data.zones).filter((z) => num(z.id) in favs() && z.name);
    if (!rows.length) return '';
    return `<section><div class="sec-hdr"><h2>Favoritas</h2></div><div class="list">${rows.map((z) => {
      const id = num(z.id);
      const name = zoneName(data.zones, id);
      const act = zoneLeft(z, data.ov) >= 0 ? '<span class="chip green">Aberta</span>'
        : `<input class="finput favmin" ${numAttr(1, maxMin(z))} value="${Math.min(num(favs()[id]), maxMin(z))}" data-favmin="${id}" aria-label="Minutos para ${name}"><span class="sub">min</span><button class="btn outline sm" data-favopen="${id}">Abrir</button>`;
      return `<div class="list-row" data-askhere><div class="ainfo"><div class="amsg">${name}</div></div>${act}</div>`;
    }).join('')}</div></section>`;
  }
  // As telas continuam sendo as do painel; só o HTML ganha estes blocos antes de ir para a página.
  const basePut = put;
  put = (html) => {
    if (loaded && !formOpen && curName === 'overview') html = html.replace(/(data-closeall>[^<]*<\/button>)/, (m) => m + favsHtml());
    if (curName === 'zones' && !formOpen) html = html.replace(/<button class="btn ghost sm" data-zedit="(\d+)">/g, (m, id) => star(num(id)) + m);
    if (!basePut(html)) return false;
    on('[data-fav]', (b) => {
      const id = num(b.dataset.fav);
      const f = { ...favs() };
      if (id in f) delete f[id];
      else f[id] = zoneMinutes(byId(data.zones, id));
      saveFavs(f);
      b.textContent = id in f ? '★' : '☆';
      b.setAttribute('aria-pressed', id in f);
    });
    on('[data-favopen]', (b) => {
      const z = byId(data.zones, b.dataset.favopen);
      const min = num(view.querySelector(`[data-favmin="${num(z.id)}"]`).value);
      if (!Number.isInteger(min) || min < 1 || min > maxMin(z)) return toast(`O tempo deve ficar entre 1 e ${maxMin(z)} min.`, true);
      return ask(b, `Abrir ${z.name} por ${min} min?`, 'Abrir', async () => {
        const r = await run('/command', { kind: 'open', zoneId: num(z.id), durationS: min * 60 }, `Comando de abrir enviado: ${z.name}.`);
        if (r.ok) saveFavs({ ...favs(), [num(z.id)]: min });
      });
    });
    return true;
  };

  // ===== Histórico de irrigações, do registro de eventos do gateway =====
  const DAYS = 14;
  const AUDIT_N = 250;
  // Zona que o registro abriu, ou 0. O registro do comando e o da estação contam uma vez só.
  function openings(rows, d) {
    const last = {};
    return arr(rows).filter((r) => [0, 3].includes(num(r.acao)) && !num(r.resultado) && num(r.ts)).sort((a, b) => a.ts - b.ts).flatMap((r) => {
      const node = num(r.node) || d.self;
      const label = auditTarget(r, d);
      const byOut = arr(d.zones).find((z) => num(z.node) === node && num(z.index) === num(r.alvo) && (num(z.tipo) === 1) === (num(r.acao) === 3));
      const z = label === zoneName(d.zones, r.alvo) ? byId(d.zones, r.alvo) : /^(válvula|saída) \d+$/.test(label) ? byOut : null;
      if (!z || r.ts - (last[z.id] || 0) < 60) return [];
      last[z.id] = r.ts;
      return [{ zone: num(z.id), ts: num(r.ts), day: Math.floor(r.ts / 86400) }];
    });
  }
  const bar = (n, max) => `<svg class="hbar" width="100%" height="10" aria-hidden="true"><rect width="${max ? Math.round((n / max) * 100) : 0}%" height="10" rx="4"/></svg>`;
  const row = (l, sub, n, max) => `<div class="hrow"><div class="hlbl">${l}${sub ? `<div class="sub">${sub}</div>` : ''}</div>${bar(n, max)}<b class="hval">${n}</b></div>`;
  function historyHtml(d) {
    const times = arr(d.rows).map((r) => num(r.ts)).filter(Boolean);
    if (!times.length) return '<div class="empty">O gateway ainda não tem registros.</div>';
    const first = Math.min(...times);
    const today = Math.floor(d.now / 86400);
    // Antes do primeiro registro não há dado: o dia não aparece, em vez de aparecer com zero.
    const from = Math.max(Math.floor(first / 86400), today - DAYS + 1);
    const list = openings(d.rows, d).filter((o) => o.day >= from);
    const count = (l, key) => l.reduce((m, o) => m.set(o[key], (m.get(o[key]) || 0) + 1), new Map());
    const days = count(list, 'day');
    const zones = [...count(list, 'zone')].sort((a, b) => b[1] - a[1]);
    const maxDay = Math.max(0, ...days.values());
    const names = (day) => [...count(list.filter((o) => o.day === day), 'zone')].map(([id, n]) => zoneName(d.zones, id) + (n > 1 ? ` (${n})` : '')).join(', ');
    const dayRows = [];
    for (let day = today; day >= from; day--) {
      const dt = new Date(day * 86400000);
      dayRows.push(row(`${DIAS[dt.getUTCDay()]} ${dmy(dt).slice(0, 5)}`, names(day), days.get(day) || 0, maxDay));
    }
    return `<p class="screen-sub">Aberturas confirmadas nos registros do gateway, desde ${fmtEpoch(Math.max(first, from * 86400))}. Zonas de grupos ligadas à placa do gateway podem não aparecer.</p>
      <div class="card"><h2 class="name">Por dia</h2>${dayRows.join('')}</div>
      <div class="card"><h2 class="name">Por zona</h2>${zones.map(([id, n]) => row(zoneName(d.zones, id), 'última ' + fmtEpoch(list.filter((o) => o.zone === id).pop().ts), n, zones[0][1])).join('') || '<div class="sub">Nenhuma abertura no período.</div>'}</div>`;
  }
  SCREENS.historico = {
    sub: 'Histórico de irrigações',
    async load() {
      const [rows, zones, stations, ov, time] = await Promise.all([
        getJson(`/audit?fmt=json&n=${AUDIT_N}`, 25000), getJson('/zones'), get('/stations', [], 60000), get('/overview', {}, 30000), get('/time', null, 600000)]);
      setClock(ov, time);
      return { rows, zones: arr(zones), stations, programs: [], self: num(ov.selfNode), now: gwNow().getTime() / 1000 };
    },
    paint: (d) => put(historyHtml(d)),
  };
  MENU.unshift(['historico', 'Aberturas por dia e por zona']);
  window.Extras = { openings, historyHtml };
})();
