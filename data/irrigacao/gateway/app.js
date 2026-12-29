// Irrigação — painel do gateway. Vanilla JS, sem dependências (dispositivo offline).
// Cada tela é uma entrada de SCREENS: load() busca os dados, paint(dados) desenha.
// O núcleo abaixo cuida de navegação, atualização periódica, conexão e mensagens.
'use strict';

var API = '/api/gateway'; // var (não const) para ficar visível como window.API ao api.js
const $ = (id) => document.getElementById(id);
const view = $('view');

// ===== Utilidades =====
// Escapa texto para inserção segura em HTML (nomes de estação vêm do usuário).
function esc(v) {
  return String(v == null ? '' : v)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

// Número seguro (fallback 0 se ausente/NaN).
function num(v) {
  const n = Number(v);
  return Number.isFinite(n) ? n : 0;
}
const arr = (v) => (Array.isArray(v) ? v.filter(Boolean) : []);
const byId = (list, id) => arr(list).find((x) => num(x.id) === num(id));
const p2 = (n) => String(n).padStart(2, '0');
const dec = (v, casas) => num(v).toFixed(casas).replace('.', ',');

function fmtSince(s) {
  s = Math.max(0, Math.floor(num(s)));
  if (s < 60) return 'há ' + s + ' s';
  if (s < 3600) return 'há ' + Math.floor(s / 60) + ' min';
  return 'há ' + Math.floor(s / 3600) + ' h';
}
const fmtVolts = (centiV) => (num(centiV) ? dec(centiV / 100, 2) + ' V' : '—');
const nodeHex = (node) => '!' + (num(node) >>> 0).toString(16).padStart(8, '0');
const fmtCoord = (lat, lon) => dec(lat, 5) + '; ' + dec(lon, 5);
// Contagem regressiva: "9 s", "4:05", "1 h 20 min".
function fmtLeft(s) {
  if (s < 60) return s + ' s';
  if (s < 3600) return Math.floor(s / 60) + ':' + p2(s % 60);
  return Math.floor(s / 3600) + ' h ' + Math.floor((s % 3600) / 60) + ' min';
}

// ===== Relógio do gateway =====
let clockOff = null; // ms entre o relógio do gateway e o do celular; null = gateway sem hora
let tzH = -new Date().getTimezoneOffset() / 60; // fuso do gateway em horas (celular até sabermos)

// POSIX TZ → horas em relação a UTC. No POSIX o sinal é positivo a oeste: `<-03>3` → -3.
function posixHours(tz) {
  const m = /^(?:<[^>]*>|[A-Za-z]+)([+-]?\d+)/.exec(tz || '');
  return m ? -parseInt(m[1], 10) : 0; // sem fuso definido o gateway trabalha em UTC
}
const gmtLabel = (tz) => 'GMT' + (posixHours(tz) >= 0 ? '+' : '') + posixHours(tz);
// Date deslocada para a hora local do gateway: ler sempre com os métodos getUTC*.
const localDate = (utcMs) => new Date(utcMs + tzH * 3600000);
const gwNow = () => localDate(Date.now() + (clockOff || 0));
const hhmm = (d) => p2(d.getUTCHours()) + ':' + p2(d.getUTCMinutes());
const dmy = (d) => p2(d.getUTCDate()) + '/' + p2(d.getUTCMonth() + 1) + '/' + d.getUTCFullYear();
// Registros do gateway já vêm em hora local ("epoch local"): não somar o fuso de novo.
function fmtEpoch(ts) {
  if (!num(ts)) return 'sem relógio';
  const d = new Date(num(ts) * 1000);
  return dmy(d).replace(/\d\d(\d\d)$/, '$1') + ' ' + hhmm(d);
}

function setClock(ov, time) {
  if (ov.farmName != null) $('farmName').textContent = ov.farmName || 'Gateway'; // /time não traz o nome
  if (time && time.tz != null) tzH = posixHours(time.tz);
  if (ov.nowEpoch) {
    const off = num(ov.nowEpoch) * 1000 - Date.now();
    if (clockOff == null || Math.abs(off - clockOff) > 1500) clockOff = off;
  } else clockOff = ov.hasRtc && ov.nowEpoch == null ? 0 : null;
  paintClock();
}
function paintClock() {
  const tb = $('timeBadge');
  tb.classList.toggle('hidden', clockOff == null);
  if (clockOff != null) tb.textContent = hhmm(gwNow());
}

// ===== Núcleo: tela atual, atualização periódica, conexão =====
let cur = {}; // entrada de SCREENS na tela
let curName = '';
let gen = 0; // muda a cada navegação/recarga: resposta de geração antiga é descartada
let data = null; // últimos dados carregados pela tela
let loaded = false;
let loading = false;
let posting = 0;
let formOpen = false;
let pressing = false; // dedo na tela: redesenhar agora faria o toque se perder
let lastDone = 0;
let lastOk = 0;
let netErr = '';
let lastHtml = null;
let skipSame = false;
const cache = {}; // caminho → { at, v }: dados que mudam pouco (nomes, programas)

// GET com cache de `maxAge` ms; em falha usa o último valor bom (ou `fallback`).
async function get(path, fallback, maxAge) {
  const c = cache[path];
  if (c && Date.now() - c.at < maxAge) return c.v;
  try {
    const v = await getJson(path);
    cache[path] = { at: Date.now(), v };
    return v;
  } catch (e) {
    return c ? c.v : fallback;
  }
}

// Seletor que reencontra o elemento focado depois de redesenhar.
function focusKey(root) {
  const a = document.activeElement;
  if (!a || a === root || !root.contains(a)) return '';
  if (a.id) return '#' + a.id;
  const d = [...a.attributes].filter((x) => x.name.startsWith('data-'));
  return d.length ? a.tagName + d.map((x) => `[${x.name}="${CSS.escape(x.value)}"]`).join('') : '';
}
// Troca o conteúdo de `box` sem perder rolagem nem foco.
function swap(box, html) {
  const key = focusKey(box);
  const top = box.scrollTop;
  box.innerHTML = html;
  box.querySelectorAll('.pill,.seg').forEach((b) => b.setAttribute('aria-pressed', b.matches('.active')));
  box.scrollTop = top;
  const f = key && box.querySelector(key);
  if (f) f.focus({ preventScroll: true });
}
// Desenha a tela. Devolve false quando nada mudou (atualização periódica).
function put(html) {
  if (skipSame && html === lastHtml) return false;
  lastHtml = html;
  swap(view, html);
  paintLeft();
  return true;
}

const BTN = 'role="button" tabindex="0"';
// Liga `fn` aos elementos; ignora toques repetidos enquanto a ação anterior não termina.
function bind(el, fn, ev) {
  el.addEventListener(ev || 'click', async (e) => {
    if (el.getAttribute('aria-busy')) return;
    el.setAttribute('aria-busy', 'true');
    try {
      await fn(el, e);
    } finally {
      el.removeAttribute('aria-busy');
    }
  });
}
const on = (sel, fn, ev) => view.querySelectorAll(sel).forEach((el) => bind(el, fn, ev));

function subbar(back, title, fn) {
  $('subbar').classList.toggle('hidden', !title);
  $('subBack').textContent = '‹ ' + back;
  $('subTitle').textContent = title || '';
  $('subBack').onclick = fn;
}

function newGen() {
  gen++;
  abortGets();
  loading = false;
}

function nav(name) {
  const s = SCREENS[name];
  closeStationSheet();
  wfClearTimers();
  newGen();
  cur = s;
  curName = name;
  data = null;
  loaded = formOpen = false;
  document.querySelectorAll('.tab').forEach((t) => {
    const act = t.dataset.tab === (s.sub ? 'mais' : name);
    t.classList.toggle('active', act);
    t.setAttribute('aria-current', act ? 'page' : 'false');
  });
  subbar('Mais', s.sub, () => nav('mais'));
  $('subbar').classList.toggle('wd', !!s.wide);
  view.className = 'view' + (s.wide ? ' wide' : '');
  put('<div class="empty">Carregando…</div>');
  view.scrollTop = 0;
  if (s.load) return refresh();
  loaded = true;
  s.paint();
}
const show = nav;
const showSub = nav;

// Busca os dados da tela e redesenha. force = depois de um comando: descarta a busca em curso.
async function refresh(force) {
  if (force) newGen();
  const g = gen;
  const probe = () => getJson('/overview'); // só confere se o gateway voltou
  const live = loaded && !force;
  const fn = !cur.load || formOpen ? probe : !live ? cur.load : cur.poll || (cur.every ? cur.load : probe);
  loading = true;
  let d;
  let err;
  try {
    d = await fn();
  } catch (e) {
    err = e;
  }
  if (g !== gen) return;
  loading = false;
  lastDone = Date.now();
  if (err) {
    netErr = /^\d+$/.test(err.message) ? 'O gateway respondeu com erro ' + err.message : 'Sem conexão com o gateway';
    if (!loaded) put('<div class="empty">Não foi possível carregar. Tentando de novo…</div>');
  } else {
    netErr = '';
    lastOk = lastDone;
    if (fn === cur.load) {
      data = d;
      loaded = true;
      paint(!live);
    } else if (fn === cur.poll) cur.patch(d);
  }
  paintNet();
}

// O usuário está digitando, com uma lista aberta ou respondendo a uma confirmação?
function editing() {
  const a = document.activeElement;
  return view.querySelector('.ask') || (a && view.contains(a) && a.matches('input,select,textarea'));
}
function paint(force) {
  if (!force && (pressing || posting || editing())) {
    if (cur.patch) cur.patch(data);
    return;
  }
  skipSame = !force;
  try {
    cur.paint(data);
  } finally {
    skipSame = false;
  }
}

function paintNet() {
  $('netbar').classList.toggle('hidden', !netErr);
  document.body.classList.toggle('stale', !!netErr);
  if ($('netMsg').textContent !== netErr) $('netMsg').textContent = netErr;
  $('netAge').textContent = netErr && lastOk ? ' · dados de ' + fmtSince((Date.now() - lastOk) / 1000) : '';
}

function tick() {
  if (document.hidden) return;
  if (clockOff != null) paintClock();
  if (netErr) paintNet();
  else paintLeft();
  pulseTick();
  if (posting || loading) return;
  const wait = netErr || !loaded ? 3000 : formOpen ? 0 : cur.every;
  if (wait && Date.now() - lastDone >= wait) refresh();
}

// ===== Contagem regressiva das zonas abertas =====
const ends = {}; // id da zona → instante (ms) em que fecha; 0 = sem previsão
function paintLeft() {
  view.querySelectorAll('[data-left]').forEach((el) => {
    const s = Math.ceil((ends[el.dataset.left] - Date.now()) / 1000);
    el.textContent = s > 0 ? ' · ' + fmtLeft(s) : '';
  });
}
// Segundos restantes; 0 = aberta sem previsão; -1 = fechada.
function zoneLeft(z, ov) {
  if (z.aberta != null) return z.aberta ? num(z.restanteS) : -1;
  if (!ov || !ov.running || num(ov.runningZoneId) !== num(z.id)) return -1;
  return ov.runningRemainS != null ? num(ov.runningRemainS) : num(ov.runningRemainMin) * 60;
}
function setEnds(zones, ov) {
  zones.forEach((z) => {
    const s = zoneLeft(z, ov);
    const end = s > 0 ? Date.now() + s * 1000 : 0;
    // Diferença de até 2 s é só atraso da resposta: não deixar o número pular.
    if (!end || !ends[z.id] || Math.abs(end - ends[z.id]) > 2000) ends[z.id] = end;
  });
}
const leftHtml = (z) => `<span class="left" data-left="${num(z.id)}"></span>`;

// ===== Mensagens e comandos =====
let toastTimer = null;
function toast(msg, bad) {
  const t = $('toast');
  t.textContent = msg;
  t.className = 'toast show' + (bad ? ' bad' : '');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.className = 'toast'), bad || msg.length > 80 ? 7000 : 3500);
}

// POST com resultado sempre visível. `live` = a tela que pediu ainda está aberta.
async function post(path, body, okMsg) {
  const g = gen;
  let r;
  posting++;
  try {
    r = await postJson(path, body);
  } catch (e) {
    r = { body: { errors: ['sem resposta do gateway. Confira o estado antes de repetir.'] } };
  }
  posting--;
  const b = r.body || {};
  const ok = !!r.ok && b.ok !== false;
  const errors = ok ? [] : arr(b.errors).length ? b.errors : [b.reason || b.error || 'o gateway recusou (' + r.status + ')'];
  // `aviso` só vem do aplicativo: o comando pode ter sido executado, não é uma falha.
  toast(ok ? (typeof okMsg === 'function' ? okMsg(b) : okMsg) : b.aviso || 'Falha: ' + errors.join('; '), !ok);
  if (ok) Object.values(cache).forEach((c) => (c.at = 0)); // algo mudou: reler tudo
  return { ok, errors, live: g === gen };
}
// Comando numa tela de lista: em falha os controles voltam ao valor real.
async function run(path, body, okMsg) {
  const r = await post(path, body, okMsg);
  if (r.live) {
    if (!r.ok) paint(true);
    refresh(true);
  }
  return r;
}

// Confirmação embutida logo abaixo do botão; some sozinha em 20 s.
function ask(btn, text, yes, fn) {
  document.querySelectorAll('.ask').forEach((x) => x.remove());
  const at = btn.closest('[data-askhere]') || btn;
  at.insertAdjacentHTML(
    'afterend',
    `<div class="card redbox ask" role="alertdialog" aria-label="Confirmação">
      <div class="qtext">${esc(text)}</div>
      <div class="btnrow"><button class="btn ghost sm" data-no>Cancelar</button><button class="btn danger sm" data-yes>${esc(yes)}</button></div>
    </div>`
  );
  const box = at.nextElementSibling;
  const no = box.querySelector('[data-no]');
  const close = () => {
    box.remove();
    btn.focus();
  };
  no.onclick = close;
  bind(box.querySelector('[data-yes]'), async () => {
    await fn();
    box.remove();
  });
  no.focus({ preventScroll: true });
  box.scrollIntoView({ block: 'nearest' });
  setTimeout(() => box.querySelector('[aria-busy]') || box.remove(), 20000);
}

// ===== Formulários =====
// Controles declarativos sobre `st`: data-f="campo" (digitação), data-set="campo:valor",
// data-tog="campo", data-has="lista:valor". `campo` aceita caminho ("steps.0.zoneId").
const pill = (attr, label, sel) => `<button type="button" class="pill${sel ? ' active' : ''}" ${attr}>${label}</button>`;
const seg = (attr, label, sel) => `<button type="button" class="seg${sel ? ' active' : ''}" ${attr}>${label}</button>`;
// Explicações dos campos que não são óbvios: um "i" ao lado do nome abre o texto; só um aberto por vez.
const INFO = {
  padrao: 'Quanto a zona fica aberta quando você abre sem escolher um tempo.',
  limite: 'Tempo máximo de cada abertura. Pedido maior, até de um programa, é cortado neste limite. A estação fecha sozinha, mesmo sem sinal do gateway.',
  tipo: 'Válvula latch recebe um pulso para abrir e outro para fechar. Motor/relé fica energizado enquanto está ligado.',
  minOpen: 'A bomba só liga com esse número de zonas abertas. Se ficar abaixo, ela desliga.',
  espera: 'Espera entre a válvula e a bomba, para a bomba nunca empurrar água contra válvula fechada.',
  overlap: 'Tempo em que a zona atual e a próxima ficam abertas juntas.',
  minRun: 'Evita liga e desliga rápido. A última zona pode ficar aberta um pouco mais para completar esse tempo.',
  partidas: 'Protege o motor. Atingido o limite, a próxima irrigação espera.',
  folga: 'Evita que a regra fique ligando e desligando. Ex.: bloqueia abaixo de 2,0; com folga 0,3, só libera em 2,3.',
  acao: 'Bloquear abertura impede novas aberturas, mas não fecha o que já está aberto. Fechar e bloquear faz os dois.',
  semSinal: 'Desliga a bomba se a leitura da boia parar de chegar. Se o valor for menor que o intervalo de contato da estação permite, o sistema usa um prazo maior.',
  contato: 'De quanto em quanto tempo a estação manda notícias. Menor: painel mais atualizado e mais gasto de bateria.',
  critica: 'Abaixo desta tensão a estação fecha as válvulas e não abre outras.',
  sinal: 'SNR é a clareza do sinal; maior é melhor. RSSI é a força; quanto mais perto de zero, mais forte.',
};
let openInfo = '';
const infoBtn = (k) => (k ? `<button type="button" class="ibtn" data-info="${k}" aria-expanded="${openInfo === k}" aria-label="Explicação">i</button>` : '');
const infoTxt = (k) => (k ? `<div class="itxt${openInfo === k ? '' : ' hidden'}" data-infotxt="${k}">${INFO[k]}</div>` : '');
function toggleInfo(k) {
  openInfo = openInfo === k ? '' : k;
  document.querySelectorAll('[data-info]').forEach((b) => b.setAttribute('aria-expanded', String(b.dataset.info === openInfo)));
  document.querySelectorAll('[data-infotxt]').forEach((d) => d.classList.toggle('hidden', d.dataset.infotxt !== openInfo));
}
document.addEventListener('click', (e) => {
  const b = e.target.closest && e.target.closest('[data-info]');
  if (!b) return;
  e.preventDefault(); // dentro de <label>: não leva o foco ao campo
  toggleInfo(b.dataset.info);
});
const field = (label, key, val, attrs, info) =>
  `<label class="fld"><span class="flbl">${label}${infoBtn(info)}</span><input class="finput" data-f="${key}" aria-label="${label}" value="${esc(val)}" ${attrs || ''}></label>${infoTxt(info)}`;
const numAttr = (min, max) => `type="number" min="${min}" max="${max}"`;
const group = (label, inner, cls, info) =>
  `<div class="fld" role="group" aria-label="${label}"><span class="flbl">${label}${infoBtn(info)}</span>${infoTxt(info)}<div class="${cls || 'pills'}">${inner}</div></div>`;
const none = (txt) => `<span class="sub">${txt}</span>`;
const knob = (on) => `<span class="switch${on ? ' on' : ''}"><span class="knob"></span></span>`;
const togRow = (attr, label, on) =>
  `<div class="toggle-row" role="switch" aria-checked="${!!on}" tabindex="0" ${attr}><span class="tlbl">${label}</span>${knob(on)}</div>`;
const switchBtn = (attr, label, on) =>
  `<button class="swbtn" role="switch" aria-checked="${!!on}" aria-label="${label}" ${attr}>${knob(on)}</button>`;
const errBox = (errors) =>
  errors.length ? `<div class="card redbox errs">${errors.map((e) => `<div>${esc(e)}</div>`).join('')}</div>` : '';

function setPath(o, path, v) {
  const ks = path.split('.');
  const last = ks.pop();
  ks.reduce((x, k) => x[k], o)[last] = v;
}

