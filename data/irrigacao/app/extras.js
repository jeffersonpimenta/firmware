// extras.js — o que o aplicativo tem além do painel local: zonas favoritas na tela inicial.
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
})();
