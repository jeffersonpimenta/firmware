// api.js — camada de dados compartilhada entre app.js (gateway) e portal/app.js.
// Vanilla JS, sem dependências, sem módulos. Expõe globais em window.
// Carregado antes de app.js / portal/app.js; mock.js (quando ativo) substitui
// window.fetch antes deste arquivo ser executado.
'use strict';

// O ESP32 atende só 3 conexões: no máximo 2 GETs por vez, sobra 1 para comandos.
const getAborts = new Set();
const getQueue = [];
let getActive = 0;

// Cancela os GETs em curso e na fila (a tela que os pediu já saiu).
function abortGets() {
  getAborts.forEach((a) => a.abort());
}

// Gateway helper — usa a constante API definida pelo app que carrega este arquivo.
// getJson: retorna o JSON parseado diretamente; lança em erro HTTP, de rede ou após `ms` (10 s).
async function getJson(path, ms) {
  const ac = new AbortController();
  getAborts.add(ac);
  if (getActive >= 2) await new Promise((go) => getQueue.push(go));
  else getActive++;
  const t = setTimeout(() => ac.abort(), ms || 10000);
  try {
    if (ac.signal.aborted) throw new Error('cancelado');
    const r = await fetch(API + path, { signal: ac.signal });
    if (!r.ok) throw new Error(r.status);
    return await r.json();
  } finally {
    clearTimeout(t);
    getAborts.delete(ac);
    const next = getQueue.shift(); // passa a vaga adiante
    if (next) next();
    else getActive--;
  }
}

// postJson: retorna { ok, status, body }; lança em erro de rede ou após 15 s.
async function postJson(path, body) {
  const ac = new AbortController();
  const t = setTimeout(() => ac.abort(), 15000);
  try {
    const r = await fetch(API + path, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
      signal: ac.signal,
    });
    const b = await r.json().catch(() => ({}));
    return { ok: r.ok, status: r.status, body: b };
  } finally {
    clearTimeout(t);
  }
}

// O aparelho guarda nomes em bytes e um acento ocupa 2: data-maxb="15" corta enquanto se digita.
const utf8Len = (s) => new TextEncoder().encode(s).length;
function limitBytes(el) {
  const max = +el.dataset.maxb;
  const at = el.selectionStart;
  const tail = el.value.slice(at);
  const head = [...el.value.slice(0, at)]; // por caractere: não parte emoji ao meio
  if (utf8Len(el.value) <= max) return false;
  while (head.length && utf8Len(head.join('') + tail) > max) head.pop();
  const h = head.join('');
  el.value = h + tail;
  el.setSelectionRange(h.length, h.length);
  toast('Limite de tamanho atingido. Cada acento conta como 2 letras.');
  return true;
}
// Na captura, antes de a tela ler o valor. Durante a composição (acentos, teclado do celular) só corta no fim.
document.addEventListener('input', (e) => {
  if (e.target.matches('[data-maxb]') && !e.isComposing && !/^delete/.test(e.inputType)) limitBytes(e.target);
}, true);
document.addEventListener('compositionend', (e) => {
  if (e.target.matches('[data-maxb]') && limitBytes(e.target)) e.target.dispatchEvent(new Event('input', { bubbles: true }));
}, true);

// Seletor de arquivo próprio: o do navegador vem no idioma dele. O <input type="file"> oculto segue a .file-pick-row.
function showPicked(inp) {
  inp.previousElementSibling.firstElementChild.textContent = inp.files[0] ? inp.files[0].name : 'Nenhum arquivo';
}
document.addEventListener('click', (e) => {
  const b = e.target.closest('[data-pick]');
  if (b) document.getElementById(b.dataset.pick).click();
});
document.addEventListener('change', (e) => e.target.type === 'file' && showPicked(e.target));

// Portal helper — recebe URL completa + options (compatível com portal/app.js).
// Retorna { ok, body } para GET e POST.
async function j(url, opts) {
  const r = await fetch(url, opts);
  const t = await r.text();
  let body = {};
  try { body = t ? JSON.parse(t) : {}; } catch (e) {}
  return { ok: r.ok, body };
}

// Helper de fetch bruto — passa opts diretamente, retorna Response nativa.
// Usado por helpers internos que precisam de controle total (download/upload).
function rawFetch(url, opts) {
  return fetch(url, opts);
}