// o: { back, title, st, html(st), check(st) → erros, save(st) → [caminho, corpo, mensagem],
//      del: [rótulo, pergunta, caminho, mensagem], change(campo, st), wire(redesenhar, st) }
function openForm(o) {
  const st = o.st;
  let errors = [];
  newGen();
  formOpen = true;
  view.className = 'view';
  subbar(o.back, o.title, () => nav(curName));
  $('subbar').classList.remove('wd');
  const draw = () => {
    put(
      errBox(errors) +
        o.html(st) +
        '<button class="btn solid big" data-save>Salvar</button>' +
        (o.del ? `<button class="btn dangerline" data-del>${o.del[0]}</button>` : '')
    );
    on('[data-f]', (el) => setPath(st, el.dataset.f, el.value), 'input');
    on('[data-set]', (el) => {
      const [k, v] = el.dataset.set.split(':');
      setPath(st, k, num(v));
      if (o.change) o.change(k, st);
      draw();
    });
    on('[data-tog]', (el) => {
      st[el.dataset.tog] = !st[el.dataset.tog];
      draw();
    });
    on('[data-has]', (el) => {
      const [k, v] = el.dataset.has.split(':');
      const i = st[k].indexOf(num(v));
      if (i >= 0) st[k].splice(i, 1);
      else st[k].push(num(v));
      draw();
    });
    on('[data-save]', () => {
      const e = o.check ? o.check(st) : [];
      if (!e.length) return send(o.save(st));
      toast(e[0], true);
      fail(e);
    });
    on('[data-del]', (el) => ask(el, o.del[1], o.del[5] || 'Excluir', () => send([o.del[2], o.del[4] || { id: num(st.id) }, o.del[3]])));
    if (o.wire) o.wire(draw, st);
  };
  const fail = (e) => {
    errors = e;
    draw();
    view.scrollTop = 0;
  };
  const send = async (args) => {
    const r = await post(...args);
    if (!r.live) return;
    if (r.ok) nav(curName);
    else fail(r.errors);
  };
  draw();
  view.scrollTop = 0;
}
// Menor id livre em 1..255 (o gateway exige id em zonas, programas e intertravamentos novos).
function nextId(list) {
  const used = new Set(arr(list).map((r) => num(r.id)));
  for (let i = 1; i <= 255; i++) if (!used.has(i)) return i;
  return 0;
}

// ===== Nomes (devolvem HTML já escapado) =====
const TIPO_LABEL = ['Válvula latch', 'Motor/relé'];
const stationByNode = (list, node) => arr(list).find((x) => num(x.node) === num(node));
function stationName(stations, node) {
  const s = stationByNode(stations, node);
  return s && s.name ? esc(s.name) : nodeHex(node);
}
// Nó 0 = alerta ou registro do próprio gateway.
const placeName = (stations, node, self) => (!num(node) || num(node) === num(self) ? 'Gateway' : stationName(stations, node));
function zoneName(zones, id) {
  const z = byId(zones, id);
  return z && z.name ? esc(z.name) : 'zona ' + num(id);
}
// Estações mais o próprio gateway, quando ele tem sensores: as regras também aceitam os dele.
const withSensorOwners = (stations, sensors) =>
  arr(stations).concat(arr(sensors).filter((s) => !stationByNode(stations, s.node)).map((s) => ({ node: s.node, name: s.nome })));
function stationSensors(sensors, node) {
  const s = stationByNode(sensors, node);
  return s ? arr(s.sensores) : [];
}
function sensorName(sensors, node, idx) {
  const s = stationSensors(sensors, node).find((y) => num(y.idx) === num(idx));
  return s && s.nome ? esc(s.nome) : 'Sensor ' + (num(idx) + 1);
}
const outName = (z) => TIPO_LABEL[num(z.tipo) ? 1 : 0] + ' ' + (num(z.index) + 1);
// O que cada placa tem ligado a pinos. null = a estação ainda não mandou a configuração.
function hardware(stations, ov, node) {
  const h = num(node) === num(ov.selfNode) ? ov.self : stationByNode(stations, node);
  return h && arr(h.outputs).length + num(h.inputMask) + num(h.sensorMask) ? h : null;
}
const maskCount = (m) => [0, 1, 2, 3].filter((i) => (num(m) >> i) & 1).length;
function hardwareTxt(h) {
  if (!h) return 'A estação ainda não informou o que a placa tem.';
  const n = (count, one, many) => (count ? [`${count} ${count > 1 ? many : one}`] : []);
  const outs = (tipo) => arr(h.outputs).filter((o) => num(o.tipo) === tipo).length;
  return [
    ...n(outs(0), 'válvula latch', 'válvulas latch'), ...n(outs(1), 'motor/relé', 'motores/relés'),
    ...n(maskCount(h.inputMask), 'entrada', 'entradas'), ...n(maskCount(h.sensorMask), 'sensor', 'sensores'),
  ].join(' · ');
}
const zoneMeta = (z, stations, self) => placeName(stations, z.node, self) + ' · ' + outName(z);
const stationPills = (stations, key, sel) =>
  arr(stations).map((s) => pill(`data-set="${key}:${num(s.node)}"`, s.name ? esc(s.name) : nodeHex(s.node), num(s.node) === num(sel))).join('') ||
  none('Nenhuma estação. Pareie uma antes.');
const zonePills = (zones, attr, isSel) =>
  arr(zones).map((z) => pill(`${attr}:${num(z.id)}"`, zoneName(zones, z.id), isSel(num(z.id)))).join('') || none('Nenhuma zona configurada.');

const zoneMinutes = (z) => Math.min(120, Math.max(1, num(z.padraoMin) || num(z.maxMin)));
const openZone = (z) =>
  run('/command', { kind: 'open', zoneId: num(z.id), durationS: zoneMinutes(z) * 60 }, `Comando de abrir enviado: ${z.name || 'zona ' + z.id}.`);
const closeZone = (z) =>
  run('/command', { kind: 'close', zoneId: num(z.id) }, `Comando de fechar enviado: ${z.name || 'zona ' + z.id}.`);
const wireZoneButtons = () => {
  on('[data-zopen]', (b) => openZone(byId(data.zones, b.dataset.zopen)));
  on('[data-zclose]', (b) => closeZone(byId(data.zones, b.dataset.zclose)));
};

// ===== Visão Geral =====
// AlertType (StationMonitor.h) → [mensagem, classe de cor do ponto].
const ALERT_INFO = {
  1: ['Bateria em aviso', 'amber'],
  2: ['Bateria crítica', 'red'],
  3: ['Hibernação por bateria', 'red'],
  4: ['Bateria recuperada', 'green'],
  5: ['Estação silenciosa', 'red'],
  6: ['Estação voltou ao ar', 'green'],
  7: ['Reinícios anormais', 'amber'],
  9: ['Configuração alterada na estação e adotada aqui', 'amber'],
  10: ['Boia sem sinal — bomba desligada', 'red'],
  12: ['Alteração não foi salva', 'red', 'Memória cheia ou com defeito. Some se o gateway reiniciar'],
};
// Alerta 8 (comando): arg = zona | motivo da recusa << 8 (IrrigationProtocol.h); sem motivo = ninguém respondeu.
function commandAlert(arg, zones) {
  const z = byId(zones, arg & 255);
  const where = z ? `: ${zoneName(zones, z.id)}` : '';
  const reason = (arg >> 8) & 255;
  if (!reason) return [`Comando sem confirmação${where}`, 'red'];
  const why = { 1: 'bateria baixa', 3: 'a estação não tem essa saída', 7: 'estação em modo seguro', 12: 'bloqueado por intertravamento' }[reason];
  return [`Comando recusado${where}${why ? ` (${why})` : ''}`, 'red'];
}
// Alerta 11 (grupo hidráulico): arg = código | zona << 8 | grupo << 16 (HydraulicGroupEngine::AlertCode).
function groupAlert(arg, zones, groups) {
  const code = arg & 255;
  const zid = (arg >> 8) & 255;
  const gid = (arg >> 16) & 255;
  const g = byId(groups, gid) || {};
  const z = zid ? zoneName(zones, zid) : 'uma zona';
  const pump = zid && num(g.bombaZoneId) === zid; // a própria bomba também recebe comandos e pode falhar
  const info = {
    3: [`Não abriu: ${z}. A zona atual continua aberta`, 'amber'],
    4: [pump ? `A bomba não ligou: ${z}` : `Não abriu: ${z}. Bomba desligada`, 'red'],
    5: [pump ? `A bomba não desligou: ${z}. Pode continuar ligada` : `Não fechou: ${z}. Pode continuar aberta`, 'red'],
    6: ['Bomba desligada: as válvulas não fecharam', 'red'],
    7: ['Rega adiada: limite de partidas da bomba por hora', 'amber'],
    8: ['Rega adiada: menos zonas abertas que o mínimo', 'amber'],
    9: ['Bomba desligada: poucas válvulas abertas. Uma estação pode ter reiniciado', 'red'],
  }[code] || ['Problema no grupo hidráulico', 'amber'];
  return [...info, groupName(groups, gid)];
}

// Minutos até o próximo disparo; `now` já na hora local do gateway (ler com getUTC*).
// mask bit0=dom..bit6=sáb. Infinity se nunca.
function nextFireMinutes(mask, startMin, now) {
  const nowMin = now.getUTCHours() * 60 + now.getUTCMinutes();
  for (let d = 0; d < 8; d++) {
    if (!(num(mask) & (1 << (now.getUTCDay() + d) % 7))) continue;
    if (d === 0 && startMin <= nowMin) continue; // já passou hoje
    return d * 1440 + startMin - nowMin;
  }
  return Infinity;
}

async function loadOverview() {
  const [ov, alerts, zones, stations, programs, time] = await Promise.all([
    getJson('/overview'),
    getJson('/alerts'),
    getJson('/zones'),
    get('/stations', [], 30000),
    get('/programs', [], 30000),
    get('/time', null, 600000),
  ]);
  const groups = arr(alerts).some((a) => num(a.type) === 11) ? await get('/groups', [], 60000) : [];
  return { ov: ov || {}, alerts: arr(alerts), zones: arr(zones), stations, programs, time, groups };
}

function paintOverview({ ov, alerts, zones, stations, programs, time, groups }) {
  setClock(ov, time);
  setEnds(zones, ov);
  const open = zones.filter((z) => zoneLeft(z, ov) >= 0);
  const alertN = num(ov.alertCount);
  const running = open.length > 1 ? open.length + ' zonas' : open.length ? zoneName(zones, open[0].id) : '—';
  let html = `<div class="row3">
      <div class="card stat"><div class="lbl">Estações</div><div class="val">${num(ov.stationCount)}</div></div>
      <div class="card stat"><div class="lbl">Abertas</div><div class="val">${running}</div></div>
      <div class="card stat"><div class="lbl">Alertas</div><div class="val${alertN ? ' warn' : ''}">${alertN}</div></div>
    </div>`;

  if (open.length) {
    html += `<div class="card greenbox exec">
      <div class="lbl green">Aberto agora</div>
      ${open.map((z) => `<div class="exec-row"><span class="big">${zoneName(zones, z.id)}${leftHtml(z)}</span>
        <button class="btn ghost sm" data-zclose="${num(z.id)}">Fechar</button></div>`).join('')}
      ${open.every((z) => zoneLeft(z, ov) > 0) ? '<div class="asub">Fecha sozinha ao fim do tempo.</div>' : ''}
    </div>`;
  }
  html += `<button class="btn big ${open.length ? 'danger' : 'ghost'}" data-closeall>Fechar tudo</button>`;

  if (ov.pairingPending) {
    html += `<div class="card amberbox pair-goto" data-goto ${BTN}>
      <div class="pair-body">
        <span class="pair-title">${approved && approved === num(ov.pairingNodeId) ? 'Pareando…' : 'Pareamento pendente'}</span>
        <span class="sub">${nodeHex(ov.pairingNodeId)} · expira em ${num(ov.pairingSecondsLeft)} s</span>
      </div>
      <span class="chev">›</span>
    </div>`;
  }
  if (!ov.hasRtc) {
    html += '<div class="card amberbox"><b>Sem relógio.</b> Os programas não rodam; o acionamento pelas entradas continua funcionando.</div>';
  }

  if (alerts.length) {
    html += `<section><div class="sec-hdr"><h2>Alertas</h2><span class="sub">${alerts.length} não reconhecido${alerts.length > 1 ? 's' : ''}</span></div>
      <div class="list">${alerts.map((a, i) => {
        const info = num(a.type) === 11 ? groupAlert(num(a.arg), zones, groups)
          : num(a.type) === 8 ? commandAlert(num(a.arg), zones) : ALERT_INFO[num(a.type)] || ['Alerta', 'amber'];
        return `<div class="list-row">
          <span class="dot ${info[1]}"></span>
          <div class="ainfo"><div class="amsg">${info[0]}</div><div class="asub">${info[2] || placeName(stations, a.node, ov.selfNode)} · ${fmtSince(a.ageS)}</div></div>
          <button class="btn ghost sm" data-ack="${i}">Reconhecer</button>
        </div>`;
      }).join('')}</div></section>`;
  }

  if (clockOff != null) {
    const now = gwNow();
    const nowMin = now.getUTCHours() * 60 + now.getUTCMinutes();
    const ups = arr(programs)
      .filter((p) => p.enabled)
      .map((p) => ({ p, inMin: nextFireMinutes(p.daysMask, num(p.startMinute), now) }))
      .filter((x) => Number.isFinite(x.inMin))
      .sort((a, b) => a.inMin - b.inMin)
      .slice(0, 3);
    if (ups.length) {
      html += `<section><div class="sec-hdr"><h2>Próximas execuções</h2></div>
        <div class="list">${ups.map(({ p, inMin }) => {
          const d = Math.floor((nowMin + inMin) / 1440);
          return `<div class="list-row list-row-up">
            <span class="up-time">${minToTime(p.startMinute)}</span>
            <div class="up-info"><div class="amsg">${['Hoje', 'Amanhã'][d] || DIAS_LONGO[(now.getUTCDay() + d) % 7]}</div><div class="asub">${seqText(p.steps, zones)}</div></div>
          </div>`;
        }).join('')}</div></section>`;
    }
  }

  if (!put(html)) return;
  on('[data-goto]', () => nav('stations'));
  wireZoneButtons();
  on('[data-closeall]', (b) =>
    ask(b, 'Fechar todas as válvulas e desligar todas as saídas agora? O programa em andamento também para.', 'Fechar tudo', () =>
      run('/command', { kind: 'close_all' }, (r) =>
        num(r.sent) ? `Comando de fechar enviado para ${num(r.sent)} ${num(r.sent) > 1 ? 'zonas' : 'zona'}.` : 'Nenhuma zona estava aberta.')));
  // Reconhece só o alerta tocado: devolve a identidade dele (node+type+arg+atMs).
  on('[data-ack]', (b) => {
    const a = alerts[num(b.dataset.ack)];
    return run('/command', { kind: 'ack', node: num(a.node), type: num(a.type), arg: num(a.arg), atMs: num(a.atMs) }, 'Alerta reconhecido.');
  });
}

// ===== Estações =====
// Estado do sync → [classe de cor, rótulo].
function stationSyncLabel(sync) {
  return { sincronizada: ['green', 'Sincronizada'], pendente: ['amber', 'Pendente'] }[sync] || ['red', 'Inalcançável'];
}
const heardTxt = (s) => (s.heard === false ? 'nunca ouvida' : fmtSince(s.secsSinceHeard));
const snrTxt = (s) => (s.heard === false || s.snrQuarterDb == null ? '—' : dec(s.snrQuarterDb / 4, 1) + ' dB');
const rssiTxt = (s) => (s.heard === false || s.rssiDbm == null ? '—' : num(s.rssiDbm) + ' dBm');

function stationChips(s) {
  const p = [];
  const f = num(s.flags);
  if (f & 2) p.push(['red', 'Modo seguro']);
  if (f & 4) p.push(['amber', 'Hibernando']);
  const vb = num(s.vbatCentiV);
  if (vb && vb < (num(s.vbatCriticaCentiV) || 1180)) p.push(['red', 'Bateria crítica']);
  else if (vb && vb < (num(s.vbatAvisoCentiV) || 1220)) p.push(['amber', 'Bateria em aviso']);
  if (s.heard !== false && s.snrQuarterDb != null && num(s.snrQuarterDb) / 4 < 3) p.push(['amber', 'Sinal fraco']);
  return p.map(([c, t]) => `<span class="chip ${c}">${t}</span>`).join('');
}

async function loadStations() {
  const [list, ov] = await Promise.all([getJson('/stations'), getJson('/overview')]);
  return { list: arr(list), ov: ov || {} };
}

// Aprovado aqui, mas a chave só vai quando a estação pergunta de novo (a cada 10 s): a tela mostra essa espera.
// O pedido some antes do prazo só quando a chave foi entregue; a lista de estações pode chegar um instante depois.
let approved = 0;
let approvedLeft = 0; // último prazo lido, em s
function pairingStep(ov) {
  if (!approved) return '';
  if (ov.pairingPending && num(ov.pairingNodeId) === approved) {
    approvedLeft = num(ov.pairingSecondsLeft);
    return 'wait';
  }
  if (approvedLeft > 5) toast(`Estação ${nodeHex(approved)} pareada.`);
  else toast('A estação não respondeu a tempo. Inicie o pareamento nela de novo.', true);
  approved = 0;
  return '';
}
async function approvePairing(node) {
  approved = node;
  paint(true);
  const r = await run('/command', { kind: 'approve_pairing', node }, 'Aprovado. Esperando a estação.');
  if (r.ok) return;
  approved = 0;
  if (r.live) paint(true);
}

function paintStations({ list, ov }) {
  let html = '';
  if (pairingStep(ov)) {
    html = `<div class="card greenbox full" role="status">
      <div class="pairhdr"><div class="name">Pareando…</div><div class="pairsec">${num(ov.pairingSecondsLeft)} s</div></div>
      <div class="sub">${nodeHex(approved)} aprovado. A estação recebe a chave na próxima vez que chamar, em geral em 10 s. A lista atualiza sozinha.</div>
    </div>`;
  } else if (ov.pairingPending) {
    html = `<div class="card pairbox full">
      <div class="pairhdr"><div class="pairtitle">Nó novo detectado</div><div class="pairsec">${num(ov.pairingSecondsLeft)} s</div></div>
      <div class="pairsub">${nodeHex(ov.pairingNodeId)} quer entrar na rede</div>
      <button class="btn solid big" data-pair>Aprovar pareamento</button>
    </div>`;
  }
  const removed = arr(ov.removedUnconfirmed);
  if (removed.length) {
    html += `<div class="card full"><div class="name">Removidas sem confirmar a saída</div>
      <div class="sub">${removed.map(nodeHex).join(', ')} · ainda têm a configuração e a chave da rede. O gateway repete o pedido até elas confirmarem.</div></div>`;
  }
  html += list.map((s) => {
    const [cls, txt] = stationSyncLabel(s.sync);
    const chips = stationChips(s);
    return `<div class="card station" data-node="${num(s.node)}" ${BTN}>
      <div class="st-main">
        <div class="st-name-row"><span class="name">${stationName(list, s.node)}</span><span class="chip ${cls}">${txt}</span></div>
        <div class="sub">${nodeHex(s.node)} · ${heardTxt(s)}</div>
        ${chips ? `<div class="chips">${chips}</div>` : ''}
      </div>
      <span class="chev">›</span>
    </div>`;
  }).join('') || '<div class="empty">Nenhuma estação registrada.</div>';

  if (put(html)) {
    on('[data-pair]', () => approvePairing(num(ov.pairingNodeId)));
    on('.card.station', (el) => openStationSheet(num(el.dataset.node)));
  }
  // Ficha aberta em leitura acompanha os dados novos; em edição, o que foi digitado fica.
  if (sheet && !sheet.draft) {
    const s = stationByNode(list, sheet.s.node);
    if (s) {
      sheet.s = s;
      drawSheet();
    } else closeStationSheet();
  }
}

