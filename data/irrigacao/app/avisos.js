// avisos.js — avisos do sistema, de todas as fazendas salvas, enquanto o aplicativo está aberto. Fechado, não chega nada.
'use strict';
const Avisos = (function () {
  const KEY = 'irrigacao-avisos';
  const OFF_MS = 20000; // queda mais curta que isto é só uma reconexão
  const OWN_MS = 15000; // zona que mudou logo depois de um comando daqui: a pessoa já sabe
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
    mem.base = { n: s.n, sessao: s.sessao, open: s.open, alerts: num(s.ov.alertCount), pair: s.ov.pairingPending ? num(s.ov.pairingNodeId) : 0 };
    if (!old || !s.live || old.sessao !== s.sessao) {
      out.first = true;
      return out;
    }
    s.open.forEach((id) => old.open.has(id) || out.events.push(['zonas', id, 'aberta']));
    old.open.forEach((id) => s.open.has(id) || out.events.push(['zonas', id, 'fechada']));
    if (mem.base.pair && mem.base.pair !== old.pair) out.events.push(['parear', 'Uma estação nova quer entrar na rede. Aprove em Estações.']);
    out.alerts = mem.base.alerts !== old.alerts;
    return out;
  }

  // Num endereço http que não seja localhost o navegador não oferece avisos.
  const can = () => 'Notification' in window && 'serviceWorker' in navigator && isSecureContext;
  const on_ = () => can() && Notification.permission === 'granted';
  // Só vale dentro de um toque da pessoa. Depois da resposta o navegador não pergunta de novo.
  const request = async () => {
    if (can() && Notification.permission === 'default') await Notification.requestPermission();
  };

  async function show(id, text, tag) {
    const farm = Login.list().find((f) => f.id === id);
    if (!farm || !on_()) return;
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
        show(farmId, plain(`${info[0]} · ${info[2] || placeName(stations, a.node, 0)}`), 'alerta-' + idOf(a));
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
          if (tipo !== 'zonas') show(farmId, a, tipo);
          else if (!isOwn(a)) names('/zones').then((zones) => show(farmId, `${plain(zoneName(zones, a))} ${b}.`, 'zona-' + a)).catch(() => {});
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

  // Quem já tinha entrado: a pergunta vem no primeiro toque.
  if (watches.length) document.addEventListener('click', () => request().catch(() => {}), { once: true });

  // Ao remover um controlador, nada dele fica na central de avisos.
  async function clear(id) {
    const reg = can() && (await navigator.serviceWorker.getRegistration());
    if (reg) (await reg.getNotifications()).filter((n) => (n.data || {}).fazenda === id).forEach((n) => n.close());
    if (watches.length < 2 && navigator.clearAppBadge) await navigator.clearAppBadge();
  }
  return { step, request, clear };
})();
