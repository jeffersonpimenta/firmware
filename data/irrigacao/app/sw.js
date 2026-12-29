// sw.js — guarda só os arquivos públicos do aplicativo, para ele abrir sem internet.
// Dados da fazenda e login nunca passam por aqui: vão por WebSocket.
'use strict';
const VERSION = '@VERSAO@';
const FILES = [/*@ARQUIVOS@*/]; // [caminho, integridade], preenchido na montagem
const CACHE = 'irrigacao-' + VERSION;
const urls = new Set(FILES.map(([p]) => new URL(p, self.registration.scope).href));

// Tudo ou nada: com um arquivo de outra versão no meio, a instalação falha e tenta de novo depois.
self.addEventListener('install', (e) => e.waitUntil(caches.open(CACHE).then((c) => Promise.all(FILES.map(async ([p, integrity]) => {
  const r = await fetch(new Request(p, { cache: 'reload', integrity }));
  if (!r.ok || r.redirected) throw new Error(p);
  await c.put(p, r);
})))));

self.addEventListener('activate', (e) => e.waitUntil(caches.keys().then((ks) =>
  Promise.all(ks.filter((k) => k.startsWith('irrigacao-') && k !== CACHE).map((k) => caches.delete(k))))));

// A página só pede isto ao abrir.
self.addEventListener('message', (e) => e.data === 'trocar' && self.skipWaiting());

self.addEventListener('notificationclick', (e) => {
  e.notification.close();
  const fazenda = (e.notification.data || {}).fazenda;
  e.waitUntil(self.clients.matchAll({ type: 'window', includeUncontrolled: true }).then((cs) => {
    if (!cs[0]) return self.clients.openWindow('./?fazenda=' + fazenda);
    cs[0].postMessage({ fazenda });
    return cs[0].focus();
  }));
});

self.addEventListener('fetch', (e) => {
  if (e.request.method !== 'GET') return;
  const url = new URL(e.request.url);
  url.search = url.hash = '';
  if (e.request.mode === 'navigate') url.pathname = url.pathname.replace(/index\.html$/, '');
  if (!urls.has(url.href)) return;
  e.respondWith(caches.open(CACHE).then((c) => c.match(url.href)).then((r) => r || fetch(e.request)));
});