// ===== Ficha da estação =====
let sheet = null; // { s, audit, out, draft, errors, html, from }
// Teste de pulso em curso. Guarda o nó: não aparece na ficha de outra estação.
let pulse = null; // { node, out, state: 'send'|'open'|'end'|'err', end, msg }

function openStationSheet(node) {
  const s = stationByNode(data.list, node);
  if (!s) return;
  const me = (sheet = { s, audit: null, out: 0, draft: null, errors: [], html: '', from: document.activeElement });
  drawSheet();
  getJson('/audit?fmt=json&n=500', 25000)
    .then((a) => arr(a).filter((r) => num(r.node) === num(node)).slice(0, 8), () => false)
    .then((a) => {
      me.audit = a;
      if (sheet === me && !me.draft) drawSheet();
    });
}

const behindSheet = (off) => document.querySelectorAll('.top,.subbar,.view,.tabs').forEach((el) => (el.inert = off));
function closeStationSheet() {
  if (!sheet) return;
  const node = sheet.s.node;
  sheet = null;
  $('stSheet').remove();
  behindSheet(false);
  const card = view.querySelector(`[data-node="${num(node)}"]`);
  if (card) card.focus({ preventScroll: true });
}

const outputLabel = (o) => esc(o.label || outName(o));

function pulseBlock(s) {
  const outs = arr(s.outputs);
  if (!outs.length) return '';
  const pu = pulse && pulse.node === num(s.node) ? pulse : {};
  const busy = pu.state === 'send' || pu.state === 'open';
  const sel = busy ? pu.out : sheet.out;
  const msg = {
    send: '<div class="pulse-state">Enviando comando…</div>',
    open: '<div class="pulse-state open">Pulso enviado · fecha em <b id="pulseLeft"></b></div>',
    end: '<div class="pulse-state">O tempo do pulso acabou. Confira na válvula se ela abriu e fechou.</div>',
    err: `<div class="pulse-state err">Falha: ${esc(pu.msg)}</div>`,
  }[pu.state] || '';
  return `<div class="ml-wrap">
      <div class="sg-lbl">Teste de pulso</div>
      <div class="oput-row">${outs.map((o, i) => `<button class="pill${i === sel ? ' active' : ''}" data-out="${i}"${busy ? ' disabled' : ''}>${outputLabel(o)}</button>`).join('')}</div>
      <div role="status">${msg}</div>
      ${busy ? '' : '<button class="btn outline big" id="stPulse">Abrir por 10 s</button>'}
    </div>`;
}

function sheetView(s) {
  const [cls, txt] = stationSyncLabel(s.sync);
  const lat = num(s.lat);
  const lon = num(s.lon);
  const box = (l, v) => `<div class="sg-box"><div class="sg-lbl">${l}</div><div class="sg-val">${v}</div></div>`;
  const kv = (k, v) => `<div class="sg-kv-row"><span class="sg-k">${k}</span><span class="sg-v">${v}</span></div>`;
  const log = sheet.audit === null ? 'Carregando…' : !sheet.audit ? 'Não foi possível carregar os eventos.' : 'Sem eventos.';
  return `
    <div class="sheet-hdr">
      <div class="sheet-hmain">
        <h2 class="sheet-title">${stationName([s], s.node)}</h2>
        <div class="sheet-sub">${nodeHex(s.node)} · ${s.heard === false ? '' : 'último contato '}${heardTxt(s)}</div>
        <div class="sheet-sync ${cls}">${txt}</div>
      </div>
      <button class="btn ghost sm" id="stEdit">Editar</button>
    </div>
    <div class="sheet-grid">
      ${box('Bateria', fmtVolts(s.vbatCentiV))}${box('Painel solar', fmtVolts(s.vpanelCentiV))}
      ${box('Sinal (SNR)', snrTxt(s))}${box('Potência (RSSI)', rssiTxt(s))}
    </div>
    <div class="sg-kv-list">
      ${kv('Placa', hardwareTxt(hardware([s], {}, s.node)))}
      ${kv('Coordenadas', lat || lon ? fmtCoord(lat / 1e5, lon / 1e5) : '—')}
      ${kv('Contato', num(s.hbMinutes) ? 'a cada ' + num(s.hbMinutes) + ' min' : '—')}
      ${kv('Limites de bateria', num(s.vbatAvisoCentiV) ? `aviso ${fmtVolts(s.vbatAvisoCentiV)} · crítica ${fmtVolts(s.vbatCriticaCentiV)}` : '—')}
      ${kv('Reinícios', num(s.rebootCount))}
    </div>
    ${pulseBlock(s)}
    <div class="ml-wrap">
      <div class="sg-lbl">Últimos eventos desta estação</div>
      <div class="ml-list">${arr(sheet.audit).map((a) => `<div class="ml-row"><span class="ml-ts">${fmtEpoch(a.ts)}</span><span class="ml-ac">${ACOES_LABEL[num(a.acao)] || 'ação ' + num(a.acao)}</span></div>`).join('') || `<div class="ml-empty">${log}</div>`}</div>
    </div>
    <button class="btn solid big" id="stClose">Fechar</button>`;
}

function sheetEdit(s) {
  const d = sheet.draft;
  return `
    <h2 class="sheet-title">Editar ${stationName([s], s.node)}</h2>
    <div class="sheet-sub">${nodeHex(s.node)}</div>
    ${errBox(sheet.errors)}
    <div class="card form sheet-form">
      ${field('Nome', 'name', d.name, 'data-maxb="15" id="edNome"')}
      ${field('Contato a cada (min)', 'hb', d.hb, numAttr(1, 1440), 'contato')}
      <div class="frow">${field('Bateria: aviso (V)', 'aviso', d.aviso, 'type="number" step="0.01"')}${field('Bateria: crítica (V)', 'critica', d.critica, 'type="number" step="0.01"', 'critica')}</div>
      <div class="frow">${field('Latitude', 'lat', d.lat, 'type="number" step="0.00001"')}${field('Longitude', 'lon', d.lon, 'type="number" step="0.00001"')}</div>
    </div>
    <div class="sheet-actions-grid">
      <button class="btn ghost sm" id="stEditCancel">Cancelar</button>
      <button class="btn solid sm" id="stEditSave">Salvar</button>
    </div>
    <button class="btn dangerline" id="stDelReq">Remover estação</button>`;
}

function drawSheet() {
  const s = sheet.s;
  let root = $('stSheet');
  if (!root) {
    document.body.insertAdjacentHTML('beforeend', '<div class="sheet-backdrop" id="stSheet"><div class="sheet" role="dialog" aria-modal="true" aria-label="Detalhe da estação" tabindex="-1"></div></div>');
    root = $('stSheet');
    root.addEventListener('click', (e) => e.target === root && !sheet.draft && closeStationSheet());
    behindSheet(true);
    root.firstElementChild.focus();
  }
  const html = sheet.draft ? sheetEdit(s) : sheetView(s);
  if (html === sheet.html) return;
  sheet.html = html;
  const box = root.firstElementChild;
  swap(box, html);
  const tap = (id, fn) => $(id) && bind($(id), fn);
  tap('stClose', closeStationSheet);
  tap('stEdit', () => {
    sheet.draft = {
      name: s.name || '',
      hb: num(s.hbMinutes) || 10,
      aviso: ((num(s.vbatAvisoCentiV) || 1220) / 100).toFixed(2),
      critica: ((num(s.vbatCriticaCentiV) || 1180) / 100).toFixed(2),
      lat: (num(s.lat) / 1e5).toFixed(5),
      lon: (num(s.lon) / 1e5).toFixed(5),
    };
    sheet.orig = { ...sheet.draft };
    sheet.errors = [];
    drawSheet();
    box.scrollTop = 0;
  });
  tap('stEditCancel', () => {
    sheet.draft = null;
    drawSheet();
  });
  tap('stEditSave', saveStation);
  tap('stDelReq', (b) => ask(b, 'Remover esta estação? Ela volta à configuração de fábrica e terá de ser pareada de novo.', 'Remover', removeStation));
  tap('stPulse', runPulse);
  box.querySelectorAll('[data-f]').forEach((el) => (el.oninput = () => (sheet.draft[el.dataset.f] = el.value)));
  box.querySelectorAll('[data-out]').forEach((el) => (el.onclick = () => {
    sheet.out = num(el.dataset.out);
    drawSheet();
  }));
  pulseTick();
}

function sheetFail(me, errors) {
  if (sheet !== me) return;
  me.errors = errors;
  drawSheet();
  $('stSheet').firstElementChild.scrollTop = 0;
}

async function saveStation() {
  const me = sheet;
  const d = me.draft;
  // Só o nome mudou: não reenvia a configuração, que uma estação recém-pareada ainda nem aceita.
  const nameOnly = Object.keys(d).every((k) => k === 'name' || d[k] === me.orig[k]);
  // O gateway só lê inteiros: volts→centésimos, graus→×1e7.
  const r = await post('/stations/config', {
    node: num(me.s.node),
    name: d.name.trim(),
    ...(nameOnly ? {} : {
      hbMinutes: num(d.hb),
      vbatAvisoCentiV: Math.round(num(d.aviso) * 100),
      vbatCriticaCentiV: Math.round(num(d.critica) * 100),
      latE7: Math.round(num(d.lat) * 1e7),
      lonE7: Math.round(num(d.lon) * 1e7),
    }),
  }, nameOnly ? 'Nome salvo.' : 'Configuração salva. A estação recebe no próximo contato.');
  if (!r.ok) return sheetFail(me, r.errors);
  me.draft = null;
  if (sheet !== me) return;
  me.s = { ...me.s, name: d.name.trim() };
  drawSheet();
  refresh(true);
}

async function removeStation() {
  const me = sheet;
  const r = await post('/stations/delete', { node: num(me.s.node) }, 'Estação removida.');
  if (!r.ok) return sheetFail(me, r.errors);
  if (sheet !== me) return;
  closeStationSheet();
  refresh(true);
}

async function runPulse() {
  const node = num(sheet.s.node);
  const o = arr(sheet.s.outputs)[sheet.out];
  const me = (pulse = { node, out: sheet.out, state: 'send' });
  const redraw = () => sheet && !sheet.draft && num(sheet.s.node) === node && drawSheet();
  redraw();
  const r = await post('/stations/pulse', { node, tipo: num(o.tipo), index: num(o.index), durationS: 10 }, 'Pulso de 10 s enviado.');
  me.state = r.ok ? 'open' : 'err';
  me.msg = r.errors.join('; ');
  me.end = Date.now() + 10000;
  redraw();
}
function pulseTick() {
  if (!pulse || pulse.state !== 'open') return;
  const s = Math.ceil((pulse.end - Date.now()) / 1000);
  if (s <= 0) {
    pulse.state = 'end';
    if (sheet && !sheet.draft) drawSheet();
  } else if ($('pulseLeft')) $('pulseLeft').textContent = s + ' s';
}

// ===== Zonas =====
async function loadZones() {
  const zones = arr(await getJson('/zones'));
  const [stations, weather, ov] = await Promise.all([
    get('/stations', [], 30000),
    get('/weather', null, 60000),
    // Sem `aberta` nas zonas (firmware antigo) o estado vem do /overview.
    get('/overview', {}, zones.some((z) => z.aberta != null) ? 30000 : 0),
  ]);
  return { zones, stations, weather, ov: ov || {} };
}

// As regras só agem com a meteorologia ligada e a localização definida.
const wxPlace = (w) => !!(num(w.lat) || num(w.lon));
const wxOn = (w) => !!w && !!w.enabled && wxPlace(w);
// id → mensagem das regras de meteorologia que estão suspendendo a rega agora.
function suppressed(weather, key) {
  const map = {};
  arr(wxOn(weather) && weather.rules).filter((r) => r.triggered).forEach((r) => {
    arr(r[key]).forEach((id) => (map[id] = map[id] || r.mensagem || r.nome || 'regra ativa'));
  });
  return map;
}
const supHtml = (msg) => (msg ? `<div class="gi-supress">Suspensa pela meteorologia · ${esc(msg)}</div>` : '');

function zoneCard(z, d, sup) {
  const id = num(z.id);
  const open = zoneLeft(z, d.ov) >= 0;
  const [abrir, fechar] = num(z.tipo) ? ['Ligar', 'Desligar'] : ['Abrir', 'Fechar'];
  return `<div class="card zone${open ? ' open' : ''}">
    <div class="zname-row">
      <div class="zinfo"><div class="name">${zoneName(d.zones, id)}</div><div class="sub">${zoneMeta(z, d.stations, num(d.ov.selfNode))}</div></div>
      ${sup ? `<button class="btn ghost sm" data-zedit="${id}">Editar</button>` : ''}
    </div>
    <div class="z-actions">
      ${open ? `<div class="z-running">${num(z.tipo) ? 'Ligada' : 'Aberta'}${leftHtml(z)}</div>` : `<button class="btn outline sm" data-zopen="${id}">${abrir} ${zoneMinutes(z)} min</button>`}
      <button class="btn ${open ? 'solid' : 'ghost'} sm" data-zclose="${id}">${fechar}</button>
    </div>
    ${sup ? supHtml(sup[id]) : ''}
  </div>`;
}

function paintZones(d) {
  setEnds(d.zones, d.ov);
  const sup = suppressed(d.weather, 'zonaIds');
  const cards = d.zones.map((z) => zoneCard(z, d, sup)).join('');
  if (!put('<button class="btn dashed" data-znew>+ Nova zona</button>' + (cards || '<div class="empty">Nenhuma zona configurada.</div>'))) return;
  on('[data-znew]', () => zoneForm(null));
  on('[data-zedit]', (b) => zoneForm(byId(data.zones, b.dataset.zedit)));
  wireZoneButtons();
}

function zoneForm(z) {
  const self = num(data.ov.selfNode);
  // O próprio gateway no topo: irriga sem depender de estação (motor na placa do gateway).
  const targets = (self ? [{ node: self, name: 'Gateway (local)' }] : []).concat(arr(data.stations));
  // Sem a configuração da estação, oferece 1 e 2 e quem decide é ela.
  const unknown = [0, 1].flatMap((tipo) => [0, 1].map((index) => ({ tipo, index })));
  const outsOf = (st) => arr((hardware(data.stations, data.ov, st.node) || { outputs: unknown }).outputs);
  const at = (list, o) => list.find((x) => num(x.tipo) === num(o.tipo) && num(x.index) === num(o.index));
  const users = (o) => data.zones.filter((x) => num(x.id) !== num(z && z.id) && num(x.node) === num(o.node) && at([x], o));
  // Primeira saída livre da placa, de preferência do tipo já escolhido.
  const pickOutput = (st) => {
    const outs = outsOf(st);
    const free = outs.filter((o) => !users({ node: st.node, ...o }).length);
    const same = (l) => l.find((o) => num(o.tipo) === num(st.tipo));
    const o = same(free) || same(outs) || free[0] || outs[0];
    if (o) Object.assign(st, { tipo: num(o.tipo), index: num(o.index) });
    return st;
  };
  openForm({
    back: 'Zonas',
    title: z ? 'Editar zona' : 'Nova zona',
    st: z
      ? { ...z }
      : pickOutput({ id: nextId(data.zones), name: '', node: num((targets[1] || targets[0] || {}).node), tipo: 0, index: 0, maxMin: 30, padraoMin: 15 }),
    change: (k, st) => {
      if (k === 'node' || k === 'tipo') pickOutput(st);
    },
    html(st) {
      const outs = outsOf(st);
      const shown = at(outs, st) ? outs : outs.concat({ tipo: num(st.tipo), index: num(st.index) });
      const tipos = [0, 1].filter((t) => shown.some((o) => num(o.tipo) === t));
      const used = users(st);
      return `<div class="card form">
        ${field('Nome', 'name', st.name, 'data-maxb="15" placeholder="Ex.: Horta"')}
        <div class="frow">${field('Tempo padrão (min)', 'padraoMin', st.padraoMin, numAttr(1, 120), 'padrao')}${field('Limite de segurança (min)', 'maxMin', st.maxMin, numAttr(1, 120), 'limite')}</div>
      </div>
      <div class="card form">
        ${group('Estação', stationPills(targets, 'node', st.node))}
        ${num(st.node) ? `<div class="sub">${hardwareTxt(hardware(data.stations, data.ov, st.node))}</div>` : ''}
        ${group('Tipo de saída', tipos.map((t) => seg(`data-set="tipo:${t}"`, TIPO_LABEL[t], num(st.tipo) === t)).join(''), 'segrow', 'tipo')}
        ${group('Saída física', shown.filter((o) => num(o.tipo) === num(st.tipo)).map((o) => seg(`data-set="index:${num(o.index)}"`, num(o.index) + 1, num(st.index) === num(o.index))).join(''), 'segrow')}
        ${used.length ? `<div class="sub">Esta saída já é usada por ${used.map((x) => zoneName(data.zones, x.id)).join(', ')}.</div>` : ''}
      </div>`;
    },
    check(st) {
      const e = [];
      const max = num(st.maxMin);
      if (!st.id) e.push('Limite de zonas atingido.');
      if (!st.name.trim()) e.push('Dê um nome à zona.');
      if (!num(st.node)) e.push('Escolha a estação.');
      const moved = !z || num(z.node) !== num(st.node) || !at([z], st);
      if (num(st.node) && moved && !at(outsOf(st), st)) e.push('A placa escolhida não tem esta saída.');
      if (max < 1 || max > 120) e.push('O limite de segurança deve ficar entre 1 e 120 min.');
      else if (num(st.padraoMin) < 1 || num(st.padraoMin) > max) e.push('O tempo padrão deve ficar entre 1 min e o limite de segurança.');
      return e;
    },
    save: (st) => ['/zones', {
      id: num(st.id), name: st.name.trim(), node: num(st.node), tipo: num(st.tipo), index: num(st.index),
      maxMin: num(st.maxMin), padraoMin: num(st.padraoMin),
    }, 'Zona salva.'],
    del: z && ['Excluir zona', 'Excluir esta zona?', '/zones/delete', 'Zona excluída.'],
  });
}

// ===== Programas =====
// Ordem dos bits em daysMask: bit0=domingo .. bit6=sábado.
const DIAS = ['dom', 'seg', 'ter', 'qua', 'qui', 'sex', 'sáb'];
const DIAS_LONGO = ['Domingo', 'Segunda', 'Terça', 'Quarta', 'Quinta', 'Sexta', 'Sábado'];

