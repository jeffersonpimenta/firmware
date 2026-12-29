// avisos.js — avisos do sistema, de todas as fazendas salvas, enquanto o aplicativo está aberto. Fechado, não chega nada.
'use strict';
const Avisos = (function () {
  const KEY = 'irrigacao-avisos';
  const OFF_MS = 20000; // queda mais curta que isto é só uma reconexão
  const OWN_MS = 15000; // zona que mudou logo depois de um comando daqui: a pessoa já sabe
  const TIPOS = { alertas: 'Alertas novos', estacao: 'Estação sem contato', bateria: 'Bateria das estações', gateway: 'Gateway sem conexão e de volta', zonas: 'Zona aberta e fechada' };
  const tipoDe = (a) => ([5, 6].includes(num(a.type)) ? 'estacao' : num(a.type) >= 1 && num(a.type) <= 4 ? 'bateria' : 'alertas');
  const idOf = (a) => [a.node, a.type, a.arg, a.atMs].map(num).join('-');

  // Compara este momento com o anterior. O que veio guardado no servidor só serve de ponto de partida.
  function step(mem, s, now) {
    const out = { events: [], alerts: false };
    if (!s.ready) { // quem está sem internet é este aparelho
      mem.base = null;
      mem.up = false;
      mem.badAt = 0;
      return out;
    }
    if (s.fresh) {
      if (mem.told) out.events.push(['gateway', 'O gateway voltou.']);
      mem.told = false;
      mem.up = true;
      mem.badAt = 0;
    } else if (mem.up && !mem.told) {
      mem.badAt = mem.badAt || now;
      if (now - mem.badAt >= OFF_MS) {
        mem.told = true;
        out.events.push(['gateway', 'O gateway está sem conexão.']);
      }
    }
    if (!s.fresh || !s.ov) {
      mem.base = null;
      return out;
    }
    const old = mem.base;
    if (old && old.n === s.n) return out;
    mem.base = { n: s.n, sessao: s.sessao, open: s.open, alerts: num(s.ov.alertCount) };
    if (!old || !s.live || old.sessao !== s.sessao) {
      out.first = true;
      return out;
    }
    s.open.forEach((id) => old.open.has(id) || out.events.push(['zonas', id, 'aberta']));
    old.open.forEach((id) => s.open.has(id) || out.events.push(['zonas', id, 'fechada']));
    out.alerts = mem.base.alerts !== old.alerts;
    return out;
  }

  let conf = {};
  try {
    conf = JSON.parse(localStorage.getItem(KEY)) || {};
  } catch (e) {}
  const can = () => 'Notification' in window && 'serviceWorker' in navigator && isSecureContext;
  const on_ = () => !!conf.on && can() && Notification.permission === 'granted';
  const save = () => localStorage.setItem(KEY, JSON.stringify(conf));

  async function show(id, tipo, text, tag) {
    const farm = Login.list().find((f) => f.id === id);
    if (!farm || !on_() || (conf.off || []).includes(tipo)) return;
    const reg = await navigator.serviceWorker.ready;
    // A mesma etiqueta substitui: o aviso nunca aparece duas vezes.
    reg.showNotification(Login.label(farm), { body: text, tag: id + '-' + tag, icon: 'icons/icon-192.png', data: { fazenda: id } });
  }
  // Os textos das telas vêm escapados para HTML; no aviso é texto puro.
  const plain = (h) => Object.assign(document.createElement('textarea'), { innerHTML: h }).value;

  // Uma por fazenda: a comparação de uma não pode enxergar a outra.
  function watch(farmId, l) {
    const mem = {};
    let known = null; // alertas já vistos; null = ainda não lidos
    const own = {}; // zona (ou 'todas') → hora do último comando dado aqui
    const isOwn = (id) => Date.now() - Math.max(own[id] || 0, own.todas || 0) < OWN_MS;
    const read = async (route) => {
      const a = await l.call('GET', route);
      if (a.status !== 200) throw new Error(route);
      return arr(a.body);
    };
    // Sem os nomes o aviso ainda vale.
    const names = (route) => read(route).catch(() => []);

    async function readAlerts(silent) {
      const alerts = await read('/alerts');
      const fresh = alerts.filter((a) => known && !known.has(idOf(a)));
      known = new Set(alerts.map(idOf));
      if (silent || !fresh.length) return;
      const [zones, stations, groups] = await Promise.all(['/zones', '/stations', '/groups'].map(names));
      fresh.forEach((a) => {
        const t = num(a.type);
        const info = t === 11 ? groupAlert(num(a.arg), zones, groups) : t === 8 ? commandAlert(num(a.arg), zones) : ALERT_INFO[t] || ['Alerta novo'];
        show(farmId, tipoDe(a), plain(`${info[0]} · ${info[2] || placeName(stations, a.node, 0)}`), 'alerta-' + idOf(a));
      });
    }
    const call = l.call;
    l.call = (m, route, body, ...a) => {
      if (m === 'POST' && route === '/command' && ['open', 'close', 'close_all'].includes(body.kind)) own[body.zoneId || 'todas'] = Date.now();
      return call(m, route, body, ...a);
    };
    return {
      forget: () => (mem.base = known = null),
      check() {
        const s = { ...l.bare(), ...l.status() };
        const r = step(mem, { ...s, open: new Set(s.zones.filter((z) => z.aberta).map((z) => z.id)) }, Date.now());
        r.events.forEach(([tipo, a, b]) => {
          if (tipo === 'gateway') show(farmId, tipo, a, 'gateway');
          else if (!isOwn(a)) names('/zones').then((zones) => show(farmId, 'zonas', `${plain(zoneName(zones, a))} ${b}.`, 'zona-' + a)).catch(() => {});
        });
        if (r.first) readAlerts(true).catch(() => {});
        else if (r.alerts) readAlerts(false).catch(() => {});
        return s.ov ? num(s.ov.alertCount) : 0;
      },
    };
  }

  const watches = [...links].map(([id, l]) => watch(id, l));
  function check() {
    if (!on_()) return watches.forEach((w) => w.forget());
    const total = watches.reduce((n, w) => n + w.check(), 0);
    if (navigator.setAppBadge) navigator.setAppBadge(total).catch(() => {});
  }
  if (watches.length) setInterval(check, 1000);

  // Cartão na tela Acesso remoto.
  function html() {
    let body;
    if (!can()) body = '<div class="sub">Este navegador não mostra avisos. No iPhone, instale o aplicativo antes.</div>';
    else if (Notification.permission === 'denied') body = '<div class="sub">Os avisos estão bloqueados. Libere nas configurações do navegador para este site.</div>';
    else if (!on_()) body = '<button class="btn outline big" data-avon>Ligar avisos</button>';
    else body = Object.keys(TIPOS).map((k) => togRow(`data-avtipo="${k}"`, TIPOS[k], !(conf.off || []).includes(k))).join('') + '<button class="btn ghost sm" data-avoff>Desligar avisos</button>';
    return `<div class="card form"><h2 class="name">Avisos</h2><div class="sub">De todos os controladores deste aparelho. Só chegam com o aplicativo aberto. Fechado ou suspenso pelo celular, nenhum aviso chega.</div>${body}</div>`;
  }
  function wire(redraw) {
    on('[data-avon]', async () => {
      if ((await Notification.requestPermission()) === 'granted') {
        conf.on = true;
        save();
      }
      redraw();
    });
    on('[data-avoff]', () => {
      conf.on = false;
      save();
      if (navigator.clearAppBadge) navigator.clearAppBadge().catch(() => {});
      redraw();
    });
    on('[data-avtipo]', (el) => {
      const k = el.dataset.avtipo;
      const off = conf.off || [];
      conf.off = off.includes(k) ? off.filter((x) => x !== k) : off.concat(k);
      save();
      redraw();
    });
  }
  // Ao sair, nada da fazenda fica na central de avisos.
  async function clear() {
    if (navigator.clearAppBadge) navigator.clearAppBadge().catch(() => {});
    const reg = can() && (await navigator.serviceWorker.getRegistration());
    if (reg) (await reg.getNotifications()).forEach((n) => n.close());
  }
  return { step, html, wire, clear };
})();
