// login.js — fazendas salvas neste aparelho e uma ligação com cada uma; as telas mostram a ativa. Carregado antes das telas.
'use strict';
const SITE_PADRAO = window.SITE || { servidor: 'localhost', porta: 9001, caminho: '/mqtt', tls: false, local: true, versao: '' };
const Login = (function () {
  const KEY = 'irrigacao-app';
  const empty = () => ({ cid: IrrigLink.hex(8), fazendas: [], ativa: '' });
  function read() {
    try {
      const d = JSON.parse(localStorage.getItem(KEY));
      if (d && /^[0-9a-f]{16}$/.test(d.cid) && Array.isArray(d.fazendas)) return d;
    } catch (e) {}
    return empty();
  }
  const data = read();
  const write = () => localStorage.setItem(KEY, JSON.stringify(data));
  const active = () => data.fazendas.find((f) => f.id === data.ativa) || null;

  return {
    KEY,
    list: () => data.fazendas,
    active,
    // Gateways sem nome próprio se chamam todos igual: aí o usuário desempata.
    label(f) {
      const name = (x) => x.nome || x.fazenda || x.usuario;
      return name(f) + (data.fazendas.some((x) => x.id !== f.id && name(x) === name(f)) ? ` (${f.usuario})` : '');
    },
    // Grava e devolve o id; `f` sem id é uma fazenda nova.
    put(f) {
      const i = data.fazendas.findIndex((x) => x.id === f.id);
      const row = { ...f, id: f.id || IrrigLink.hex(4) };
      if (i >= 0) data.fazendas[i] = row;
      else data.fazendas.push(row);
      write();
      return row.id;
    },
    use(id) {
      data.ativa = id;
      write();
    },
    remove(id) {
      data.fazendas = data.fazendas.filter((f) => f.id !== id);
      if (data.ativa === id) data.ativa = (data.fazendas[0] || { id: '' }).id;
      write();
    },
    clear() {
      localStorage.clear();
      sessionStorage.clear();
    },
    // Um por fazenda: no mesmo servidor, dois iguais se derrubariam.
    cid: (f) => data.cid.slice(0, 8) + f.id,
    save: write,
  };
})();

// Aviso tocado com o aplicativo fechado: abre na fazenda dele.
const asked = /[?&]fazenda=([0-9a-f]{8})(?:&|$)/.exec(location.search);
if (asked) {
  if (Login.list().some((f) => f.id === asked[1])) Login.use(asked[1]);
  history.replaceState(null, '', location.pathname);
}

const links = new Map(Login.list().map((f) => [f.id, IrrigLink.create({ mqtt, farm: f, cid: Login.cid(f), onChange: () => window.onLinkChange && window.onLinkChange(f.id) })]));
const link = Login.active() && links.get(Login.active().id);
IrrigLink.install(link || { call: () => new Promise(() => {}) }); // sem login não há a quem pedir

// Duas abas com o mesmo identificador se derrubariam sem parar: vale a última aberta.
let otherTab = false;
if (link) {
  Login.save();
  links.forEach((l) => l.connect());
  if (navigator.locks) {
    navigator.locks.request('irrigacao-mqtt', { steal: true }, () => new Promise(() => {})).catch(() => {
      otherTab = true;
      links.forEach((l) => l.stop());
    });
  }
}