function minToTime(m) {
  m = Math.max(0, Math.min(1439, num(m)));
  return p2(Math.floor(m / 60)) + ':' + p2(m % 60);
}
function timeToMin(v) {
  const p = String(v || '').split(':');
  return Math.max(0, Math.min(1439, num(p[0]) * 60 + num(p[1])));
}
function diasLabel(mask) {
  mask = num(mask) & 127;
  if (mask === 127) return 'Todos os dias';
  return DIAS.filter((d, b) => mask & (1 << b)).join(', ') || 'Nenhum dia: nunca roda';
}
const seqText = (steps, zones) =>
  arr(steps).map((s) => zoneName(zones, s.zoneId) + ' ' + num(s.durationMin) + ' min').join(' → ') || 'Sem etapas';

async function loadPrograms() {
  const [programs, zones] = await Promise.all([getJson('/programs'), get('/zones', [], 30000)]);
  return { programs: arr(programs), zones: arr(zones) };
}

function paintPrograms({ programs, zones }) {
  const cards = programs.map((p) => {
    const id = num(p.id);
    return `<div class="card program">
      <div class="prog-info" data-pedit="${id}" ${BTN}>
        <span class="time-col">${minToTime(p.startMinute)}</span>
        <span class="prog-txt"><span class="name">${diasLabel(p.daysMask)}</span><span class="sub">${seqText(p.steps, zones)}</span></span>
      </div>
      ${switchBtn(`data-ptoggle="${id}"`, 'Programa das ' + minToTime(p.startMinute) + ' ativo', p.enabled)}
    </div>`;
  }).join('');
  put('<button class="btn dashed" data-pnew>+ Novo programa</button>' + (cards || '<div class="empty">Nenhum programa configurado.</div>'));
  on('[data-pnew]', () => programForm(null));
  on('[data-pedit]', (b) => programForm(byId(data.programs, b.dataset.pedit)));
  on('[data-ptoggle]', (b) => {
    const p = byId(data.programs, b.dataset.ptoggle);
    if (!p.enabled && !(num(p.daysMask) & 127)) return toast('Este programa não tem dia da semana. Edite e escolha os dias antes de ativar.', true);
    return run('/programs/toggle', { id: num(p.id), enabled: !p.enabled }, p.enabled ? 'Programa desativado.' : 'Programa ativado.');
  });
}

function programForm(p) {
  const zs = data.zones;
  const first = num((zs[0] || {}).id);
  openForm({
    back: 'Programas',
    title: p ? 'Editar programa' : 'Novo programa',
    st: {
      id: p ? num(p.id) : nextId(data.programs),
      enabled: p ? !!p.enabled : true,
      daysMask: p ? num(p.daysMask) & 127 : 127,
      startMinute: p ? num(p.startMinute) : 360,
      steps: p && arr(p.steps).length ? p.steps.map((s) => ({ ...s })) : [{ zoneId: first, durationMin: 15 }],
    },
    html: (st) => `<div class="card form">
        ${group('Dias', DIAS.map((d, b) => pill(`data-dia="${b}"`, d, st.daysMask & (1 << b))).join(''))}
        <label class="fld"><span class="flbl">Horário de início</span><input class="finput" id="p-time" type="time" value="${minToTime(st.startMinute)}"></label>
        ${togRow('data-tog="enabled"', 'Ativo', st.enabled)}
      </div>
      <div class="sec-hdr"><h2>Sequência</h2><span class="sub">${st.steps.length} etapa${st.steps.length !== 1 ? 's' : ''} · ${st.steps.reduce((a, s) => a + num(s.durationMin), 0)} min no total</span></div>
      ${st.steps.map((s, i) => `<div class="card form">
          <div class="stephdr"><span class="flbl">Etapa ${i + 1}</span>${st.steps.length > 1 ? `<button type="button" class="btn ghost sm" data-steprm="${i}">Remover</button>` : ''}</div>
          <div class="pills">${zonePills(zs, `data-set="steps.${i}.zoneId`, (id) => id === num(s.zoneId))}</div>
          ${field('Duração (min)', `steps.${i}.durationMin`, s.durationMin, numAttr(1, 120))}
        </div>`).join('')}
      <button class="btn dashed" data-stepadd ${st.steps.length >= 8 ? 'disabled' : ''}>+ Adicionar etapa</button>`,
    wire(draw, st) {
      on('#p-time', (el) => (st.startMinute = timeToMin(el.value)), 'input');
      on('[data-dia]', (el) => { st.daysMask ^= 1 << num(el.dataset.dia); draw(); });
      on('[data-steprm]', (el) => { st.steps.splice(num(el.dataset.steprm), 1); draw(); });
      on('[data-stepadd]', () => { st.steps.push({ zoneId: first, durationMin: 15 }); draw(); });
    },
    check(st) {
      const e = [];
      if (!st.id) e.push('Limite de programas atingido.');
      // O gateway aceita programa sem dia, mas ele nunca rodaria.
      if (st.enabled && !st.daysMask) e.push('Escolha ao menos um dia da semana. Para salvar sem dias, desative o programa.');
      st.steps.forEach((s, i) => {
        if (!byId(zs, s.zoneId)) e.push(`Etapa ${i + 1}: escolha uma zona.`);
        if (num(s.durationMin) < 1 || num(s.durationMin) > 120) e.push(`Etapa ${i + 1}: a duração deve ficar entre 1 e 120 min.`);
      });
      return e;
    },
    save: (st) => ['/programs', { ...st, steps: st.steps.map((s) => ({ zoneId: num(s.zoneId), durationMin: num(s.durationMin) })) }, 'Programa salvo.'],
    del: p && ['Excluir programa', 'Excluir este programa?', '/programs/delete', 'Programa excluído.'],
  });
}

// ===== Rótulos de auditoria — contrato com AuditLog.h (append-only; não reordenar) =====
// AuditOrigin: SISTEMA=0,CRONOGRAMA=1,PAINEL=2,PORTAL_CAMPO=3,BOTAO_FISICO=4,ENTRADA_FISICA=5,INTERTRAVAMENTO=6,FAILSAFE_TIMER=7,SERVICO=8,GRUPO_HIDRAULICO=9,NIVEL=10,CLIMA=11,MODO_REMOTO=12,APP=13
const ORIGENS_LABEL = ['Sistema', 'Programa', 'Painel', 'Portal da estação', 'Botão físico', 'Entrada física', 'Intertravamento', 'Limite de segurança', 'Serviço', 'Grupo hidráulico', 'Nível', 'Meteorologia', 'Botoeira remota', 'App'];
// AuditAction: ABRIR=0,FECHAR=1,PULSO=2,GPO_ON=3,GPO_OFF=4,PAREAR=5,FACTORY_RESET=6,CONFIG_EPOCH=7,SAFE_MODE_IN=8,SAFE_MODE_OUT=9,TAMPER=10,REBOOT=11,HIBERNA_IN=12,HIBERNA_OUT=13,CMD_REJEITADO=14,ESPELHO=15,CMD_SUPRIMIDO=16,OTA_ARM=17,PEDIDO_PAREAR=18,REMOTO_PAUSADO=19
const ACOES_LABEL = ['Abrir', 'Fechar', 'Teste de pulso', 'Ligar saída', 'Desligar saída', 'Parear', 'Reset de fábrica', 'Configuração alterada', 'Entrou em modo seguro', 'Saiu do modo seguro', 'Violação', 'Reinício', 'Entrou em hibernação', 'Saiu da hibernação', 'Comando rejeitado', 'Acionamento', 'Suspenso pela meteorologia', 'Modo atualização', 'Pedido de pareamento', 'Acesso remoto pausado (pouca memória)'];
// AuditResult: OK=0,NACK=1,TIMEOUT=2
const RESULTADOS_LABEL = ['OK', 'Recusado', 'Sem resposta'];

// ===== Sensores =====
// Digital (tipo 0): 0/1; analógico: centésimos.
const fmtSensorVal = (s) => (num(s.tipo) === 0 ? (num(s.valor) ? 'ativo' : 'inativo') : dec(s.valor / 100, 2));

function paintSensores(rows) {
  const html = arr(rows).map((st) => `<div class="card">
      <div class="sens-hdr"><span class="name">${stationTitle(st)}</span><span class="sub">${nodeHex(st.node)}</span></div>
      <div class="sn-row sn-hdr"><span>#</span><span>Nome</span><span>Tipo</span><span class="sn-val">Valor</span></div>
      ${arr(st.sensores).map((s) => `<div class="sn-row">
        <span>${num(s.idx) + 1}</span>
        <input class="finput" data-node="${num(st.node)}" data-sensor="${num(s.idx)}" data-maxb="15" aria-label="Nome do sensor ${num(s.idx) + 1}" placeholder="(sem nome)" value="${esc(s.nome)}">
        <span>${num(s.tipo) === 0 ? 'Digital' : 'Analógico'}</span>
        <b class="sn-val" data-val="${num(st.node)}:${num(s.idx)}">${fmtSensorVal(s)}</b>
      </div>`).join('') || '<div class="empty">Sem sensores</div>'}
    </div>`).join('') || '<div class="empty">Nenhuma estação com sensores configurados.</div>';
  if (!put(html)) return;
  on('[data-sensor]', async (el) => {
    const r = await post('/sensors/name', { node: num(el.dataset.node), sensor: num(el.dataset.sensor), nome: el.value.trim() }, 'Nome salvo.');
    if (r.live && !r.ok) {
      const s = stationSensors(data, el.dataset.node).find((x) => num(x.idx) === num(el.dataset.sensor));
      el.value = (s && s.nome) || '';
    }
  }, 'change');
}
const stationTitle = (st) => (st.nome ? esc(st.nome) : nodeHex(st.node));
// Com um nome sendo digitado, atualiza só os valores.
function patchSensores(rows) {
  arr(rows).forEach((st) => arr(st.sensores).forEach((s) => {
    const el = view.querySelector(`[data-val="${num(st.node)}:${num(s.idx)}"]`);
    if (el) el.textContent = fmtSensorVal(s);
  }));
}

// ===== Saídas auxiliares (relés e válvulas latch) =====
function paintGpo(d) {
  setEnds(d.zones, d.ov);
  const sec = (tipo, title) => {
    const cards = d.zones.filter((z) => (num(z.tipo) === 1) === (tipo === 1)).map((z) => zoneCard(z, d, null)).join('');
    return cards && `<div class="sec-hdr"><h2>${title}</h2></div>` + cards;
  };
  if (put(sec(1, 'Motores e relés') + sec(0, 'Válvulas latch') || '<div class="empty">Nenhuma zona configurada.</div>')) wireZoneButtons();
}

// ===== Grupos hidráulicos e intertravamentos =====
const GROUP_STATE = {
  ocioso: ['gray', 'Ocioso'], abrindo: ['amber', 'Abrindo válvulas'], aguardando_partida: ['amber', 'Aguardando partida'],
  partindo_bomba: ['amber', 'Ligando bomba'], rodando: ['green', 'Em irrigação'], transicao: ['amber', 'Trocando de zona'],
  parando_bomba: ['amber', 'Desligando bomba'], drenando: ['amber', 'Drenando'], fechando: ['amber', 'Fechando válvulas'],
  adiado: ['red', 'Adiado'], desconhecido: ['gray', '—'],
};
const INTERLOCK_TIPO = ['Sensor', 'Simultaneidade'];
const INTERLOCK_COND = ['Ativo', 'Inativo', 'Menor que', 'Maior que'];
const INTERLOCK_ACAO = ['Bloquear abertura', 'Fechar e bloquear'];
const plural = (n, s) => `${n} ${s}${n !== 1 ? 's' : ''}`;

async function loadGrupos() {
  const [groups, status, zones, interlocks, weather, stations, sensors] = await Promise.all([
    getJson('/groups'),
    getJson('/groups/status'),
    getJson('/zones'),
    getJson('/interlocks'),
    get('/weather', null, 60000),
    get('/stations', [], 30000),
    get('/sensors', [], 30000),
  ]);
  return { groups: arr(groups), status, zones: arr(zones), interlocks: arr(interlocks), weather, stations: withSensorOwners(stations, sensors), sensors };
}

// Condição de uma regra em uma linha (HTML já escapado).
function interlockDesc(r, stations, sensors) {
  if (num(r.tipo) !== 0) return `No máximo ${plural(num(r.maxAbertas), 'zona')} aberta${num(r.maxAbertas) !== 1 ? 's' : ''} ao mesmo tempo`;
  const c = num(r.condicao);
  return `${stationName(stations, r.node)} · ${sensorName(sensors, r.node, r.sensor)} · ${INTERLOCK_COND[c] || 'condição ' + c}` +
    (c >= 2 ? ` ${dec(r.valor / 100, 2)} (folga ${dec(r.histerese / 100, 2)})` : '');
}
const zoneNames = (zones, ids) => arr(ids).map((id) => zoneName(zones, id)).join(', ') || '—';

function paintGrupos(d) {
  const sup = suppressed(d.weather, 'grupoIds');
  const groups = d.groups.map((g) => {
    const id = num(g.id);
    return `<div class="card gi-card" data-gedit="${id}" ${BTN}>
      <div class="gi-cardhdr"><span class="name">${esc(g.nome || 'Grupo ' + id)}</span><span class="chip gray" data-gstate="${id}"></span></div>
      <div class="gi-line">Bomba: ${num(g.bombaZoneId) ? zoneName(d.zones, g.bombaZoneId) : '—'} · Zonas: ${zoneNames(d.zones, g.zonas)}</div>
      <div class="gi-line gi-cfg-box">Sobreposição ${num(g.overlapS)} s · bomba liga ${num(g.startAfterOpenS)} s após abrir e desliga ${num(g.stopBeforeCloseS)} s antes de fechar<br>Mín. ${num(g.minOpen)} / máx. ${num(g.maxOpen) || 'sem limite'} zonas abertas · até ${num(g.maxStartsHour)} partidas por hora</div>
      ${supHtml(sup[id])}
    </div>`;
  }).join('');
  const rules = d.interlocks.map((r) => `<div class="card gi-card" data-itledit="${num(r.id)}" ${BTN}>
      <div class="gi-cardhdr"><span class="name">${esc(r.mensagem || INTERLOCK_TIPO[num(r.tipo)])}</span><span class="chip neutral">${INTERLOCK_ACAO[num(r.acao)] || '—'}</span></div>
      <div class="gi-line">${interlockDesc(r, d.stations, d.sensors)}</div>
      <div class="gi-line">${r.todas ? 'Todas as zonas' : 'Zonas: ' + zoneNames(d.zones, r.zonas)}</div>
    </div>`).join('');
  put(`<div class="sec-hdr"><h2>Grupos hidráulicos</h2><span class="sub">${plural(d.groups.length, 'grupo')}</span></div>
    <button class="btn dashed" data-gnew>+ Novo grupo</button>
    ${groups || '<div class="empty">Nenhum grupo hidráulico.</div>'}
    <div class="sec-hdr"><h2>Intertravamentos</h2><span class="sub">${plural(d.interlocks.length, 'regra')}</span></div>
    <button class="btn dashed" data-itlnew>+ Novo intertravamento</button>
    ${rules || '<div class="empty">Nenhuma regra de intertravamento.</div>'}`);
  patchGrupos(d.status);
  on('[data-gnew]', () => groupForm(null));
  on('[data-gedit]', (c) => groupForm(byId(d.groups, c.dataset.gedit)));
  on('[data-itlnew]', () => interlockForm(null));
  on('[data-itledit]', (c) => interlockForm(byId(d.interlocks, c.dataset.itledit)));
}
function patchGrupos(status) {
  view.querySelectorAll('[data-gstate]').forEach((el) => {
    const e = (byId(status, el.dataset.gstate) || {}).estado || 'ocioso';
    const [cls, txt] = GROUP_STATE[e] || ['gray', e];
    el.className = 'chip ' + cls;
    el.textContent = txt;
  });
}

function groupForm(g) {
  const zs = data.zones;
  const n = (label, key, st, min, info) => field(label, key, st[key], `type="number" min="${min || 0}"`, info);
  openForm({
    back: 'Grupos',
    title: g ? 'Editar grupo' : 'Novo grupo hidráulico',
    st: g ? { ...g, zonas: arr(g.zonas).slice() } : {
      id: 0, nome: '', bombaZoneId: 0, zonas: [], minOpen: 1, maxOpen: 1, transicao: 0,
      overlapS: 10, startAfterOpenS: 5, stopBeforeCloseS: 8, minRunMin: 5, maxStartsHour: 6,
    },
    html: (st) => `<div class="card form">
        ${field('Nome', 'nome', st.nome, 'data-maxb="15"')}
        ${group('Bomba ou válvula mestre', pill('data-set="bombaZoneId:0"', 'nenhuma', !num(st.bombaZoneId)) + zonePills(zs, 'data-set="bombaZoneId', (id) => id === num(st.bombaZoneId)))}
        ${group('Zonas do grupo', zonePills(zs, 'data-has="zonas', (id) => st.zonas.includes(id)))}
        ${num(st.bombaZoneId) ? '' : group('Troca de zona', ['Abrir a próxima antes de fechar', 'Fechar antes de abrir a próxima'].map((l, i) => seg(`data-set="transicao:${i}"`, l, num(st.transicao) === i)).join(''), 'segrow')}
      </div>
      <div class="card form">
        <div class="frow">${n('Mín. de zonas com a bomba ligada', 'minOpen', st, 1, 'minOpen')}${n('Máx. de zonas abertas (0 = sem limite)', 'maxOpen', st)}</div>
        <div class="frow">${n('Bomba liga após abrir (s)', 'startAfterOpenS', st, 0, 'espera')}${n('Bomba desliga antes de fechar (s)', 'stopBeforeCloseS', st)}</div>
        <div class="frow">${n('Sobreposição na troca (s)', 'overlapS', st, 0, 'overlap')}${n('Tempo mínimo ligada (min)', 'minRunMin', st, 0, 'minRun')}</div>
        ${n('Máx. de partidas por hora (até 8)', 'maxStartsHour', st, 0, 'partidas')}
      </div>`,
    check: (st) => (st.zonas.length ? [] : ['Escolha ao menos uma zona.']),
    save(st) {
      const body = { id: num(st.id), nome: String(st.nome || '').trim(), zonas: st.zonas };
      ['bombaZoneId', 'minOpen', 'maxOpen', 'transicao', 'overlapS', 'startAfterOpenS', 'stopBeforeCloseS', 'minRunMin', 'maxStartsHour'].forEach((k) => (body[k] = num(st[k])));
      if (body.bombaZoneId) body.transicao = 0; // com bomba, nunca fechar antes de abrir
      return ['/groups', body, 'Grupo salvo.'];
    },
    del: g && ['Excluir grupo', 'Excluir este grupo?', '/groups/delete', 'Grupo excluído.'],
  });
}

