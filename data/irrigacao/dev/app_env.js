// Carrega o aplicativo inteiro no node, com DOM mínimo e sem rede: a tela é uma string e os botões existem enquanto o
// atributo deles está nela. Usado por test_app_config.js e test_app_extras.js.
'use strict';
const fs = require('fs');
const vm = require('vm');
const load = (p) => fs.readFileSync(p, 'utf-8');

const settle = () => new Promise((r) => setTimeout(r, 20));

function boot(stored, answers, over) {
  const env = { made: [], notices: [], every: [], state: {}, calls: [], posts: [], probes: [], stops: 0, reloads: 0, store: { ...stored } };
  const el = (over) => Object.defineProperties({
    dataset: {}, classList: { add() {}, remove() {}, toggle() {}, contains: () => false }, style: {}, value: '', attributes: [], handlers: {},
    addEventListener(ev, fn) { (this.handlers[ev] = this.handlers[ev] || []).push(fn); },
    setAttribute() {}, removeAttribute() {}, getAttribute: () => null, querySelectorAll: () => [], querySelector: () => null, closest: () => null,
    focus() {}, remove() {}, textContent: '', scrollIntoView() {}, contains: () => false, insertAdjacentHTML() {}, matches: () => false,
  }, Object.getOwnPropertyDescriptors(over || {})); // e não ...over, que perderia o set de innerHTML
  const ids = {};
  const view = el({
    get innerHTML() { return this.html || ''; },
    set innerHTML(h) { this.html = h; this.els = {}; },
    querySelectorAll(sel) {
      const m = /^\[data-([\w-]+)(?:="?(\w+)"?)?\]$/.exec(sel);
      if (!m) return [];
      const found = [...this.html.matchAll(new RegExp(`data-${m[1]}(?:="([^"]*)")?(?=[ >])`, 'g'))].map((x) => x[1] || '');
      return found.filter((v) => !m[2] || v === m[2]).map((v) => (this.els[m[1] + v] = this.els[m[1] + v] || el({ dataset: { [m[1]]: v } })));
    },
    querySelector(sel) { return this.querySelectorAll(sel)[0] || el(); },
  });
  ids.view = view;
  const body = el();
  // A confirmação de ask(): guarda o botão "sim" para o teste apertar.
  const nextBox = el({ querySelector: (s) => (s === '[data-yes]' ? env.yes : el()) });
  const store = {
    getItem: (k) => (k in env.store ? env.store[k] : null), setItem: (k, v) => (env.store[k] = String(v)), clear: () => (env.store = {}),
  };
  const ctx = {
    console, setTimeout: (fn, ms) => (ms > 1000 ? 0 : setTimeout(fn, 0)), clearTimeout, setInterval: (fn) => env.every.push(fn), performance, TextEncoder, TextDecoder, URL, Response,
    AbortController, DOMException, Event, crypto, CSS: { escape: (x) => x }, mqtt: {}, isSecureContext: true, localStorage: store, sessionStorage: { clear() {} },
    SITE: { servidor: 'mqtt.padrao.com', porta: 443, caminho: '/mqtt', tls: true, local: false, versao: 'x' },
    navigator: { userAgent: '', platform: '' }, matchMedia: () => ({ matches: false }), MutationObserver: class { observe() {} },
    location: { search: '', reload: () => env.reloads++ }, addEventListener() {}, history: { replaceState() {} }, fetch: () => Promise.reject(new Error('rede')),
    // <textarea> usado para desfazer o escape de HTML.
    document: { createElement: () => ({ set innerHTML(h) { this.value = h.replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&amp;/g, '&'); } }), getElementById: (id) => (ids[id] = ids[id] || el()), querySelectorAll: () => [], querySelector: () => null, addEventListener() {}, body, hidden: false, activeElement: null },
  };
  Object.assign(ctx, over);
  ctx.window = ctx;
  vm.createContext(ctx);
  const run = (p) => vm.runInContext(load(p), ctx, { filename: p });
  run('../app/mqtt-transport.js');
  Object.assign(ctx.IrrigLink, {
    // env.state[id] troca o que a ligação da fazenda `id` mostra.
    create: ({ farm, cid }) => env.made.push({ id: farm.id, cid }) && ({
      connect() {}, restart() {}, stop: () => env.stops++, isDenied: () => false,
      bare: () => ({ ov: null, zones: [], list: () => null, ...(env.state[farm.id] || {}) }),
      status: () => ({ ready: true, online: true, fresh: true, age: 1, tries: 0, ...(env.state[farm.id] || {}) }),
      call: async (m, r, b) => {
        env.calls.push(m + ' ' + r);
        if (m === 'POST') env.posts.push([r, b]);
        const a = (answers || {})[r.split('?')[0]];
        return { status: 200, body: m === 'POST' ? { ok: true } : a || (r === '/overview' ? {} : []) };
      },
    }),
    probe: async (_, farm) => { env.probes.push(farm); return 'ok'; },
  });
  ['../app/login.js', '../shared/api.js', '../gateway/app.js', '../app/avisos.js', '../app/extras.js', '../app/config.js'].forEach(run);
  env.ctx = ctx;
  env.view = view;
  env.js = (code) => vm.runInContext(code, ctx);
  env.type = (k, v) => { const e = view.querySelector(`[data-f="${k}"]`); e.value = v; e.handlers.input.forEach((f) => f({})); };
  env.tap = async (name) => {
    const e = view.querySelector(`[data-${name}]`);
    env.yes = el();
    e.nextElementSibling = nextBox;
    if (!e.handlers.click) throw new Error('botão não existe: ' + name);
    e.handlers.click.forEach((f) => f({}));
    await settle();
  };
  env.confirm = async () => { env.yes.handlers.click.forEach((f) => f({})); await settle(); };
  env.saved = () => JSON.parse(env.store['irrigacao-app'] || '{}');
  return env;
}
const farm = (o) => ({ id: '00000001', nome: 'Um', servidor: 'mqtt.meu.com', porta: 443, caminho: '/mqtt', tls: true, usuario: 'sitio', senha: 'segredo', ...o });
const stored = (fazendas) => ({ 'irrigacao-app': JSON.stringify({ cid: 'a'.repeat(16), ativa: '00000001', fazendas }) });

module.exports = { boot, farm, stored, settle };