function interlockForm(r) {
  const { stations, sensors, zones } = data;
  openForm({
    back: 'Grupos',
    title: r ? 'Editar intertravamento' : 'Novo intertravamento',
    // valor/histerese: o gateway guarda centésimos; na tela aparecem na unidade do sensor.
    st: r ? { ...r, zonas: arr(r.zonas).slice(), valor: num(r.valor) / 100, histerese: num(r.histerese) / 100 } : {
      id: nextId(data.interlocks), tipo: 0, node: num((arr(stations)[0] || {}).node), sensor: 0, condicao: 0,
      valor: 0, histerese: 0, acao: 0, zonas: [], todas: false, mensagem: '', maxAbertas: 1,
    },
    change: (k, st) => { if (k === 'node') st.sensor = 0; },
    html(st) {
      const c = num(st.condicao);
      return `<div class="card form">
        ${group('Tipo de regra', INTERLOCK_TIPO.map((l, i) => seg(`data-set="tipo:${i}"`, l, num(st.tipo) === i)).join(''), 'segrow')}
        ${num(st.tipo) ? field('Máx. de saídas abertas ao mesmo tempo', 'maxAbertas', st.maxAbertas, numAttr(1, 255)) : `
        ${group('Estação', stationPills(stations, 'node', st.node))}
        ${group('Sensor', stationSensors(sensors, st.node).map((s) => pill(`data-set="sensor:${num(s.idx)}"`, sensorName(sensors, st.node, s.idx), num(s.idx) === num(st.sensor))).join('') || none('Esta estação não informou sensores.'))}
        ${group('Condição', INTERLOCK_COND.map((l, i) => pill(`data-set="condicao:${i}"`, l, c === i)).join(''))}
        ${c >= 2 ? `<div class="frow">${field('Valor', 'valor', st.valor, 'type="number" step="0.01"')}${field('Folga para liberar', 'histerese', st.histerese, 'type="number" step="0.01" min="0"', 'folga')}</div>` : ''}
        ${group('Ação', INTERLOCK_ACAO.map((l, i) => seg(`data-set="acao:${i}"`, l, num(st.acao) === i)).join(''), 'segrow', 'acao')}
        ${field('Mensagem de alerta', 'mensagem', st.mensagem, 'data-maxb="23" placeholder="Ex.: Reservatório baixo"')}`}
        ${togRow('data-tog="todas"', 'Todas as zonas', st.todas)}
        ${st.todas ? '' : group(num(st.tipo) ? 'Zonas (nenhuma = todas)' : 'Zonas afetadas', zonePills(zones, 'data-has="zonas', (id) => st.zonas.includes(id)))}
      </div>`;
    },
    check: (st) => (st.id ? [] : ['Limite de intertravamentos atingido (16 regras).']).concat(st.zonas.length > 8 && !st.todas ? ['Escolha até 8 zonas, ou marque todas.'] : []),
    save: (st) => ['/interlocks', {
      id: num(st.id), tipo: num(st.tipo), node: num(st.node), sensor: num(st.sensor), condicao: num(st.condicao),
      valor: Math.round(num(st.valor) * 100), histerese: Math.round(num(st.histerese) * 100), acao: num(st.acao),
      zonas: st.zonas, todas: !!st.todas, mensagem: String(st.mensagem || '').trim(), maxAbertas: num(st.maxAbertas),
    }, 'Intertravamento salvo.'],
    del: r && ['Excluir intertravamento', 'Excluir este intertravamento?', '/interlocks/delete', 'Intertravamento excluído.'],
  });
}

// ===== Nível (boia) =====
const NV_MAX_RULES = 4;

function fmtDur(s) {
  s = num(s);
  if (s >= 3600 && s % 3600 === 0) return s / 3600 + ' h';
  if (s >= 60 && s % 60 === 0) return s / 60 + ' min';
  return s + ' s';
}
// Sensores digitais (tipo 0 = boia elegível) de um nó.
const nvDigitalSensors = (sensors, node) => stationSensors(sensors, node).filter((s) => num(s.tipo) === 0);
// Na regra, sensorIdx 0 a 3 é um sensor; 4 a 7, a entrada (DIN) 1 a 4.
const NV_INPUT = 4, AC_LEVEL = 6;
const nvInputs = (d, node) => arr((arr(d.inputs).find((n) => num(n.node) === num(node)) || {}).inputs);
const nvSourceName = (d, node, idx) => (num(idx) >= NV_INPUT ? `Entrada ${num(idx) - NV_INPUT + 1}` : sensorName(d.sensors, node, idx));
// O que pode ser boia nesta placa: entrada livre ou já de uma regra de nível, e sensor de contato.
const nvSources = (d, node) => nvInputs(d, node).filter((inp) => !num(inp.mode) || num(inp.mode) === AC_LEVEL).map((inp) => NV_INPUT + num(inp.i))
  .concat(nvDigitalSensors(d.sensors, node).map((s) => num(s.idx)));

// O tipo do sensor só chega com a leitura: estação muda não quer dizer estação sem boia.
function nvWhyNoFloat(d, node) {
  if (nvInputs(d, node).length) return 'As entradas desta placa já estão em uso em Acionamento. Libere uma lá.';
  if (stationSensors(d.sensors, node).length) return 'Nenhum sensor desta estação é boia (liga/desliga).';
  return num((stationByNode(d.stations, node) || {}).sensorMask)
    ? 'Esta estação ainda não enviou as leituras. Ligue a estação e aguarde o próximo contato dela.'
    : 'Esta placa não tem entradas nem sensores de contato.';
}

// Na entrada, ativa é contato fechado; no sensor, depende da polaridade gravada na placa.
const nvStateTxt = (idx, on) => (num(idx) >= NV_INPUT ? (on ? 'fechada' : 'aberta') : on ? 'ativa' : 'inativa');
function nvCardHtml(r, d) {
  return `<div class="card gi-card" data-nedit="${num(r.id)}" ${BTN}>
    <div class="gi-cardhdr"><span class="name">${stationName(d.stations, r.sensorNode)} · ${nvSourceName(d, r.sensorNode, r.sensorIdx)}</span><span class="chev">›</span></div>
    <div class="gi-line">Liga ${zoneName(d.zones, r.targetZoneId)} quando a boia está ${nvStateTxt(r.sensorIdx, r.ligaQuandoAtivo)}</div>
    <div class="chips"><span class="chip neutral">mín. ligada ${fmtDur(r.minOnS)}, desligada ${fmtDur(r.minOffS)}</span><span class="chip amber">desliga após ${fmtDur(r.staleTimeoutS)} sem sinal</span></div>
  </div>`;
}
function nvListHtml(d) {
  const full = d.rules.length >= NV_MAX_RULES;
  return '<p class="screen-sub">Liga e desliga a bomba conforme a boia do reservatório. A boia e a bomba podem estar no gateway ou em qualquer estação. Usa boia de contato (liga/desliga). Sensor analógico de nível: use Intertravamentos.</p>' +
    (full ? `<p class="screen-sub">Limite de ${NV_MAX_RULES} regras atingido.</p>` : '<button class="btn dashed" data-nnew>+ Nova regra</button>') +
    (d.rules.map((r) => nvCardHtml(r, d)).join('') || '<div class="empty">Nenhuma regra de nível.</div>');
}
function nvEditHtml(st, d) {
  const boias = nvSources(d, st.sensorNode);
  const isDin = num(st.sensorIdx) >= NV_INPUT;
  return `<div class="card form">
      ${group('Onde está a boia', stationPills(d.stations, 'sensorNode', st.sensorNode))}
      ${group('Ligada em', boias.map((idx) => pill(`data-set="sensorIdx:${idx}"`, nvSourceName(d, st.sensorNode, idx), st.sensorIdx !== '' && idx === num(st.sensorIdx))).join('') || none(nvWhyNoFloat(d, st.sensorNode)))}
      ${group('Reservatório baixo quando a boia está', seg('data-set="ligaQuandoAtivo:1"', isDin ? 'Fechada' : 'Ativa', st.ligaQuandoAtivo) + seg('data-set="ligaQuandoAtivo:0"', isDin ? 'Aberta' : 'Inativa', !st.ligaQuandoAtivo), 'segrow')}
      ${group('Bomba a ligar', zonePills(d.zones, 'data-set="targetZoneId', (id) => id === num(st.targetZoneId)))}
    </div>
    <details class="card"${st.adv ? ' open' : ''}><summary data-adv>Ajustes avançados</summary><div class="form">
      <div class="frow">${field('Mínimo ligada (s)', 'minOnS', st.minOnS, 'type="number" min="0"')}${field('Mínimo desligada (s)', 'minOffS', st.minOffS, 'type="number" min="0"')}</div>
      ${field('Desligar após ficar sem sinal por (s)', 'staleTimeoutS', st.staleTimeoutS, 'type="number" min="1"', 'semSinal')}
      ${field('Mensagem de alerta', 'mensagem', st.mensagem, 'data-maxb="23" placeholder="Ex.: Cisterna baixa"')}
    </div></details>`;
}

async function loadNiveis() {
  const [rules, stations, zones, sensors, ac, ov] = await Promise.all([getJson('/levels'), getJson('/stations'), getJson('/zones'), getJson('/sensors'), getJson('/acionamento'), get('/overview', {}, 30000)]);
  const self = num((ov || {}).selfNode);
  const inputs = acInputs(ac, stations, ov);
  const places = (self ? [{ node: self, name: 'Gateway' }] : []).concat(withSensorOwners(stations, sensors).filter((s) => num(s.node) !== self));
  return { rules: arr(rules), stations: places, zones: arr(zones), sensors: arr(sensors), inputs };
}
function paintNiveis(d) {
  put(nvListHtml(d));
  on('[data-nnew]', () => nivelForm(null));
  on('[data-nedit]', (c) => nivelForm(byId(d.rules, c.dataset.nedit)));
}
function nivelForm(r) {
  const d = data;
  const firstBoia = (node) => { const b = nvSources(d, node)[0]; return b === undefined ? '' : b; };
  const node = num((d.stations.find((s) => nvSources(d, s.node).length) || d.stations[0] || {}).node);
  openForm({
    back: 'Nível',
    title: r ? 'Editar regra de nível' : 'Nova regra de nível',
    st: r ? { ...r } : { id: 0, sensorNode: node, sensorIdx: firstBoia(node), ligaQuandoAtivo: true, targetZoneId: 0, minOnS: 60, minOffS: 60, staleTimeoutS: 600, mensagem: '' },
    change: (k, st) => { if (k === 'sensorNode') st.sensorIdx = firstBoia(st.sensorNode); },
    html: (st) => nvEditHtml(st, d),
    wire: (draw, st) => on('details', (el) => (st.adv = el.open), 'toggle'),
    check: (st) => (num(st.sensorNode) && st.sensorIdx !== '' ? [] : ['Escolha a estação e a boia.']).concat(num(st.targetZoneId) ? [] : ['Escolha a bomba a ligar.']),
    save: (st) => ['/levels', {
      id: num(st.id), sensorNode: num(st.sensorNode), sensorIdx: num(st.sensorIdx), ligaQuandoAtivo: !!st.ligaQuandoAtivo,
      targetZoneId: num(st.targetZoneId), minOnS: num(st.minOnS), minOffS: num(st.minOffS),
      staleTimeoutS: num(st.staleTimeoutS) || 1, mensagem: String(st.mensagem || '').trim(),
    }, 'Regra de nível salva.'],
    del: r && ['Excluir regra', 'Excluir esta regra de nível?', '/levels/delete', 'Regra excluída.'],
  });
}

// ===== Meteorologia (suspensão por previsão de chuva — Open-Meteo) =====
const centi = (v, unit) => (v == null || v === '' || !Number.isFinite(Number(v)) ? '—' : dec(v / 100, 1) + unit);
const pct = (v) => (v == null ? '—' : num(v) + '%');
const groupName = (groups, id) => esc((byId(groups, id) || {}).nome || 'Grupo ' + num(id));

async function loadMeteo() {
  const [w, zones, groups, ov, time, stations] = await Promise.all([
    getJson('/weather'), get('/zones', [], 60000), get('/groups', [], 60000), get('/overview', {}, 30000), get('/time', null, 600000), get('/stations', [], 60000),
  ]);
  return { w: w || {}, zones, groups, ov: ov || {}, time, stations };
}

function paintMeteo({ w, zones, groups, ov, time }) {
  setClock(ov, time);
  const active = wxOn(w);
  const m = (num(w.updatedEpoch) && w.metrics) || {}; // sem consulta os campos vêm zerados
  const rules = arr(w.rules);
  const targets = (r) => arr(r.zonaIds).map((id) => zoneName(zones, id)).concat(arr(r.grupoIds).map((id) => groupName(groups, id)));
  const hit = [...new Set(rules.filter((r) => active && r.triggered).flatMap(targets))];
  // updatedEpoch vem em hora local do gateway.
  const upd = num(w.updatedEpoch) && clockOff != null ? 'Atualizado ' + fmtSince(gwNow().getTime() / 1000 - num(w.updatedEpoch)) : 'Ainda sem consulta';
  const metric = (l, v) => `<div class="mt-metric"><div class="mt-mlbl">${l}</div><div class="mt-mval">${v}</div></div>`;
  const warn = (b, t) => `<div class="card amberbox"><b>${b}</b> ${t}</div>`;
  const html = `<p class="screen-sub">Suspende programas quando a previsão de chuva passa dos limites da regra. Dados da Open-Meteo.</p>
    <div class="card full">
      <div class="mt-cardhdr"><div><h2 class="name">Suspensão pela chuva</h2><div class="sub">${wxPlace(w) ? fmtCoord(num(w.lat), num(w.lon)) : 'Sem localização definida'}</div></div>
        <span class="chip ${active ? 'green">Ligada' : w.enabled ? 'amber">Sem localização' : 'gray">Desligada'}</span></div>
      <button class="btn ${active ? 'ghost sm' : 'solid big'} mt10" data-mtcfg>${active ? 'Configurar' : 'Ligar e definir o local'}</button>
    </div>
    ${active ? '' : warn(w.enabled ? 'Falta a localização.' : 'Meteorologia desligada.', 'As regras abaixo não agem: a rega segue mesmo com previsão de chuva.')}
    ${w.staUp === false ? warn('Gateway sem internet.', 'Para consultar a previsão, ele precisa de uma rede Wi-Fi com internet (Mais › Rede Wi-Fi).') : ''}
    <div class="card full">
      <div class="mt-cardhdr"><div><div class="name">${esc(w.location || '—')}</div><div class="sub">${upd}</div></div>
        <button class="btn ghost sm" data-mtref${active ? '' : ' disabled'}>Atualizar</button></div>
      ${active && w.isMock ? '<div class="sub err">Estimativa offline: o gateway não conseguiu falar com a Open-Meteo.</div>' : ''}
      <div class="mt-grid">
        ${metric('Agora', centi(m.tempAtualCenti, ' °C'))}${metric('Umidade do ar', pct(m.umidadeRel))}
        ${metric('Chuva em 12 h', centi(m.chuvaPrevista12hCenti, ' mm'))}${metric('Chance de chuva', pct(m.probChuva))}
        ${metric('Choveu em 24 h', centi(m.chuvaAcum24hCenti, ' mm'))}${metric('Umidade do solo', pct(m.umidadeSolo))}
        ${metric('Mínima', centi(m.tempMinCenti, ' °C'))}${metric('Máxima', centi(m.tempMaxCenti, ' °C'))}
        ${metric('Rajada de vento', centi(m.ventoRajadaCenti, ' km/h'))}${metric('Evapotranspiração', centi(m.et0Centi, ' mm'))}
      </div>
    </div>
    ${hit.length ? `<div class="callout blue full">Suspendendo agora: ${hit.join(', ')}</div>` : ''}
    <div class="sec-hdr"><h2>Regras</h2><span class="sub">${plural(rules.length, 'regra')}</span></div>
    <button class="btn dashed" data-mtnew>+ Nova regra</button>
    ${rules.map((r) => `<div class="card program">
      <div class="prog-info" data-mtedit="${num(r.id)}" ${BTN}>
        <span class="prog-txt"><span class="name">${esc(r.nome)}${active && r.triggered ? ' <span class="chip blue">Suspendendo</span>' : ''}</span>
        <span class="sub">Chuva em 12 h acima de ${centi(r.limiarMmCenti, ' mm')} e chance acima de ${pct(r.limiarPct)}</span>
        <span class="sub">${targets(r).join(', ') || 'Nenhum alvo'}</span></span>
      </div>
      ${switchBtn(`data-mttog="${num(r.id)}"`, 'Regra ' + esc(r.nome) + ' ativa', r.enabled)}
    </div>`).join('') || '<div class="empty">Nenhuma regra meteorológica.</div>'}`;
  if (!put(html)) return;
  const rule = (id) => byId(data.w.rules, id);
  on('[data-mtref]', async () => {
    const r = await post('/weather/refresh', {}, 'Consulta à Open-Meteo iniciada.');
    if (r.live && r.ok) [3000, 8000, 20000].forEach(reloadIn); // corre em segundo plano no gateway
  });
  on('[data-mtcfg]', meteoConfigForm);
  on('[data-mtnew]', () => meteoForm(null));
  on('[data-mtedit]', (c) => meteoForm(rule(c.dataset.mtedit)));
  on('[data-mttog]', (b) => {
    const r = rule(b.dataset.mttog);
    return run('/weather/rule', { ...meteoBody(r, num(r.limiarMmCenti) / 100), enabled: !r.enabled }, r.enabled ? 'Regra desativada.' : 'Regra ativada.');
  });
}
// Relê a tela daqui a `ms`, se ela ainda estiver aberta e sem formulário.
function reloadIn(ms) {
  const name = curName;
  const c = gen;
  setTimeout(() => curName === name && !formOpen && !editing() && (cur.every || c === gen) && refresh(true), ms);
}

// Graus com vírgula ou ponto; vazio = 0; NaN se não for número.
function parseDeg(v) {
  const s = String(v).trim().replace(',', '.').replace('−', '-');
  return !s ? 0 : /^[-+]?\d+(\.\d*)?$/.test(s) ? Number(s) : NaN;
}
function meteoConfigForm() {
  const { w } = data;
  const placed = arr(data.stations).filter((s) => num(s.lat) || num(s.lon));
  const txt = (v) => (wxPlace(w) ? String(num(v)).replace('.', ',') : '');
  const deg = (label, key, st, ex) => field(label, key, st[key], `inputmode="text" autocomplete="off" placeholder="Ex.: ${ex}"`);
  openForm({
    back: 'Meteorologia',
    title: 'Configurar meteorologia',
    st: { enabled: true, lat: txt(w.lat), lon: txt(w.lon) },
    html: (st) => `<div class="card form">
        ${togRow('data-tog="enabled"', 'Suspensão pela chuva ligada', st.enabled)}
        <div class="frow">${deg('Latitude (graus)', 'lat', st, '-22,90680')}${deg('Longitude (graus)', 'lon', st, '-47,06160')}</div>
        <div class="sub">Sul e oeste levam sinal de menos.</div>
        ${placed.length ? group('Copiar a posição de uma estação', placed.map((s) => pill(`data-coord="${num(s.node)}"`, stationName(placed, s.node))).join('')) : ''}
      </div>`,
    wire: (draw, st) => on('[data-coord]', (el) => {
      const s = stationByNode(placed, el.dataset.coord);
      st.lat = dec(s.lat / 1e5, 5);
      st.lon = dec(s.lon / 1e5, 5);
      draw();
    }),
    check(st) {
      const lat = parseDeg(st.lat);
      const lon = parseDeg(st.lon);
      const e = [];
      if (!(Math.abs(lat) <= 90)) e.push('A latitude deve ser um número entre -90 e 90.');
      if (!(Math.abs(lon) <= 180)) e.push('A longitude deve ser um número entre -180 e 180.');
      if (!e.length && st.enabled && (!st.lat.trim() || !st.lon.trim() || (!lat && !lon))) e.push('Informe a latitude e a longitude para ligar a meteorologia.');
      return e;
    },
    save: (st) => ['/weather/config', { enabled: st.enabled, lat: parseDeg(st.lat), lon: parseDeg(st.lon) }, st.enabled ? 'Meteorologia ligada.' : 'Meteorologia desligada.'],
  });
}

function meteoBody(st, mm) {
  const body = {
    nome: String(st.nome || '').trim(), limiarMm: mm, limiarPct: num(st.limiarPct), zonaIds: arr(st.zonaIds), grupoIds: arr(st.grupoIds),
    enabled: !!st.enabled, mensagem: String(st.mensagem || '').trim(),
  };
  if (num(st.id)) body.id = num(st.id);
  return body;
}
function meteoForm(r) {
  const { zones, groups } = data;
  openForm({
    back: 'Meteorologia',
    title: r ? 'Editar regra' : 'Nova regra meteorológica',
    st: r ? { ...r, limiarMm: num(r.limiarMmCenti) / 100, zonaIds: arr(r.zonaIds).slice(), grupoIds: arr(r.grupoIds).slice() }
      : { id: 0, nome: '', limiarMm: 5, limiarPct: 60, zonaIds: [], grupoIds: [], enabled: true, mensagem: '' },
    html: (st) => `<div class="card form">
        ${field('Nome da regra', 'nome', st.nome, 'data-maxb="31" placeholder="Ex.: Chuva forte prevista"')}
        <div class="frow">${field('Chuva em 12 h acima de (mm)', 'limiarMm', st.limiarMm, 'type="number" min="0" step="0.1"')}${field('Chance de chuva acima de (%)', 'limiarPct', st.limiarPct, numAttr(0, 100))}</div>
        <div class="sub">Suspende quando as duas condições são atendidas. A previsão é consultada duas vezes por dia.</div>
        ${group('Zonas afetadas', zonePills(zones, 'data-has="zonaIds', (id) => st.zonaIds.includes(id)))}
        ${group('Grupos afetados', arr(groups).map((g) => pill(`data-has="grupoIds:${num(g.id)}"`, groupName(groups, g.id), st.grupoIds.includes(num(g.id)))).join('') || none('Nenhum grupo configurado.'))}
        ${field('Mensagem de alerta', 'mensagem', st.mensagem, 'data-maxb="47" placeholder="Ex.: Chuva prevista para hoje"')}
        ${togRow('data-tog="enabled"', 'Regra ativa', st.enabled)}
      </div>`,
    check(st) {
      const e = [];
      if (!String(st.nome).trim()) e.push('Dê um nome à regra.');
      if (st.limiarMm === '' || !(Number(st.limiarMm) >= 0)) e.push('Informe o limite de chuva (mm).');
      if (st.limiarPct === '' || !(Number(st.limiarPct) >= 0 && Number(st.limiarPct) <= 100)) e.push('Informe a chance de chuva (0 a 100%).');
      if (!st.zonaIds.length && !st.grupoIds.length) e.push('Escolha ao menos uma zona ou grupo.');
      return e;
    },
    save: (st) => ['/weather/rule', meteoBody(st, Number(st.limiarMm)), 'Regra salva.'],
    del: r && ['Excluir regra', 'Excluir esta regra meteorológica?', '/weather/rule/delete', 'Regra excluída.'],
  });
}

// ===== Acionamento (entradas físicas → zonas) =====
// InputMode (InputActuationPolicy.h): [o que está ligado, rótulo do botão, frase com a zona].
const AC_MODES = [
  null,
  ['chave', 'Enquanto durar', (z, inp) => `${inp.invertido ? 'Contato fechado ou nível alto' : 'Contato aberto ou nível baixo'}: ${z} aberta. Senão, fechada`],
  // Quase igual ao de cima: só aparece onde já estava salvo.
  ['chave', 'Pelo tempo padrão', (z, inp) => `Contato ${inp.invertido ? 'fecha' : 'abre'}: abre ${z} pelo tempo padrão. Contato ${inp.invertido ? 'abre' : 'fecha'}: fecha ${z}`],
  ['botao', 'Alterna', (z) => `Cada toque abre ou fecha ${z}`],
  ['botao', 'Só abre', (z) => `Cada toque abre ${z}`],
  ['botao', 'Só fecha', (z) => `Cada toque fecha ${z}`],
];
const AC_WIRED = [['botao', 'Botão'], ['chave', 'Chave, boia ou sinal']];
const acMode = (inp) => AC_MODES[num(inp.mode)];
const acWired = (inp) => (AC_WIRED.find((w) => w[0] === acMode(inp)[0]) || [])[1];
// O que a entrada faz, em uma frase. Já escapada.
const acPhrase = (inp, zones) =>
  byId(zones, inp.targetZoneId) ? acMode(inp)[2](zoneName(zones, inp.targetZoneId), inp) : acWired(inp) + ' sem zona: não faz nada';

// Só as entradas que existem em cada placa; a estação manda sempre 4.
function acInputs(d, stations, ov) {
  arr(d && d.nodes).forEach((n) => {
    const h = hardware(stations, ov || {}, n.node);
    if (h) n.inputs = arr(n.inputs).filter((inp) => (num(h.inputMask) >> num(inp.i)) & 1);
  });
  return arr(d && d.nodes);
}
async function loadAcionamento() {
  const [d, zones, stations, ov] = await Promise.all([getJson('/acionamento'), get('/zones', [], 30000), get('/stations', [], 30000), get('/overview', {}, 30000)]);
  acInputs(d, stations, ov).forEach((n) => {
    const st = stationByNode(stations, n.node);
    if (!n.isSelf && st) n.name = st.name;
  });
  // Entradas do próprio gateway primeiro.
  return { nodes: arr(d && d.nodes).sort((a, b) => !!b.isSelf - !!a.isSelf), zones: arr(zones) };
}
const eachInput = (d, fn) => d.nodes.forEach((n) => arr(n.inputs).forEach((inp) => fn(n, inp, num(n.node) + ':' + num(inp.i))));

const acLive = (k) => `<span class="ac-st"><span class="dot" data-acdot="${k}"></span><span data-acst="${k}"></span></span>`;

function paintAcionamento(d) {
  const secs = d.nodes.filter((n) => arr(n.inputs).length).map((n) => {
    const free = n.inputs.filter((inp) => !num(inp.mode));
    const cards = n.inputs.filter(acMode).map((inp) => {
      const k = num(n.node) + ':' + num(inp.i);
      const idle = !byId(d.zones, inp.targetZoneId);
      return `<div class="card${idle ? ' amberbox' : ''}">
        <div class="ac-hdr"><span class="sub">Entrada ${num(inp.i) + 1}</span>${acLive(k)}</div>
        <div class="ac-txt">${acPhrase(inp, d.zones)}</div>
        <div class="ac-hdr"><span class="sub">${idle ? 'Escolha a zona' : acWired(inp)}</span><button class="btn ghost sm" data-acedit="${k}" aria-label="Editar entrada ${num(inp.i) + 1}">Editar</button></div>
      </div>`;
    }).join('');
    const nums = free.map((inp) => num(inp.i) + 1).join(', ');
    const add = free.length ? `<button class="btn dashed" data-acedit="${num(n.node)}:${num(free[0].i)}">+ Usar ${free.length > 1 ? 'uma entrada livre' : 'a entrada livre'} (${nums})</button>` : '';
    const level = n.inputs.filter((inp) => num(inp.mode) === AC_LEVEL).map((inp) => `<div class="card"><div class="ac-hdr"><span class="sub">Entrada ${num(inp.i) + 1}</span>${acLive(num(n.node) + ':' + num(inp.i))}</div>
        <div class="ac-txt">Boia de uma regra de nível. Para mudar, abra Nível.</div></div>`).join('');
    return `<div class="sec-hdr"><h2>${esc(n.name || nodeHex(n.node))}${n.isSelf ? ' <span class="chip green">Este gateway</span>' : ''}</h2></div>${cards}${level}${add}`;
  }).join('');
  if (put('<p class="screen-sub">O que faz cada botão, chave ou boia ligado às entradas das placas.</p>' + (secs || '<div class="empty">Nenhuma placa informou entradas.</div>')))
    on('[data-acedit]', (el) => eachInput(data, (n, inp, k) => k === el.dataset.acedit && inputForm(n, inp)));
  patchAcionamento(d);
}

function inputForm(n, inp) {
  const { zones } = data;
  const used = !!acMode(inp);
  const free = n.inputs.filter((x) => !num(x.mode));
  const place = n.isSelf ? 'gateway' : n.name || nodeHex(n.node);
  // O gateway responde com a polaridade salva; aqui vale a do formulário.
  let live = null;
  let form = null;
  const showLive = (st) => {
    form = st;
    if (!$('acTry') || live === null) return;
    const on = live !== (st.invertido !== !!inp.invertido);
    $('acTry').className = 'dot ' + (on ? 'green' : 'gray');
    $('acTryTxt').textContent = on === st.invertido ? 'fechado / nível alto' : 'aberto / nível baixo';
  };
  const poll = async () => {
    if (!$('acTry')) return; // saiu do formulário
    const d = await getJson('/acionamento').catch(() => null);
    const me = d && arr(d.nodes).find((x) => x.isSelf);
    const now = me && arr(me.inputs).find((x) => num(x.i) === num(inp.i));
    if (now) live = !!now.active;
    if (form) showLive(form);
    setTimeout(poll, 1000);
  };
  openForm({
    back: 'Acionamento',
    title: used ? `Entrada ${num(inp.i) + 1} · ${place}` : `Nova entrada · ${place}`,
    st: { i: num(inp.i), mode: used ? num(inp.mode) : 3, wired: used ? acMode(inp)[0] : 'botao', invertido: !!inp.invertido, targetZoneId: byId(zones, inp.targetZoneId) ? num(inp.targetZoneId) : 0 },
    html: (st) => `<div class="card form">
        ${used ? '' : group('Entrada', free.map((x) => seg(`data-set="i:${num(x.i)}"`, num(x.i) + 1, num(x.i) === st.i)).join(''), 'segrow')}
        ${group('O que está ligado nela', AC_WIRED.map(([w, l]) => seg(`data-wired="${w}"`, l, st.wired === w)).join(''), 'segrow')}
        ${st.wired === 'chave' && num(inp.mode) !== 2 ? '' : group(st.wired === 'botao' ? 'Cada toque' : 'Zona fica aberta', AC_MODES.map((m, v) => (m && m[0] === st.wired ? seg(`data-set="mode:${v}"`, m[1], st.mode === v) : '')).join(''), 'segrow')}
        ${group('Zona', zonePills(zones, 'data-set="targetZoneId', (id) => id === st.targetZoneId))}
      </div>
      <div class="card form">
        ${group(st.wired === 'botao' ? 'O toque vale quando o contato' : 'Zona aberta com', [[true, 'Fecha', 'Contato fechado<br>ou nível alto'], [false, 'Abre', 'Contato aberto<br>ou nível baixo']].map(([v, press, level]) => seg(`data-contact="${+v}"`, st.wired === 'botao' ? press : level, st.invertido === v)).join(''), 'segrow')}
        ${st.wired === 'chave' ? '<span class="sub">Nível alto: há tensão no borne da entrada. Nível baixo: 0 V.</span>' : ''}
        ${n.isSelf && used ? `<div class="ac-hdr"><span class="sub">Acione agora para conferir</span><span class="ac-st"><span class="dot gray" id="acTry"></span><span id="acTryTxt">lendo…</span></span></div>` : ''}
      </div>
      ${st.targetZoneId ? `<div class="card greenbox"><b>${acPhrase(st, zones)}.</b></div>` : ''}`,
    wire(redraw, st) {
      showLive(st);
      on('[data-wired]', (el) => {
        if (st.wired === el.dataset.wired) return;
        st.wired = el.dataset.wired;
        st.mode = st.wired === 'botao' ? 3 : 1;
        redraw();
      });
      on('[data-contact]', (el) => {
        st.invertido = el.dataset.contact === '1';
        redraw();
      });
    },
    check: (st) => (st.targetZoneId ? [] : ['Escolha a zona.']),
    save: (st) => ['/acionamento/entrada', { node: num(n.node), i: st.i, mode: st.mode, invertido: st.invertido, targetZoneId: st.targetZoneId }, 'Acionamento salvo.'],
    del: used && ['Deixar de usar esta entrada', 'Deixar de usar esta entrada?', '/acionamento/entrada/delete', 'Entrada liberada.', { node: num(n.node), i: num(inp.i) }, 'Deixar de usar'],
  });
  poll();
}
// Só o estado ao vivo: roda mesmo com uma lista aberta.
function patchAcionamento(d) {
  eachInput(d, (n, inp, k) => {
    const dot = view.querySelector(`[data-acdot="${k}"]`);
    if (!dot) return;
    if (!n.isSelf && !inp.live) { // a estação só informa o estado das boias
      dot.className = 'dot gray';
      view.querySelector(`[data-acst="${k}"]`).textContent = 'estado não informado';
      return;
    }
    dot.className = 'dot ' + (inp.driving ? 'green' : inp.active ? 'amber' : 'gray');
    view.querySelector(`[data-acst="${k}"]`).textContent = (inp.driving ? 'acionando · ' : '') + (!!inp.active === !!inp.invertido ? 'fechado / nível alto' : 'aberto / nível baixo');
  });
}

// ===== Log de auditoria =====
const LOG_FILTROS = { comandos: [0, 1, 2, 3, 4, 14, 16], alertas: [8, 9, 10, 11, 14] };

async function loadLog() {
  const [rows, groups, stations, zones, programs, ov] = await Promise.all([
    getJson('/audit?fmt=json&n=500', 25000), get('/groups', [], 60000), get('/stations', [], 30000), get('/zones', [], 60000), get('/programs', [], 60000), get('/overview', {}, 60000),
  ]);
  return { rows: arr(rows), groups: arr(groups), stations, zones, programs, self: num(ov && ov.selfNode) };
}
const logGroup = (groups, id) => { const g = byId(arr(groups), id); return g && g.nome ? 'grupo ' + esc(g.nome) : 'grupo ' + num(id); };
// `alvo` muda de sentido conforme origem, ação e nó (auditEvent em IrrigationModule.cpp).
// Onde o registro não diz se é zona ou saída, devolve '' em vez de arriscar.
function auditTarget(r, d) {
  const a = num(r.acao);
  const o = num(r.origem);
  const v = num(r.alvo);
  const node = num(r.node);
  const local = !node || node === d.self;
  const known = !local && !!stationByNode(d.stations, node);
  const zone = zoneName(d.zones, v);
  // Saída de uma placa: o nome da zona ligada nela, se houver.
  const output = (tipo) => {
    const z = arr(d.zones).find((x) => num(x.node) === (local ? d.self : node) && num(x.index) === v && num(x.tipo) === tipo);
    return z ? zoneName(d.zones, z.id) : (tipo ? 'saída ' : 'válvula ') + (v + 1);
  };
  const valve = output(0);
  if (a === 16) return zone;
  if (a === 14) {
    const p = o === 1 && byId(d.programs, v);
    if (p) return 'programa das ' + minToTime(p.startMinute);
    if ((o === 2 || o === 13) && !node && v) return logGroup(d.groups, v);
    // Com seq, o alvo é o motivo da recusa de um pacote de rádio.
    return o === 6 || (o === 9 && v) || (node && v && !num(r.seq)) ? zone : '';
  }
  if (a === 10) return o === 2 ? 'janela de manutenção ' + (v ? 'aberta' : 'fechada') : v ? '' : 'normalizada';
  if (a === 2) return valve;
  if (a === 3 || a === 4) return local ? output(1) : known && v ? zone : '';
  if (a > 1) return '';
  if (o === 10 || (o === 6 && node)) return zone;
  if (o === 9) return node && v ? zone : '';
  if (o === 3) return a === 0 ? zone : v ? '' : valve;
  if ((o === 2 || o === 13) && !node) return v ? logGroup(d.groups, v) : 'tudo';
  return local ? valve : known && v ? zone : '';
}
function paintLog(d) {
  const { rows, stations } = d;
  let tipo = '';
  const opts = (l) => '<option value="">Todas</option>' + l.map((x, i) => `<option value="${i}">${x}</option>`).join('');
  put(`<div class="pills">${pill('data-tipo=""', 'Todos', true)}${pill('data-tipo="comandos"', 'Comandos')}${pill('data-tipo="alertas"', 'Alertas')}</div>
    <div class="card form">
      <div class="frow">
        <label class="fld"><span class="flbl">Origem</span><select class="finput" id="log-orig">${opts(ORIGENS_LABEL)}</select></label>
        <label class="fld"><span class="flbl">Ação</span><select class="finput" id="log-acao">${opts(ACOES_LABEL)}</select></label>
      </div>
      <label class="fld"><span class="flbl">Estação</span><select class="finput" id="log-node"><option value="">Todas</option>${arr(stations).map((s) => `<option value="${num(s.node)}">${stationName(stations, s.node)}</option>`).join('')}</select></label>
      <div class="btnrow"><a class="btn ghost sm" href="${API}/audit?fmt=csv&n=500" download="audit.csv">Exportar CSV</a><a class="btn ghost sm" href="${API}/audit?fmt=json&n=500" download="audit.json">Exportar JSON</a></div>
    </div>
    <div class="list" id="log-list"></div>`);
  const draw = () => {
    const ok = (id, v) => !$(id).value || num($(id).value) === num(v);
    $('log-list').innerHTML = rows
      .filter((r) => ok('log-orig', r.origem) && ok('log-acao', r.acao) && ok('log-node', r.node) && (!tipo || LOG_FILTROS[tipo].includes(num(r.acao))))
      .map((r) => [r, auditTarget(r, d)])
      .map(([r, alvo]) => `<div class="log-row"><span class="log-ts">${fmtEpoch(r.ts)}</span><div class="log-row-main">
        <span class="log-ac">${ACOES_LABEL[num(r.acao)] || 'ação ' + num(r.acao)}${alvo && ' · ' + alvo}</span>
        <span class="sub">${ORIGENS_LABEL[num(r.origem)] || 'origem ' + num(r.origem)} · ${placeName(stations, r.node, d.self)} · ${RESULTADOS_LABEL[num(r.resultado)] || '—'}</span></div></div>`)
      .join('') || `<div class="empty">${rows.length ? 'Nenhum registro com esses filtros.' : 'Nenhum registro.'}</div>`;
  };
  on('select', draw, 'change');
  on('[data-tipo]', (b) => {
    tipo = b.dataset.tipo;
    view.querySelectorAll('[data-tipo]').forEach((x) => {
      x.classList.toggle('active', x === b);
      x.setAttribute('aria-pressed', x === b);
    });
    draw();
  });
  draw();
}

// ===== Menu "Mais" =====
// ===== Histórico de irrigações, do registro de eventos do gateway =====
const HIST_DAYS = 14;
const AUDIT_N = 250;
// Zona que o registro abriu, ou 0. O registro do comando e o da estação contam uma vez só.
function openings(rows, d) {
  const last = {};
  return arr(rows).filter((r) => [0, 3].includes(num(r.acao)) && !num(r.resultado) && num(r.ts)).sort((a, b) => a.ts - b.ts).flatMap((r) => {
    const node = num(r.node) || d.self;
    const label = auditTarget(r, d);
    if (!label) return [];
    const byOut = arr(d.zones).find((z) => num(z.node) === node && num(z.index) === num(r.alvo) && (num(z.tipo) === 1) === (num(r.acao) === 3));
    const z = label === zoneName(d.zones, r.alvo) ? byId(d.zones, r.alvo) : byOut && label === zoneName(d.zones, byOut.id) ? byOut : null;
    if (!z || r.ts - (last[z.id] || 0) < 60) return [];
    last[z.id] = r.ts;
    return [{ zone: num(z.id), ts: num(r.ts), day: Math.floor(r.ts / 86400) }];
  });
}
const histBar = (n, max) => `<svg class="hbar" width="100%" height="10" aria-hidden="true"><rect width="${max ? Math.round((n / max) * 100) : 0}%" height="10" rx="4"/></svg>`;
const histRow = (l, sub, n, max) => `<div class="hrow"><div class="hlbl">${l}${sub ? `<div class="sub">${sub}</div>` : ''}</div>${histBar(n, max)}<b class="hval">${n}</b></div>`;
function daysHtml(d) {
  const times = arr(d.rows).map((r) => num(r.ts)).filter(Boolean);
  if (!times.length) return '<div class="card"><div class="sub">O gateway ainda não tem registros.</div></div>';
  const first = Math.min(...times);
  const today = Math.floor(d.now / 86400);
  // Antes do primeiro registro não há dado: o dia não aparece, em vez de aparecer com zero.
  const from = Math.max(Math.floor(first / 86400), today - HIST_DAYS + 1);
  const list = openings(d.rows, d).filter((o) => o.day >= from);
  const count = (l, key) => l.reduce((m, o) => m.set(o[key], (m.get(o[key]) || 0) + 1), new Map());
  const days = count(list, 'day');
  const maxDay = Math.max(0, ...days.values());
  const names = (day) => [...count(list.filter((o) => o.day === day), 'zone')].map(([id, n]) => zoneName(d.zones, id) + (n > 1 ? ` (${n})` : '')).join(', ');
  const dayRows = [];
  for (let day = today; day >= from; day--) {
    const dt = new Date(day * 86400000);
    dayRows.push(histRow(`${DIAS[dt.getUTCDay()]} ${dmy(dt).slice(0, 5)}`, names(day), days.get(day) || 0, maxDay));
  }
  return `<div class="card"><h2 class="name">Aberturas por dia</h2>${dayRows.join('')}
    <div class="sub">Dos registros do gateway, desde ${fmtEpoch(Math.max(first, from * 86400))}. Zonas de grupos ligadas à placa do gateway podem não aparecer.</div></div>`;
}

// Tempo aberta e partidas: contadas no gateway, por zona.
const hoursTxt = (s) => { const m = Math.floor(num(s) / 60); return m < 60 ? m + ' min' : Math.floor(m / 60) + ' h ' + p2(m % 60) + ' min'; };
const startsTxt = (n) => num(n) + (num(n) === 1 ? ' partida' : ' partidas');
function zonesUseHtml(d) {
  const last = openings(d.rows, d).reduce((m, o) => m.set(o.zone, o.ts), new Map());
  const line = (l, v, n) => `<div class="list-row"><div class="ainfo"><div class="amsg">${l}</div>${n ? `<div class="sub">${n}</div>` : ''}</div><b>${v}</b></div>`;
  return d.zones.map((z) => {
    const id = num(z.id);
    const u = byId(d.usage, id);
    const days = arr(u && u.dias);
    return `<div class="card" data-askhere><div class="name">${zoneName(d.zones, id)}</div>
      ${last.has(id) ? `<div class="sub">Última abertura ${fmtEpoch(last.get(id))}</div>` : ''}
      ${!u ? '' : line('Hoje', hoursTxt(days[0]))
        + line('Últimos 7 dias', hoursTxt(days.reduce((a, b) => a + num(b), 0)))
        + line(num(u.desde) ? 'Desde ' + fmtEpoch(u.desde) : 'Parcial', hoursTxt(u.parcialS), startsTxt(u.parcialPartidas))
        + line('Total', hoursTxt(u.totalS), startsTxt(u.partidas))
        + (num(u.parcialS) || num(u.parcialPartidas) ? `<button class="btn ghost sm" data-uzero="${id}">Zerar parcial</button>` : '')}
    </div>`;
  }).join('') || '<div class="empty">Nenhuma zona configurada.</div>';
}
async function loadHistorico() {
  const [rows, zones, stations, ov, time, usage] = await Promise.all([
    getJson(`/audit?fmt=json&n=${AUDIT_N}`, 25000), getJson('/zones'), get('/stations', [], 60000), get('/overview', {}, 30000), get('/time', null, 600000), get('/usage', [], 0)]);
  setClock(ov, time);
  return { rows, usage: arr(usage), zones: arr(zones), stations, programs: [], self: num(ov.selfNode), now: gwNow().getTime() / 1000 };
}
function paintHistorico(d) {
  if (!put(`<p class="screen-sub">As horas são o tempo em que o gateway manteve cada zona aberta. Válvula emperrada ou motor parado também conta.</p>${daysHtml(d)}${zonesUseHtml(d)}`)) return;
  on('[data-uzero]', (b) => ask(b, `Zerar a contagem parcial de ${(byId(d.zones, b.dataset.uzero) || {}).name || 'desta zona'}? O total não muda.`, 'Zerar', () => run('/usage/reset', { id: num(b.dataset.uzero) }, 'Contagem parcial zerada.')));
}

const MENU = [
  ['historico', 'Horas e aberturas de cada válvula e motor'],
  ['acionamento', 'Botões, chaves e boias que abrem zonas'],
  ['grupos', 'Sequência de bomba e regras de bloqueio'],
  ['niveis', 'Bomba ligada pela boia do reservatório'],
  ['meteo', 'Suspender a rega quando vai chover'],
  ['sensores', 'Leituras e nomes, no gateway e nas estações'],
  ['gpo', 'Motores, relés e válvulas latch'],
  ['auditlog', 'Histórico de ações e eventos'],
  ['radio', 'Sinal de rádio das estações e cobertura'],
  ['wifi', 'Conectar o gateway a uma rede local'],
  ['remoto', 'Controlar a fazenda de longe pelo aplicativo'],
  ['horario', 'Fonte da hora e fuso'],
  ['sistema', 'Backup, restauração e Bluetooth'],
];
function paintMais() {
  put(MENU.map(([k, s]) => `<div class="card navrow" data-sub="${k}" ${BTN}><div class="navinfo"><div class="name">${SCREENS[k].sub}</div><div class="sub">${s}</div></div><span class="chev">›</span></div>`).join(''));
  on('[data-sub]', (c) => { nav(c.dataset.sub); });
}

// ===== Sistema (backup, restauração, Bluetooth) =====
async function downloadBackup() {
  try {
    const r = await rawFetch(API + '/export');
    if (!r.ok) throw new Error('erro ' + r.status);
    const text = await r.text();
    if (text[0] !== '{') throw new Error('resposta vazia ou inválida');
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([text], { type: 'application/json' }));
    a.download = 'irrigacao-backup.json';
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(a.href);
    // O gateway omite estas quando o arquivo já não cabe no buffer dele.
    const c = ((JSON.parse(text).clients || [])[0] || {}).config || {};
    const out = Object.keys(RESTORE).filter((k) => ['regrasClima', 'nomesSensores', 'clima', 'entradas'].includes(k) && !c[k]).map((k) => RESTORE[k]);
    toast(out.length ? `Backup baixado, mas sem ${out.join(' e ')}: não couberam no arquivo.` : 'Backup baixado.', !!out.length);
  } catch (e) {
    toast('Falha ao gerar o backup: ' + netMsg(e), true);
  }
}
// Erro de rede do navegador vem em inglês e não ajuda ("Failed to fetch").
const netMsg = (e) => (e.name === 'TypeError' || e.name === 'AbortError' ? 'sem resposta do gateway' : e.message);

// Seções que o /import devolve: número de itens de cada e, em mantidos, as que o arquivo não trazia.
const RESTORE = {
  zonas: 'zonas', programas: 'programas', intertravamentos: 'intertravamentos', grupos: 'grupos', niveis: 'controles de nível',
  remoteButtons: 'botões', regrasClima: 'regras de clima', nomesSensores: 'nomes de sensores',
  clima: 'localização do clima', entradas: 'modos das entradas',
};
function restoredMsg(b) {
  const kept = arr(b.mantidos);
  const ks = Object.keys(RESTORE);
  const done = ks.filter((k) => !kept.includes(k)).map((k) => `${RESTORE[k]} ${num(b[k])}`).join(', ');
  const old = ks.filter((k) => kept.includes(k)).map((k) => RESTORE[k]).join(', ');
  return `Restaurado: ${done || 'nada'}.` + (old ? ` O arquivo não traz ${old}: ficou como estava.` : '');
}

async function restoreBackup(file) {
  try {
    const text = await file.text();
    if (text.trim()[0] !== '{') throw new Error('o arquivo não é um backup .json');
    const r = await rawFetch(API + '/import', { method: 'POST', body: text });
    const b = await r.json().catch(() => ({}));
    if (!r.ok || !b.ok) throw new Error(b.error || arr(b.errors)[0] || 'o gateway recusou (' + r.status + ')');
    Object.values(cache).forEach((c) => (c.at = 0));
    toast(restoredMsg(b));
  } catch (e) {
    toast('Falha ao restaurar: ' + netMsg(e), true);
  }
}

function paintSistema() {
  put(`<div class="card form">
      <h2 class="name">Nome da fazenda</h2>
      ${field('Nome', 'farm', ($('farmName').textContent === 'Gateway' ? '' : $('farmName').textContent), 'data-maxb="23" id="farmEdit" placeholder="Ex.: Bela Vista"')}
      <button class="btn solid big" data-farm>Salvar nome</button>
    </div>
    <div class="card">
      <h2 class="name">Backup</h2>
      <p class="sub">Salva a configuração completa: chave da rede, estações, zonas, programas, intertravamentos, grupos, controles de nível, botões e modos das entradas, clima e nomes de sensores. Guarde o arquivo em local seguro, porque ele contém a chave da rede.</p>
      <button class="btn solid big" data-dl>Baixar backup (.json)</button>
    </div>
    <div class="card">
      <h2 class="name">Restaurar</h2>
      <p class="sub">Substitui zonas, programas, intertravamentos, grupos, controles de nível, botões e modos das entradas, clima e nomes de sensores pelos do arquivo. O que o arquivo não trouxer fica como está. Se algo no arquivo for inválido, nada muda. A chave da rede e a lista de estações não mudam, e o gateway não reinicia. Uma estação cujas entradas mudem recebe a configuração por rádio.</p>
      <div class="file-pick-row"><span class="file-pick-name" role="status">Nenhum arquivo</span><button class="file-pick-btn" data-pick="restoreFile">Escolher .json</button></div>
      <input type="file" id="restoreFile" accept=".json,application/json" hidden>
      <button class="btn outline big" data-restore>Restaurar backup</button>
    </div>
    <div class="card">
      <h2 class="name">Bluetooth</h2>
      <p class="sub">Liga o Bluetooth por alguns minutos para emparelhar com o aplicativo. O Wi-Fi e este painel ficam fora do ar nesse tempo e voltam sozinhos.</p>
      <div class="btnrow" data-askhere>${[5, 10, 15].map((m) => `<button class="btn outline sm" data-ble="${m}">${m} min</button>`).join('')}</div>
    </div>`);
  const file = $('restoreFile');
  on('[data-farm]', async () => {
    const nome = $('farmEdit').value.trim();
    if (!nome) return toast('Digite o nome da fazenda.', true);
    if ((await post('/farm-name', { nome }, 'Nome salvo.')).ok) $('farmName').textContent = nome;
  });
  on('[data-dl]', downloadBackup);
  on('[data-restore]', (b) => {
    if (!file.files[0]) return toast('Escolha o arquivo .json antes de restaurar.', true);
    ask(b, 'Restaurar este backup? As zonas, os programas e as regras atuais serão substituídos pelos do arquivo.', 'Restaurar', () => restoreBackup(file.files[0]));
  });
  on('[data-ble]', (b) => ask(b, `O painel fica fora do ar por ${b.dataset.ble} min. Continuar?`, 'Ligar Bluetooth', () =>
    post('/system/ble-window', { minutes: num(b.dataset.ble) }, `Bluetooth ligado por ${b.dataset.ble} min. Depois, reconecte ao Wi-Fi do gateway.`)));
}

// ===== Sinal de rádio (enlace + cobertura) =====
function malhaCardsHtml(list) {
  return arr(list).map((s) => {
    const q = s.heard === false || s.snrQuarterDb == null ? 'gray">Sem dados' : num(s.snrQuarterDb) >= 24 ? 'green">Bom' : num(s.snrQuarterDb) >= 8 ? 'amber">Regular' : 'red">Fraco';
    const cell = (l, v) => `<div class="stat-cell"><div class="lbl">${l}</div><div class="val">${v}</div></div>`;
    return `<div class="card">
      <div class="sens-hdr"><span class="name">${stationName([s], s.node)}</span><span class="chip ${q}</span></div>
      <div class="stat-grid">${cell('SNR', snrTxt(s))}${cell('RSSI', rssiTxt(s))}${cell('Bateria', fmtVolts(s.vbatCentiV))}</div>
    </div>`;
  }).join('') || '<div class="empty">Nenhuma estação conhecida.</div>';
}

const COV_ROLES = ['Estação', 'Gateway', 'Repetidor', 'Serviço'];
function coberturaTableHtml(rows) {
  const list = arr(rows);
  return `<div class="cov-hdr" data-askhere><span class="sub">${plural(list.length, 'medição').replace('çãos', 'ções')}</span>${list.length ? '<button class="btn ghost sm" id="cov-clear">Limpar</button>' : ''}</div>
    <div class="list">${list.map((r) => `<div class="cov-row">
      <div class="cov-main"><div class="cov-name">${nodeHex(r.no)} · ${COV_ROLES[num(r.role)] || 'papel ' + num(r.role)}</div>
        ${r.coord ? `<div class="sub">${fmtCoord(num(r.lat) / 1e7, num(r.lon) / 1e7)}</div>` : ''}</div>
      <div class="cov-right"><div class="cov-metric">${dec(r.snr / 4, 1)} dB · ${num(r.rssi)} dBm</div><div class="sub">${fmtSince(r.idadeS)}</div></div>
    </div>`).join('') || '<div class="empty">Nenhuma medição de cobertura recebida.</div>'}</div>`;
}
const radioSegHtml = (sel) => `<div class="segrow">${seg('data-radioseg="enlace"', 'Estações', sel !== 'cobertura')}${seg('data-radioseg="cobertura"', 'Cobertura', sel === 'cobertura')}</div>`;

let signalSeg = 'enlace'; // 'enlace' | 'cobertura'
const loadRadio = () => getJson(signalSeg === 'cobertura' ? '/survey' : '/stations');
function paintRadio(rows) {
  if (!put(radioSegHtml(signalSeg) + `<div class="full"><span class="flbl">SNR e RSSI${infoBtn('sinal')}</span>${infoTxt('sinal')}</div>` + (signalSeg === 'cobertura' ? coberturaTableHtml(rows) : malhaCardsHtml(rows)))) return;
  on('[data-radioseg]', (b) => {
    signalSeg = b.dataset.radioseg;
    nav('radio');
  });
  on('#cov-clear', (b) => ask(b, 'Apagar todas as medições de cobertura?', 'Apagar', () => run('/survey/clear', {}, 'Medições apagadas.')));
}

// ===== Rede Wi-Fi (gateway) — endpoints /api/node/wifi/* =====
let wfEnabled = false;
let wfNet = null; // rede escolhida { ssid, secure }
let wfTimer = null;
let wfGen = 0; // muda a cada ação ou saída da tela: resposta antiga é descartada
let wfFails = 0;

function wfClearTimers() {
  wfGen++;
  clearTimeout(wfTimer);
}
// Nunca lança: falha de rede vira ok=false.
async function wfCall(path, body) {
  try {
    const r = await rawFetch('/api/node/wifi' + path, body && { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
    return { ok: r.ok, status: r.status, body: await r.json().catch(() => ({})) };
  } catch (e) {
    return { ok: false, status: 0, body: { errors: ['sem resposta do gateway'] } };
  }
}
const wfErr = (r) => arr(r.body.errors).join('; ') || (r.status === 403 ? 'portal fechado. Pressione o botão do gateway.' : 'o gateway recusou (' + r.status + ')');
// Comando Wi-Fi: devolve true se deu certo e a tela ainda é a mesma.
async function wfPost(path, body, okMsg) {
  const g = wfGen;
  const r = await wfCall(path, body);
  if (!r.ok) toast('Falha: ' + wfErr(r), true);
  else if (okMsg) toast(okMsg);
  return r.ok && g === wfGen;
}
function wfLater(fn, g) {
  wfTimer = setTimeout(() => (document.hidden ? wfLater(fn, g) : fn(g)), 1500);
}

// x: { scan, nets, conn, busy, saved } — scan: buscando; conn: SSID conectado; busy: SSID em conexão; saved: SSID à espera de reinício.
function wfRender(x) {
  const bars = (rssi) => `<span class="wf-bars" role="img" aria-label="${rssi >= -65 ? 'sinal bom' : rssi >= -80 ? 'sinal regular' : 'sinal fraco'}">${[-200, -80, -65].map((m, i) => `<span class="wf-bar b${i + 1}${rssi >= m ? ' on' : ''}"></span>`).join('')}</span>`;
  const wait = (t) => `<div class="card wf-ctr"><div class="wf-spin"></div>${t}</div>`;
  let body = '';
  if (x.busy) body = wait('Conectando a ' + esc(x.busy) + '…');
  else if (x.saved) {
    body = `<div class="card wf-ctr" data-askhere>Rede ${esc(x.saved)} salva. Falta reiniciar o gateway para ele se conectar.
      <div class="btnrow"><button class="btn solid sm" data-wfreboot>Reiniciar agora</button></div></div>`;
  }
  else if (!wfEnabled) body = '<div class="empty">Ative o Wi-Fi para buscar redes próximas.</div>';
  else if (x.scan) body = wait('Buscando redes próximas…');
  else {
    body = `<div class="sec-hdr"><h2>Redes disponíveis</h2><button class="btn ghost sm" data-wfscan>Buscar</button></div>` +
      (arr(x.nets).map((n, i) => {
        const conn = n.ssid === x.conn;
        const exp = wfNet && wfNet.ssid === n.ssid;
        return `<div class="card wf-net${conn ? ' conn' : ''}">
          <div class="wf-net-row" data-wfnet="${i}" data-askhere ${BTN}>${bars(num(n.rssi))}<span class="wf-netname">${esc(n.ssid)}</span>${conn ? '<span class="chip green">Conectado</span>' : ''}</div>
          ${exp ? `<div class="form"><input type="password" id="wfPsk" class="finput" placeholder="Senha (mín. 8 caracteres)" aria-label="Senha da rede" autocomplete="off">
            <div class="btnrow"><button class="btn ghost sm" data-wfno>Cancelar</button><button class="btn solid sm" data-wfgo>Conectar</button></div></div>` : ''}
        </div>`;
      }).join('') || '<div class="empty">Nenhuma rede encontrada. Aproxime o gateway do roteador e busque de novo.</div>');
  }
  put(togRow('data-wftog data-askhere', `Wi-Fi do gateway<span class="sub">${wfEnabled ? (x.conn ? 'conectado a ' + esc(x.conn) : 'ativado') : 'desativado'}</span>`, wfEnabled) + body);
  on('[data-wftog]', (b) => (wfEnabled ? ask(b, 'Desativar o Wi-Fi? Se você acessa o painel pela rede local, a conexão cai.', 'Desativar', () => wfToggle(false)) : wfToggle(true)));
  on('[data-wfscan]', wfScan);
  on('[data-wfreboot]', (b) => ask(b, 'Reiniciar o gateway? A bomba e as válvulas abertas são fechadas antes. O painel volta no endereço da rede ' + x.saved + '.', 'Reiniciar', async () => {
    const r = await rawFetch('/api/node/node/reboot', { method: 'POST' }).catch(() => null);
    toast(r && r.ok ? 'Reiniciando o gateway. Aguarde até 2 minutos.' : 'O gateway não reiniciou. Tente de novo.', !(r && r.ok));
  }));
  on('[data-wfnet]', (el) => {
    const n = x.nets[num(el.dataset.wfnet)];
    if (n.ssid === x.conn) {
      return ask(el, 'Esquecer a rede ' + n.ssid + '? O gateway se desconecta dela.', 'Esquecer', async () => {
        if (await wfPost('/forget', {}, 'Rede esquecida.')) wfScan();
      });
    }
    wfNet = wfNet && wfNet.ssid === n.ssid ? null : n;
    if (wfNet && !num(n.secure)) return wfConnect('', x);
    wfRender(x);
    if ($('wfPsk')) $('wfPsk').focus();
  });
  on('[data-wfno]', () => { wfNet = null; wfRender(x); });
  on('[data-wfgo]', () => {
    const psk = $('wfPsk').value;
    if (psk.length < 8) return toast('A senha precisa ter ao menos 8 caracteres.', true);
    wfConnect(psk, x);
  });
}

async function wfToggle(enabled) {
  if (!(await wfPost('/toggle', { enabled }, enabled ? 'Wi-Fi ativado.' : 'Wi-Fi desativado.'))) return;
  wfEnabled = enabled;
  if (enabled) wfScan();
  else wfRender({});
}
async function wfScan() {
  wfClearTimers();
  wfNet = null;
  const g = wfGen;
  wfRender({ scan: true });
  if (await wfPost('/scan', {})) wfPollScan(g);
  else if (g === wfGen) wfRender({ nets: [] });
}
async function wfPollScan(g) {
  const r = await wfCall('/scan');
  if (g !== wfGen) return;
  if (r.ok && r.body.scanning) return wfLater(wfPollScan, g);
  const st = r.ok ? await wfCall('') : r;
  if (g !== wfGen) return;
  if (!r.ok) toast('Falha: ' + wfErr(r), true);
  wfRender({ nets: arr(r.body.networks), conn: (st.ok && st.body.connectedSsid) || null });
}
async function wfConnect(psk, back) {
  wfClearTimers();
  wfFails = 0;
  const g = wfGen;
  const ssid = wfNet.ssid;
  wfRender({ busy: ssid });
  if (await wfPost('/connect', { ssid, psk })) wfPollConnect(g, ssid, back);
  else if (g === wfGen) wfRender(back);
}
async function wfPollConnect(g, ssid, back) {
  const r = await wfCall('/connect');
  if (g !== wfGen) return;
  const s = r.body.state;
  // O rádio troca de canal ao conectar: tolera falhas seguidas por uns 30 s.
  if (r.ok ? s === 'connecting' || s === 'idle' : ++wfFails < 20) return wfLater(() => wfPollConnect(g, ssid, back), g);
  if (r.ok && s === 'success') {
    toast('Conectado a ' + ssid + '.');
    wfScan();
  } else if (r.ok && s === 'restart') {
    wfRender({ saved: ssid });
  } else {
    toast('Falha ao conectar: ' + (r.ok ? r.body.error || 'verifique a senha e tente de novo' : wfErr(r)), true);
    wfRender(back);
  }
}
async function paintWifi() {
  wfClearTimers();
  wfNet = null;
  const g = wfGen;
  const r = await wfCall('');
  if (g !== wfGen) return;
  if (!r.ok) toast('Falha: ' + wfErr(r), true);
  wfEnabled = r.ok && !!r.body.enabled;
  if (wfEnabled) wfScan();
  else wfRender({});
}

// ===== Acesso remoto (MQTT) =====
// `estado` de /mqtt → [cor do chip, rótulo, o que fazer].
const REMOTO_ESTADO = {
  desligado: ['gray', 'Desligado', ''],
  sem_wifi: ['amber', 'Sem Wi-Fi', 'O gateway precisa de uma rede Wi-Fi com internet (Mais › Rede Wi-Fi).'],
  sem_hora: ['amber', 'Sem hora certa', 'Sem a hora certa não dá para conferir o certificado do servidor. Conecta sozinho quando a hora chegar.'],
  conectando: ['amber', 'Conectando…', ''],
  conectado: ['green', 'Conectado', ''],
  senha_recusada: ['red', 'Senha recusada', 'O servidor não aceitou o usuário ou a senha.'],
  servidor_ausente: ['red', 'Servidor não encontrado', 'Confira o endereço, a porta e a internet do gateway.'],
  certificado_invalido: ['red', 'Certificado inválido', 'O certificado do servidor venceu ou é de outro endereço. O gateway não envia a senha.'],
  conexao_perdida: ['amber', 'Conexão perdida', 'O gateway tenta de novo sozinho.'],
  sem_memoria: ['red', 'Pausado por pouca memória', 'A irrigação continua. O gateway tenta de novo em 10 min.'],
};
// Endereço colado inteiro: tira wss:// e o que vem depois da barra.
const cleanHost = (v) => String(v || '').trim().replace(/^[a-z]+:\/\//i, '').replace(/\/.*$/, '');
// Nome ou IPv4, como MqttConfig::validHost(). Devolve o erro ou ''.
function hostError(h) {
  if (/:.*:|[[\]]/.test(h)) return 'Servidor: IPv6 não é aceito. Use um nome ou um IP como 192.168.0.10.';
  if (h.includes(':')) return 'Servidor: tire o ":" e o número do fim. A porta tem um campo próprio.';
  if (/^[\d.]+$/.test(h)) return /^\d{1,3}(\.\d{1,3}){3}$/.test(h) && h.split('.').every((n) => n <= 255) ? '' : 'Servidor: IP inválido. São 4 números de 0 a 255, como 192.168.0.10.';
  return h.length < 64 && /^[a-z0-9][a-z0-9.-]*$/i.test(h) ? '' : 'Servidor: use só o nome ou o IP, sem espaços.';
}
const RAW = 'autocapitalize="none" autocorrect="off" spellcheck="false" autocomplete="off"';
const remotoBody = (r) => ({ ativo: !!r.ativo, servidor: cleanHost(r.servidor), porta: num(r.porta), usuario: String(r.usuario || '').trim() });

function paintRemoto(r) {
  const [cls, txt, tip] = REMOTO_ESTADO[r.estado] || ['gray', 'Estado desconhecido', ''];
  const kv = (k, v) => `<div class="fp-kv"><span class="k">${k}</span><span class="v">${v}</span></div>`;
  const ready = r.servidor && r.usuario && r.temSenha;
  const html = `<p class="screen-sub">Controla a fazenda de qualquer lugar, pelo aplicativo no celular. Sem internet, a irrigação e este painel continuam funcionando.</p>
    <div class="card form">
      <div class="mt-cardhdr"><h2 class="name">Conexão com o servidor</h2>${switchBtn('data-rmtog', 'Acesso remoto ligado', r.ativo)}</div>
      <div role="status"><span class="chip ${cls}">${txt}${r.estado === 'conectado' ? ' ' + fmtSince(r.haS) : ''}</span>${tip ? `<div class="sub mt10">${tip}</div>` : ''}</div>
    </div>
    <div class="card form">
      ${kv('Servidor', r.servidor ? esc(r.servidor) + ' · porta ' + num(r.porta) : '—')}${kv('Usuário', esc(r.usuario || '—'))}${kv('Senha', r.temSenha ? 'salva' : 'nenhuma')}
      <button class="btn ${ready ? 'ghost sm' : 'solid big'}" data-rmcfg>${ready ? 'Alterar' : 'Configurar'}</button>
    </div>`;
  if (!put(html)) return;
  on('[data-rmcfg]', () => remotoForm(data));
  on('[data-rmtog]', () => {
    if (!data.ativo && !ready) return remotoForm(data);
    return run('/mqtt', { ...remotoBody(data), ativo: !data.ativo }, data.ativo ? 'Acesso remoto desligado.' : 'Acesso remoto ligado.');
  });
}

function remotoForm(r) {
  const old = remotoBody(r);
  // Outro servidor, porta ou usuário: o gateway descarta a senha guardada.
  const needsPass = (st) => {
    const b = remotoBody(st);
    return !r.temSenha || ['servidor', 'porta', 'usuario'].some((k) => b[k] !== old[k]);
  };
  const hint = (st) => (needsPass(st) ? (r.temSenha ? 'Digite a senha de novo: o servidor, a porta ou o usuário mudou.' : 'Digite a senha.') : 'Há uma senha salva. Deixe em branco para mantê-la.');
  openForm({
    back: 'Acesso remoto',
    title: 'Configurar acesso remoto',
    st: { ...old, porta: old.porta || 8883, ativo: r.ativo || !r.temSenha, senha: '' },
    html: (st) => `<div class="card form">
        ${togRow('data-tog="ativo"', 'Acesso remoto ligado', st.ativo)}
        ${field('Servidor (nome ou IP)', 'servidor', st.servidor, RAW + ' inputmode="url" placeholder="Ex.: mqtt.minhafazenda.com.br"')}
        ${field('Porta', 'porta', st.porta, numAttr(1, 65535))}
        ${field('Usuário', 'usuario', st.usuario, RAW + ' maxlength="32"')}
        ${field('Senha', 'senha', st.senha, 'type="password" autocomplete="new-password" data-maxb="64"')}
        <div class="sub" id="rmHint">${hint(st)}</div>
      </div>
      <p class="screen-sub">Use o mesmo usuário e a mesma senha no aplicativo. Ao trocar a senha, mude primeiro aqui e depois em cada celular.</p>`,
    wire: (draw, st) => on('[data-f]', () => ($('rmHint').textContent = hint(st)), 'input'),
    check(st) {
      const b = remotoBody(st);
      const e = [];
      if (b.ativo && !b.servidor) e.push('Informe o servidor.');
      else if (b.servidor && hostError(b.servidor)) e.push(hostError(b.servidor));
      if (!Number.isInteger(b.porta) || b.porta < 1 || b.porta > 65535) e.push('A porta deve ficar entre 1 e 65535.');
      if ((b.ativo || b.usuario) && !/^[a-z0-9_]{3,32}$/.test(b.usuario)) e.push('Usuário: 3 a 32 letras minúsculas, números ou _.');
      if (b.ativo && !st.senha && needsPass(st)) e.push('Digite a senha.');
      return e;
    },
    save: (st) => ['/mqtt', { ...remotoBody(st), ...(st.senha ? { senha: st.senha } : {}) }, 'Acesso remoto salvo.'],
  });
}

// ===== Horário =====
const TZ_PRESETS = [
  ['Brasília / São Paulo', '<-03>3'],
  ['Manaus', '<-04>4'],
  ['Rio Branco', '<-05>5'],
  ['Fernando de Noronha', '<-02>2'],
  ['UTC', 'GMT0'],
];

async function loadHorario() {
  const [t, stations] = await Promise.all([getJson('/time'), get('/stations', [], 30000)]);
  return { t: t || {}, stations };
}
function paintHorario({ t, stations }) {
  setClock(t, t);
  const preset = TZ_PRESETS.find((p) => p[1] === t.tz);
  const now = gwNow();
  const sync = t.lastSyncS == null || t.lastSyncS < 0 ? 'nunca' : fmtSince(t.lastSyncS);
  const kv = (k, v) => `<div class="fp-kv"><span class="k">${k}</span><span class="v">${v}</span></div>`;
  put(`<div class="card form">
      <h2 class="name">Relógio do gateway</h2>
      ${kv('Agora', clockOff == null ? 'sem hora' : dmy(now) + ' ' + hhmm(now))}
      ${kv('Fuso', esc(preset ? preset[0] : t.tzLabel || '—') + ' · ' + gmtLabel(t.tz))}
      <div class="segrow">${seg('data-src="ntp"', 'Automática (internet)', t.source === 'ntp')}${seg('data-src="manual"', 'Manual', t.source !== 'ntp')}</div>
      <div class="form" id="srcNtp">
        ${kv('Servidor', esc(t.ntpServer || '—'))}${kv('Última sincronização', sync)}
        ${t.staUp ? '<button class="btn outline sm" data-sync>Sincronizar agora</button>' : '<div class="sub">O gateway não está em uma rede Wi-Fi com internet.</div>'}
      </div>
      <div class="form" id="srcMan">
        <div class="frow dt"><label class="fld"><span class="flbl">Data</span><input class="finput" type="date" id="mDate" value="${now.toISOString().slice(0, 10)}"></label>
        <label class="fld"><span class="flbl">Hora</span><input class="finput" type="time" id="mTime" value="${hhmm(now)}"></label></div>
        <button class="btn solid sm" data-setman>Definir data e hora</button>
      </div>
    </div>
    <div class="card form"><h2 class="name">Fuso horário</h2><div class="tzlist">${TZ_PRESETS.map(([l, z]) => `<button class="tzrow${t.tz === z ? ' sel' : ''}" data-tz="${esc(z)}" aria-pressed="${t.tz === z}"><span>${l}</span><span class="gmt">${gmtLabel(z)}</span></button>`).join('')}</div></div>
    <div class="card form"><h2 class="name">Estações</h2>
      <div class="sub">Mostra se cada estação já recebeu o horário e a configuração mais recentes.</div>
      ${arr(stations).map((s) => { const [c, l] = stationSyncLabel(s.sync); return `<div class="hr-dev"><span>${stationName(stations, s.node)}</span><span class="chip ${c}">${l}</span></div>`; }).join('') || '<div class="empty">Nenhuma estação conhecida.</div>'}
    </div>`);
  const src = (s) => {
    $('srcNtp').classList.toggle('hidden', s !== 'ntp');
    $('srcMan').classList.toggle('hidden', s === 'ntp');
    view.querySelectorAll('[data-src]').forEach((b) => { b.classList.toggle('active', b.dataset.src === s); b.setAttribute('aria-pressed', b.dataset.src === s); });
  };
  src(t.source === 'ntp' ? 'ntp' : 'manual');
  on('[data-src]', (b) => src(b.dataset.src));
  on('[data-sync]', async () => { if ((await post('/time/sync', {}, 'Sincronização iniciada.')).ok) reloadIn(1500); });
  on('[data-setman]', () => {
    // A data e a hora digitadas valem no fuso do gateway, não no do celular.
    const ms = Date.parse($('mDate').value + 'T' + $('mTime').value + ':00Z');
    if (!ms) return toast('Preencha data e hora.', true);
    return run('/time', { epoch: Math.floor(ms / 1000 - tzH * 3600) }, 'Data e hora definidas.');
  });
  on('[data-tz]', (b) => run('/timezone', { tz: b.dataset.tz }, 'Fuso atualizado.'));
}

// ===== Telas =====
// sub: título quando fica dentro de "Mais"; wide: várias colunas em tela larga;
// every: intervalo de atualização (ms); poll/patch: atualização parcial sem redesenhar.
const SCREENS = {
  overview: { load: loadOverview, paint: paintOverview, every: 3000, wide: 1 },
  stations: { load: loadStations, paint: paintStations, every: 3000, wide: 1 },
  zones: { load: loadZones, paint: paintZones, every: 3000, wide: 1 },
  programs: { load: loadPrograms, paint: paintPrograms, wide: 1 },
  mais: { paint: paintMais, wide: 1 },
  acionamento: { sub: 'Acionamento', load: loadAcionamento, paint: paintAcionamento, patch: patchAcionamento, every: 3000, wide: 1 },
  grupos: { sub: 'Grupos e intertravamentos', load: loadGrupos, paint: paintGrupos, poll: () => getJson('/groups/status'), patch: patchGrupos, every: 3000, wide: 1 },
  historico: { sub: 'Contador de horas', load: loadHistorico, paint: paintHistorico, every: 60000 },
  niveis: { sub: 'Controle de nível', load: loadNiveis, paint: paintNiveis, wide: 1 },
  meteo: { sub: 'Meteorologia', load: loadMeteo, paint: paintMeteo, every: 15000, wide: 1 },
  sensores: { sub: 'Sensores', load: () => getJson('/sensors'), paint: paintSensores, patch: patchSensores, every: 3000, wide: 1 },
  gpo: { sub: 'Saídas auxiliares', load: loadZones, paint: paintGpo, every: 3000, wide: 1 },
  auditlog: { sub: 'Registro de eventos', load: loadLog, paint: paintLog },
  radio: { sub: 'Sinal de rádio', load: loadRadio, paint: paintRadio, every: 3000, wide: 1 },
  wifi: { sub: 'Rede Wi-Fi', paint: paintWifi },
  remoto: { sub: 'Acesso remoto', load: () => getJson('/mqtt'), paint: paintRemoto, every: 3000 },
  horario: { sub: 'Horário', load: loadHorario, paint: paintHorario },
  sistema: { sub: 'Sistema', paint: paintSistema },
};

// ===== Início =====
document.querySelectorAll('.tab').forEach((t) => t.addEventListener('click', () => nav(t.dataset.tab)));
$('timeBadge').addEventListener('click', () => nav('horario'));
$('toast').addEventListener('click', () => ($('toast').className = 'toast'));
document.addEventListener('pointerdown', () => (pressing = true));
['pointerup', 'pointercancel'].forEach((e) => document.addEventListener(e, () => setTimeout(() => (pressing = false), 0)));
document.addEventListener('visibilitychange', () => {
  if (document.hidden) return;
  lastDone = 0; // voltou para a frente: atualizar já
  tick();
});
document.addEventListener('keydown', (e) => {
  const t = e.target;
  if ((e.key === 'Enter' || e.key === ' ') && t.matches('div[role]')) {
    e.preventDefault();
    t.click();
  } else if (e.key === 'Escape') {
    const no = document.querySelector('.ask [data-no]');
    if (no) no.click();
    else if (sheet && !sheet.draft) closeStationSheet();
  }
});
setInterval(tick, 1000);
nav('overview');
