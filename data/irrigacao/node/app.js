const ROLE_ESTACAO = 0, ROLE_GATEWAY = 1, ROLE_REPETIDOR = 2, ROLE_SERVICO = 3;
const ROLES = ["Estação", "Gateway", "Repetidor", "Serviço"];
// Índices = enums persistidos do firmware (AuditOrigin / AuditAction / AuditResult / NackReason): só acrescentar no fim.
const ORIGENS = ["Sistema", "Programa", "Painel", "Este portal", "Botão físico", "Entrada física", "Intertravamento",
  "Limite de segurança", "Serviço", "Grupo hidráulico", "Nível", "Meteorologia", "Botoeira remota", "App"];
const ACOES = ["Abrir", "Fechar", "Teste de pulso", "Ligar saída", "Desligar saída", "Parear", "Reset de fábrica",
  "Configuração alterada", "Entrou em modo seguro", "Saiu do modo seguro", "Violação", "Reinício", "Entrou em hibernação",
  "Saiu da hibernação", "Comando rejeitado", "Acionamento", "Suspenso pela meteorologia", "Modo atualização",
  "Pedido de pareamento", "Acesso remoto pausado (pouca memória)"];
const RESULTADOS = ["", "recusado", "sem resposta"];
const MOTIVOS = ["", "bateria baixa", "excesso de comandos", "saída inexistente", "não autorizado", "versão incompatível",
  "pedido inválido", "modo seguro", "dados corrompidos", "configuração grande demais", "fragmento inválido",
  "falha ao gravar", "intertravado"];
const SVC_EVENTOS = { boot: "Ligado", select: "Cliente selecionado", client_select: "Cliente selecionado", scan: "Varredura",
  get_config: "Configuração lida", set_config_direct: "Configuração enviada", set_config_gw_unsupported: "Envio pelo gateway recusado",
  pulse: "Teste de pulso", zone: "Comando de zona", resync: "Ressincronização", approve_pair_unsupported: "Pareamento recusado",
  import_merge: "Cofre importado", import_replace: "Cofre substituído" };

// ── Utilitários ─────────────────────────────────────────────────────────────
const $ = (id) => document.getElementById(id);
const esc = (v) => String(v == null ? "" : v).replace(/[&<>"']/g, (c) => "&#" + c.charCodeAt(0) + ";");
const show = (id, on) => $(id).classList.toggle("hidden", !on);
const p2 = (n) => String(n).padStart(2, "0");
const dec = (n, casas) => n.toFixed(casas).replace(".", ",");
const nodeHex = (n) => "!" + (n >>> 0).toString(16).padStart(8, "0");
const fmtV = (centi) => (centi ? dec(centi / 100, 2) + " V" : "—");
const muted = (t) => `<span class="muted">${esc(t)}</span>`;
const later = (ms) => new Promise((r) => setTimeout(r, ms));

function fmtUptime(s) {
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  return d ? `${d} d ${h} h` : h ? `${h} h ${m} min` : m ? `${m} min` : `${s} s`;
}
function fmtLeft(s) {
  const h = Math.floor(s / 3600);
  return (h ? h + ":" + p2(Math.floor((s % 3600) / 60)) : Math.floor(s / 60)) + ":" + p2(s % 60);
}
// `local`: o log de auditoria grava a hora já no fuso do nó; os demais carimbos são UTC.
function fmtDate(epoch, local) {
  const d = new Date((epoch + (local ? new Date(epoch * 1000).getTimezoneOffset() * 60 : 0)) * 1000);
  return `${p2(d.getDate())}/${p2(d.getMonth() + 1)}/${p2(d.getFullYear() % 100)} ${p2(d.getHours())}:${p2(d.getMinutes())}`;
}

// Só toca no DOM quando algo mudou e devolve o foco ao mesmo botão.
function setHtml(el, html) {
  if (el._html === html) return;
  const sel = "button,input,select,textarea";
  const i = el.contains(document.activeElement) ? [...el.querySelectorAll(sel)].indexOf(document.activeElement) : -1;
  el._html = html;
  el.innerHTML = html;
  const again = i >= 0 && el.querySelectorAll(sel)[i];
  if (again) again.focus({ preventScroll: true });
}
// Falha de leitura: mantém o que já estava na tela; sem nada, diz que falhou.
function loadFailed(el) {
  if (!el._loaded) setHtml(el, `<span class="fp-err">Não foi possível carregar.</span>`);
  else toast("Não foi possível atualizar a lista.", true);
}
function loaded(el, html) { el._loaded = true; setHtml(el, html); }
// Clique delegado: sobrevive a qualquer redesenho.
function onClick(id, selector, fn) {
  $(id).addEventListener("click", (e) => {
    const b = e.target.closest(selector);
    if (b && !b.disabled) fn(b);
  });
}

let toastTimer;
function toast(msg, isErr) {
  const t = $("toast");
  t.textContent = msg;
  t.className = "fp-toast on" + (isErr ? " err" : "");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.className = "fp-toast"), isErr ? 8000 : 4500);
}

// Nunca rejeita: rede caída ou prazo esgotado viram { ok:false } com mensagem.
async function api(url, body, method, ms) {
  const c = new AbortController();
  const t = setTimeout(() => c.abort(), ms || 10000);
  const opts = { signal: c.signal, method: method || (body === undefined ? "GET" : "POST") };
  if (body !== undefined) opts.body = typeof body === "string" ? body : JSON.stringify(body);
  try {
    const r = await j(url, opts);
    return { ok: r.ok && r.body.ok !== false, body: r.body };
  } catch (e) {
    return { ok: false, body: { errors: ["sem resposta do dispositivo"] } };
  } finally {
    clearTimeout(t);
  }
}
const errText = (r) => (Array.isArray(r.body.errors) && r.body.errors.length ? r.body.errors.join("; ") : "o dispositivo recusou o pedido");

// Todo comando passa aqui: trava o botão, avisa sucesso ou falha.
async function cmd(btn, okMsg, failMsg, url, body, ms) {
  if (btn) btn.disabled = true;
  const r = await api(url, body === undefined ? "" : body, "POST", ms);
  if (btn) btn.disabled = false;
  if (!r.ok) toast(failMsg + ": " + errText(r), true);
  else if (okMsg) toast(okMsg);
  return r;
}

// Validação nativa do formulário + aviso com o nome do campo.
function valid(form) {
  const bad = form.querySelector("input:invalid,select:invalid,textarea:invalid");
  if (!bad) return true;
  const d = bad.closest("details");
  if (d) d.open = true;
  form.reportValidity();
  const label = bad.closest("label");
  toast((label ? label.firstChild.textContent.trim() + ": " : "") + bad.validationMessage, true);
  return false;
}

function confirmBox(id, msg, okLabel, onOk, soft) {
  const el = $(id), from = document.activeElement;
  el._html = null;
  setHtml(el, `<div class="fp-confirm${soft ? " amber" : ""}" role="alertdialog" aria-label="Confirmação"><div class="msg">${esc(msg)}</div>
    <div class="btns"><button type="button" class="btn ghost sm" data-no>Cancelar</button>
    <button type="button" class="btn ${soft ? "solid" : "danger"} sm" data-yes>${esc(okLabel)}</button></div></div>`);
  el.classList.remove("hidden");
  const close = () => { setHtml(el, ""); el.classList.add("hidden"); };
  el.querySelector("[data-no]").onclick = () => { close(); if (from && from.isConnected) from.focus(); };
  el.querySelector("[data-yes]").onclick = () => { close(); onOk(); };
  el.querySelector("[data-no]").focus();
  el.scrollIntoView({ block: "nearest" });
}

async function download(btn, url, name, what) {
  btn.disabled = true;
  const c = new AbortController();
  const t = setTimeout(() => c.abort(), 60000);
  try {
    const r = await rawFetch(url, { signal: c.signal });
    if (!r.ok) throw new Error("erro " + r.status);
    const text = await r.text();
    try { JSON.parse(text); } catch (e) { throw new Error("arquivo incompleto"); }
    const href = URL.createObjectURL(new Blob([text], { type: "application/json" }));
    const a = document.createElement("a");
    a.href = href;
    a.download = name;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(href), 5000);
    toast(what + " baixado.");
  } catch (e) {
    toast(`Falha ao baixar (${/^(erro|arq)/.test(e.message) ? e.message : "sem resposta do dispositivo"}).`, true);
  } finally {
    clearTimeout(t);
    btn.disabled = false;
  }
}
// Lê o .json escolhido; devolve { text, data } ou null (já avisou).
async function pickedJson(inputId, maxBytes) {
  const f = $(inputId).files[0];
  if (!f) { toast("Escolha um arquivo .json primeiro.", true); return null; }
  if (f.size > maxBytes) { toast(`Arquivo grande demais (máximo ${Math.floor(maxBytes / 1024)} KB).`, true); return null; }
  try {
    const text = await f.text();
    return { text, data: JSON.parse(text) };
  } catch (e) {
    toast("O arquivo não é um JSON válido.", true);
    return null;
  }
}

// ── Consulta periódica do estado ────────────────────────────────────────────
let node = null, nodeAt = 0, linkFails = 0, linkLost = false, inflight = null, zeroAsked = false;

function poll() {
  if (!inflight) inflight = doPoll().finally(() => (inflight = null));
  return inflight;
}
// Estado lido depois de agora: descarta a consulta que já estava a caminho.
async function freshPoll() {
  if (inflight) await inflight;
  return poll();
}
async function doPoll() {
  const { ok, body } = await api("/api/node/node", undefined, "GET", 5000);
  if (!ok || body.role === undefined) {
    linkLost = ++linkFails > 1; // uma resposta perdida é comum no Wi-Fi do nó: tenta de novo antes de avisar
    renderBanner();
    return false;
  }
  if (body.provisioned === false) { showWizard(); return true; }
  if (node && body.uptimeS < node.uptimeS) resetSistema(); // reiniciou: avisos antigos não valem mais
  const first = !node || node.role !== body.role;
  node = body;
  nodeAt = Date.now();
  linkFails = 0;
  linkLost = zeroAsked = false;
  renderBanner();
  if (first) applyRole();
  renderState();
  return true;
}
let looping = false, loopTimer;
async function loop() {
  if (looping || wizardShown) return;
  looping = true;
  clearTimeout(loopTimer);
  try {
    if (!document.hidden && (await poll()) && node) {
      if (curTab === "node" && node.role !== ROLE_REPETIDOR) await loadSensors();
      if (curTab === "mais" && curSub === "enlace") await loadLink();
    }
  } finally {
    looping = false;
    if (!document.hidden && !wizardShown) loopTimer = setTimeout(loop, linkFails ? 500 : 3000);
  }
}
document.addEventListener("visibilitychange", () => { if (!document.hidden) loop(); });

function renderBanner() {
  const b = $("netBanner");
  b.classList.toggle("hidden", !linkLost);
  if (!linkLost) return;
  const age = node ? Math.round((Date.now() - nodeAt) / 1000) : 0;
  b.firstElementChild.textContent = "Sem conexão com o nó";
  b.lastElementChild.textContent = node ? ` · dados de há ${age < 60 ? age + " s" : fmtUptime(age)}` : " · tentando de novo…";
}

setInterval(() => {
  if (document.hidden) return;
  renderBanner();
  if (!node) return;
  renderState();
  if (!zeroAsked && [...Array(node.numValves || 0).keys()].some((i) => isOpen(i) && remain(i) === 0)) {
    zeroAsked = true;
    poll();
  }
}, 1000);

const isOpen = (i) => !!node && ((node.valveStates >> i) & 1) === 1;
// Segundos até o fechamento automático, descontando a idade da leitura; null = o nó não informou.
function remain(i) {
  const s = Array.isArray(node.valveRemainS) ? node.valveRemainS[i] : 0;
  return s > 0 ? Math.max(0, Math.ceil(s - (Date.now() - nodeAt) / 1000)) : null;
}
function valveText(i) {
  if (!isOpen(i)) return "fechada";
  const r = remain(i);
  return r === null ? "aberta" : r === 0 ? "fechando…" : "aberta · fecha em " + fmtLeft(r);
}

// Sinal do gateway em palavras, com os mesmos limites do painel (quartos de dB).
const snrWord = (q) => (q >= 24 ? ["Bom", "green"] : q >= 8 ? ["Regular", "amber"] : ["Fraco", "red"]);
const icon = (path, cls) => `<span class="nic ${cls || ""}"><svg viewBox="0 0 24 24" aria-hidden="true">${path}</svg></span>`;
const IC = {
  drop: '<path d="M12 3s6 6.5 6 11a6 6 0 0 1-12 0c0-4.5 6-11 6-11z"/>',
  plug: '<path d="M9 3v5M15 3v5M6 8h12v4a6 6 0 0 1-12 0zM12 18v3"/>',
  gauge: '<path d="M4 18a8 8 0 1 1 16 0M12 18l4-6"/>',
  sig: '<path d="M4 20v-4M10 20v-8M16 20V8M21 20V4"/>',
};
const empty = (path, title, text) => `<div class="card void">${icon(path, "gray")}<b>${esc(title)}</b><span class="muted">${esc(text)}</span></div>`;

function stripHtml(s) {
  const item = (dot, text) => `<span>${dot ? `<i class="dot ${dot}"></i>` : ""}${esc(text)}</span>`;
  const out = [];
  if (!s.boundGateway) out.push(item("amber", s.role === ROLE_REPETIDOR ? "Só repete o sinal" : "Não pareado"));
  else if (!(s.gwHeardS >= 0)) out.push(item("amber", "Gateway ainda não ouvido"));
  else {
    const age = s.gwHeardS + Math.round((Date.now() - nodeAt) / 1000);
    out.push(item(age < 1800 ? "green" : "amber", "Gateway há " + (age < 60 ? "instantes" : fmtUptime(age))));
    out.push(item("", "Sinal " + snrWord(s.gwSnrQuarterDb)[0].toLowerCase()));
  }
  if (s.vbatCentiV) out.push(item("", dec(s.vbatCentiV / 100, 1) + " V"));
  return out.join("");
}

function renderState() {
  const s = node, svc = s.role === ROLE_SERVICO;
  $("hdrName").textContent = s.name || (svc ? "Dispositivo de Serviço" : "(sem nome)");
  $("hdrRole").textContent = ROLES[s.role] || "Nó";
  show("hdrRole", true);
  setHtml($("hdrStrip"), svc ? "<span>Vários clientes</span>" : stripHtml(s));
  if (svc) return;
  renderNode(s);
  if (s.role !== ROLE_REPETIDOR) { renderValves(); renderGpos(s); renderPulse(); }
}

const stat = (lbl, val, sub) => `<div class="fp-stat"><div class="lbl">${lbl}</div><div class="val">${esc(val)}</div>${sub ? `<div class="muted">${esc(sub)}</div>` : ""}</div>`;
function renderNode(s) {
  const rep = s.role === ROLE_REPETIDOR;
  setHtml($("nodeState"), (s.safeMode ? '<div class="tamper">⚠ Modo seguro: o nó não abre válvulas</div>' : "") +
    (rep ? `<div class="card fp-grid3">${stat("Bateria", fmtV(s.vbatCentiV))}${stat("Painel solar", fmtV(s.vpanelCentiV))}${stat("Ligado há", fmtUptime(s.uptimeS || 0))}</div>` : ""));
  const left = s.apSecondsLeft ? Math.max(0, Math.round(s.apSecondsLeft - (Date.now() - nodeAt) / 1000)) : 0;
  $("nodeFoot").textContent = [s.hasTime && s.nowEpoch ? fmtDate(s.nowEpoch) : "Sem relógio", rep ? "" : "ligado há " + fmtUptime(s.uptimeS || 0),
    left ? `este Wi-Fi fecha em ${fmtLeft(left)} sem uso` : ""].filter(Boolean).join(" · ");
}

// ── Válvulas ────────────────────────────────────────────────────────────────
const OPEN_MIN = 10; // o botão Abrir desta tela
const valveBusy = {}, valveSpan = {}; // valveSpan: maior tempo visto nesta abertura, para a barra
function renderValves() {
  const n = node.numValves || 0;
  let html = "";
  for (let i = 0; i < n; i++) {
    const open = isOpen(i), r = open ? remain(i) : null, busy = valveBusy[i];
    valveSpan[i] = open ? Math.max(valveSpan[i] || 0, r || 0) : 0;
    html += `<div class="card vcard${open ? " on" : ""}"><div class="vrow">${icon(IC.drop, open ? "" : "gray")}
      <div class="vinfo"><b>Válvula ${i + 1}</b><span class="muted">${!open ? `Fechada · abre por ${OPEN_MIN} min` : r ? "Aberta · fecha sozinha em" : "Aberta"}</span></div>
      <button type="button" class="btn ${open ? "danger" : "solid"} sm" data-valve="${i}" ${busy || (!open && node.safeMode) ? "disabled" : ""} aria-label="${open ? "Fechar" : "Abrir"} válvula ${i + 1}">${busy || (open ? "Fechar" : "Abrir")}</button></div>
      ${r ? `<div class="bigval">${fmtLeft(r)}</div><div class="vbar"><i style="width:${Math.round((100 * r) / (valveSpan[i] || r))}%"></i></div>` : ""}</div>`;
  }
  show("valvesCard", true);
  setHtml($("valvesList"), html || empty(IC.drop, "Nenhuma válvula configurada", "Configure as saídas desta estação pelo painel do gateway."));
}
// Só o estado lido do nó diz se abriu ou fechou; a resposta do comando não basta. Devolve o que deu errado, ou "".
async function moveValve(v, closing, durationS) {
  const nome = "válvula " + (v + 1);
  const r = await api("/api/node/node/" + (closing ? "close" : "pulse"), closing ? { valveId: v } : { valveId: v, durationS });
  const read = await freshPoll();
  if (!r.ok) return `Falha ao ${closing ? "fechar" : "abrir"} a ${nome}: ${errText(r)}.` + (closing && isOpen(v) ? " Ela continua aberta." : "");
  if (!read) return `Comando enviado, mas o nó não respondeu: não dá para confirmar se a ${nome} ${closing ? "fechou" : "abriu"}.`;
  if (isOpen(v) === closing) return closing ? `O nó aceitou o comando, mas a ${nome} ainda consta aberta.` : `O nó aceitou o comando, mas a ${nome} consta fechada.`;
  return "";
}
onClick("valvesList", "[data-valve]", async (b) => {
  const v = +b.dataset.valve, closing = isOpen(v);
  if (valveBusy[v]) return;
  valveBusy[v] = closing ? "Fechando…" : "Abrindo…";
  renderValves();
  const bad = await moveValve(v, closing, OPEN_MIN * 60);
  delete valveBusy[v];
  toast(bad || `Válvula ${v + 1} ${closing ? "fechada" : "aberta"}.`, !!bad);
  renderValves();
});

// ── Relés ───────────────────────────────────────────────────────────────────
function renderGpos(s) {
  show("gposCard", s.numGpos > 0);
  let html = "";
  for (let i = 0; i < (s.numGpos || 0); i++) {
    const on = (s.gpoStates >> i) & 1;
    html += `<div class="card vcard${on ? " on" : ""}"><div class="vrow">${icon(IC.plug, on ? "" : "gray")}<div class="vinfo"><b>Relé ${i + 1}</b><span class="muted">${on ? "Ligado" : "Desligado"}</span></div>
      <button type="button" class="btn ${on ? "danger" : "ghost"} sm" data-gpo="${i}" data-on="${on ? 0 : 1}" aria-label="${on ? "Desligar" : "Ligar"} relé ${i + 1}">${on ? "Desligar" : "Ligar"}</button></div></div>`;
  }
  setHtml($("gposList"), html);
}
onClick("gposList", "[data-gpo]", (b) => {
  const gpo = +b.dataset.gpo, action = +b.dataset.on;
  const go = async () => {
    await cmd(null, `Relé ${gpo + 1} ${action ? "ligado" : "desligado"}.`, `Falha ao ${action ? "ligar" : "desligar"} o relé ${gpo + 1}`,
      "/api/node/gpo", { gpo, action, durationS: 0, confirm: !!action });
    freshPoll();
  };
  if (action) confirmBox("gpoConfirm", `O relé ${gpo + 1} fica ligado até ser desligado: não desliga sozinho. Ligar agora?`, "Ligar", go);
  else go();
});

// ── Sensores e auditoria ────────────────────────────────────────────────────
async function loadSensors() {
  const { ok, body } = await api("/api/node/sensors");
  const el = $("sensorsList");
  if (!ok) { if (!el._loaded) loadFailed(el); return; }
  loaded(el, (body.sensors || []).map((s) => {
    const val = s.tipo === 1 ? `${dec(s.valor / 100, 2)} ${s.unidade === "C" ? "°C" : s.unidade}` : s.valor ? "Ativo" : "Inativo";
    return `<div class="card vcard"><div class="vrow">${icon(IC.gauge)}<div class="vinfo"><b>Sensor ${+s.id + 1}</b><span class="muted">${s.tipo === 1 ? "Medida" : "Liga/desliga"}</span></div><b class="sval">${esc(val)}</b></div></div>`;
  }).join("") || empty(IC.gauge, "Nenhum sensor ligado", "Ligue no conector SENSOR da placa e ative pelo painel do gateway."));
}

function auditTarget(r) {
  if (r.acao === 14) return r.origem === 2 || r.origem === 3 ? MOTIVOS[r.alvo] || "" : r.origem === 1 || !r.alvo ? "" : "zona " + r.alvo;
  if (r.acao === 2) return "válvula " + (r.alvo + 1);
  if (r.acao === 3 || r.acao === 4) return "saída " + (r.alvo + 1);
  if (r.acao === 10 && r.origem === 2) return "janela de manutenção " + (r.alvo ? "aberta" : "fechada");
  if (r.acao === 10) return r.alvo ? "" : "normalizada";
  if (r.acao > 1) return "";
  // Fechar por este portal grava zona ou válvula no mesmo campo: só o índice 0 é inequívoco.
  if (r.origem === 3 && r.acao === 1) return r.alvo ? "" : "válvula 1";
  return [1, 3, 9, 10, 11].includes(r.origem) ? "zona " + r.alvo : "válvula " + (r.alvo + 1); // zona é 1-based; válvula, índice
}
const logRows = (rows) => `<div class="fp-log">${rows.map(([ts, txt, sub, bad]) =>
  `<div class="row"><span class="ts">${esc(ts)}</span><span class="ac">${esc(txt)} <small class="${bad ? "fp-err" : "muted"}">${esc(sub)}</small></span></div>`).join("")}</div>`;
async function loadLog() {
  const el = $("logList");
  const { ok, body } = await api("/api/node/log");
  if (!ok) return loadFailed(el);
  const rows = (body.log || []).map((r) => {
    const alvo = auditTarget(r), res = r.res in RESULTADOS ? RESULTADOS[r.res] : "resultado " + r.res;
    return [r.ts ? fmtDate(r.ts, true) : "sem relógio", (ACOES[r.acao] || "Ação " + r.acao) + (alvo ? " · " + alvo : ""),
      (ORIGENS[r.origem] || "origem " + r.origem) + (res ? " · " + res : ""), r.res > 0];
  });
  loaded(el, rows.length ? logRows(rows) : muted("nenhum registro"));
}
$("logRefresh").onclick = loadLog;

// ── Teste de pulso ──────────────────────────────────────────────────────────
let pulseValve = 0, pulseBusy = "";
function renderPulse() {
  const n = node.numValves || 0;
  if (pulseValve >= n) pulseValve = 0;
  show("mPulse", n > 0);
  if (!n) return;
  let h = "";
  for (let i = 0; i < n; i++)
    h += `<button type="button" class="fp-pill ${i === pulseValve ? "sel" : ""}" aria-pressed="${i === pulseValve}" data-pv="${i}"
      aria-label="Válvula ${i + 1}${isOpen(i) ? ", aberta" : ""}">${i + 1}${isOpen(i) ? " · aberta" : ""}</button>`;
  setHtml($("pulsePills"), h);
  const open = isOpen(pulseValve), go = $("pulseGo");
  $("pulseState").className = open ? "fp-pulseopen" : "fp-pulseoff";
  $("pulseState").textContent = `Válvula ${pulseValve + 1} ${valveText(pulseValve)}`;
  show("pulseDurWrap", !open);
  go.textContent = pulseBusy || (open ? "Fechar agora" : "Abrir");
  go.className = "btn big " + (open ? "danger" : "solid");
  go.disabled = !!pulseBusy;
}
onClick("pulsePills", "[data-pv]", (b) => {
  pulseValve = +b.dataset.pv;
  $("pulseMsg").textContent = "";
  renderPulse();
});
$("pulseForm").addEventListener("submit", async (e) => {
  e.preventDefault();
  if (!node || pulseBusy) return;
  const v = pulseValve, closing = isOpen(v);
  if (!closing && !valid($("pulseForm"))) return;
  $("pulseMsg").textContent = "";
  pulseBusy = closing ? "Fechando…" : "Abrindo…";
  renderPulse();
  const bad = await moveValve(v, closing, +$("pulseDur").value);
  pulseBusy = "";
  $("pulseMsg").textContent = bad;
  toast(bad || `Válvula ${v + 1} ${closing ? "fechada" : "aberta"}.`, !!bad);
  renderPulse();
});

// ── Zonas: pedir ao gateway ─────────────────────────────────────────────────
// Escolha em botões; devolve uma função que lê o valor.
function choice(id, options, start, onChange) {
  let value = start;
  const draw = () => setHtml($(id), options.map(([v, text]) =>
    `<button type="button" class="fp-pill ${v === value ? "sel" : ""}" aria-pressed="${v === value}" data-v="${v}">${text}</button>`).join(""));
  onClick(id, "[data-v]", (b) => { value = +b.dataset.v; draw(); if (onChange) onChange(value); });
  draw();
  return () => value;
}
let zones = null, netZone = 0;
const netMins = choice("netMins", [[5, "5 min"], [15, "15 min"], [30, "30 min"], [0, "Outro"]], 15, (v) => { show("netDurWrap", !v); renderZones(); });
const netMinutes = () => netMins() || +$("netDur").value;
async function loadRoster() {
  const { ok, body } = await api("/api/node/net/roster");
  if (ok && Array.isArray(body)) zones = body;
  const has = !!(zones && zones.length);
  if (has && !zones.some((z) => z.id === netZone)) netZone = zones[0].id;
  $("netInfo").textContent = !ok && !has ? "Não foi possível carregar a lista de zonas." : has ? "" : "Este nó não tem a lista de zonas. Digite o número da zona, como aparece no painel do gateway.";
  show("netRetry", !ok && !has);
  show("netManual", !has);
  $("netZoneNum").disabled = has;
  renderZones();
}
const netTarget = () => (zones && zones.length ? netZone : +$("netZoneNum").value);
const netName = (id) => ((zones || []).find((z) => z.id === id) || {}).name || (id ? "zona " + id : "");
function renderZones() {
  setHtml($("netPills"), (zones || []).map((z) => `<button type="button" class="card zpick ${z.id === netZone ? "on" : ""}" aria-pressed="${z.id === netZone}" data-nz="${esc(z.id)}">
    <b>${esc(z.name || "Zona " + z.id)}</b><i class="zdot"></i></button>`).join(""));
  const name = netName(netTarget()), min = netMinutes();
  $("netGo").textContent = `Abrir ${name}${min > 0 ? ` por ${min} min` : ""}`;
  $("netClose").textContent = "Fechar " + name;
}
onClick("netPills", "[data-nz]", (b) => { netZone = +b.dataset.nz; renderZones(); });
["netDur", "netZoneNum"].forEach((id) => $(id).addEventListener("input", renderZones));
$("netRetry").onclick = loadRoster;
async function askZone(btn, open) {
  $("netDur").disabled = !open || netMins() > 0;
  if (!valid($("netForm"))) return;
  const zoneId = netTarget();
  await cmd(btn, `Pedido para ${open ? "abrir" : "fechar"} ${netName(zoneId)} enviado ao gateway.`, "Pedido não enviado",
    "/api/node/net/command", open ? { kind: "open", zoneId, durationS: netMinutes() * 60 } : { kind: "close", zoneId });
  $("netDur").disabled = false;
}
$("netForm").addEventListener("submit", (e) => { e.preventDefault(); askZone($("netGo"), true); });
$("netClose").onclick = (e) => askZone(e.currentTarget, false);

// ── Cobertura ───────────────────────────────────────────────────────────────
const svInterval = choice("svInterval", [[5, "5 s"], [15, "15 s"], [30, "30 s"]], 15);
const svTimeout = choice("svTimeout", [[5, "5 min"], [15, "15 min"], [60, "60 min"]], 5);
const surveyUrl = () => (node && node.role === ROLE_SERVICO ? "/api/node/service/survey" : "/api/node/survey");
$("surveyForm").addEventListener("submit", async (e) => {
  e.preventDefault();
  const lat = $("svLat").value, lon = $("svLon").value;
  $("svLat").setCustomValidity(!lat && lon ? "Preencha latitude e longitude, ou deixe as duas vazias." : "");
  $("svLon").setCustomValidity(lat && !lon ? "Preencha latitude e longitude, ou deixe as duas vazias." : "");
  if (!valid($("surveyForm"))) return;
  const min = svTimeout();
  const payload = { intervalS: svInterval(), timeoutS: min * 60 };
  if (lat) { payload.lat = Math.round(lat * 1e7); payload.lon = Math.round(lon * 1e7); }
  await cmd($("svGo"), `Teste de cobertura iniciado. Termina sozinho em ${min} min.`, "O teste não começou", surveyUrl() + "/start", payload);
});
["svLat", "svLon"].forEach((id) => $(id).addEventListener("input", () => { $("svLat").setCustomValidity(""); $("svLon").setCustomValidity(""); }));
$("svStop").onclick = (e) => cmd(e.currentTarget, "Teste de cobertura parado.", "Não foi possível parar", surveyUrl() + "/stop");

// ── Abas ────────────────────────────────────────────────────────────────────
const TABS = { [ROLE_REPETIDOR]: ["node", "survey", "mais"], [ROLE_SERVICO]: ["svcclients", "svcnet", "survey", "svclog", "fw"] };
let curTab = "node", curSub = "";
const tabBtns = document.querySelectorAll("nav.tabs button");
function applyRole() {
  const tabs = TABS[node.role] || ["node", "net", "survey", "mais"];
  document.body.dataset.role = node.role;
  tabBtns.forEach((b) => b.classList.toggle("hidden", !tabs.includes(b.dataset.tab)));
  ["valvesCard", "gposCard", "sensorsCard", "mLog", "mPulse"].forEach((id) => $(id).classList.toggle("hidden-role", node.role === ROLE_REPETIDOR));
  ["mFw", "mBle"].forEach((id) => show(id, node.hasBle !== false));
  openTab(tabs.includes(curTab) ? curTab : tabs[0]);
}
function openTab(tab) {
  curTab = tab;
  tabBtns.forEach((b) => {
    b.classList.toggle("active", b.dataset.tab === tab);
    if (b.dataset.tab === tab) b.setAttribute("aria-current", "page"); else b.removeAttribute("aria-current");
  });
  document.querySelectorAll(".panel").forEach((t) => t.classList.toggle("hidden", t.id !== "tab-" + (tab === "fw" ? "mais" : tab)));
  document.querySelector(".portal-main").scrollTop = 0;
  if (tab === "net" && !(zones && zones.length)) loadRoster();
  if (tab === "mais") backToMais();
  if (tab === "fw") showMaisSub("firmware");
  if (tab === "svcclients") loadClients();
  if (tab === "svcnet") loadScan();
  if (tab === "svclog") loadSvcLog();
}
tabBtns.forEach((b) => b.addEventListener("click", () => openTab(b.dataset.tab)));

const SUBS = { nome: () => loadName(), enlace: () => loadLink(), coords: () => loadCoords(), firmware: () => loadFirmware(), historico: () => loadLog() };
function showMaisSub(key) {
  curSub = key;
  show("mais-list", false);
  show("mais-sub", true);
  document.querySelectorAll("#mais-sub [data-sub]").forEach((b) => b.classList.toggle("hidden", b.dataset.sub !== key));
  document.querySelectorAll("#mais-sub .subbar").forEach((b) => b.classList.toggle("hidden", curTab === "fw"));
  document.querySelector(".portal-main").scrollTop = 0;
  const back = document.querySelector(`[data-sub="${key}"] .subback`);
  if (curTab !== "fw") back.focus({ preventScroll: true });
  if (SUBS[key]) SUBS[key]();
}
function backToMais() {
  const row = document.querySelector(`[data-open="${curSub}"]`);
  curSub = "";
  show("mais-sub", false);
  show("mais-list", true);
  if (row) row.focus({ preventScroll: true });
}
onClick("mais-list", "[data-open]", (b) => showMaisSub(b.dataset.open));
onClick("mais-sub", ".subback", backToMais);
document.querySelectorAll("[data-info]").forEach((b) => b.addEventListener("click", () => {
  const open = $(b.dataset.info).classList.toggle("hidden") === false;
  b.setAttribute("aria-expanded", open);
}));

// ── Mais: enlace, coordenadas, firmware ─────────────────────────────────────
async function loadLink() {
  const el = $("enlNeighbors");
  const { ok, body } = await api("/api/node/link");
  if (!ok) { if (!el._loaded) loadFailed(el); return; }
  const hist = body.history || [], lo = Math.min(...hist), hi = Math.max(...hist);
  const [word, color] = snrWord(body.snrQuarterDb);
  $("enlQ").textContent = hist.length ? { Bom: "Boa", Regular: "Regular", Fraco: "Fraca" }[word] : "Ainda não ouvido";
  $("enlQ").className = "bigval " + (hist.length ? color : "none");
  $("enlVals").textContent = hist.length ? `Clareza ${dec(body.snrQuarterDb / 4, 1)} dB · Força ${body.rssiDbm} dBm` : "O nó mostra a qualidade assim que ouvir o gateway.";
  // SNR do LoRa costuma ser negativo: a altura é relativa à faixa medida, não a zero.
  setHtml($("enlSpark"), hist.map((v) => `<i style="height:${hi > lo ? Math.round(12 + (88 * (v - lo)) / (hi - lo)) : 50}%"></i>`).join(""));
  // O histórico já vem em altura de barra (0 a 100), não em dB.
  $("enlRange").textContent = hist.length ? `Últimas ${hist.length} escutas do gateway` : "";
  const rows = (body.neighbors || []).map((n) => {
    const [w, c] = snrWord(n.snrQuarterDb);
    return `<div class="vrow">${icon(IC.sig)}<div class="vinfo"><b>${esc(n.name || nodeHex(n.node))}</b><span class="muted">${n.hops ? esc(n.hops) + (n.hops === 1 ? " salto" : " saltos") : "Direto"} · ${dec(n.snrQuarterDb / 4, 1)} dB</span></div><b class="q ${c}">${w}</b></div>`;
  }).join("");
  loaded(el, rows ? `<div class="card rows">${rows}</div>` : empty(IC.sig, "Nenhum vizinho ouvido", "Os nós próximos aparecem aqui quando transmitem."));
}

function loadName() {
  const gw = node.role === ROLE_GATEWAY;
  $("ownName").value = node.name || "";
  $("ownName").dataset.maxb = gw ? 23 : 15;
  $("nameHint").textContent = node.role === ROLE_ESTACAO && node.boundGateway ? "O gateway recebe o nome novo por rádio. Se estiver fora de alcance, a estação tenta de novo por algumas horas." : "";
}
$("nameForm").addEventListener("submit", async (e) => {
  e.preventDefault();
  $("ownName").value = $("ownName").value.trim();
  if (!valid($("nameForm"))) return;
  const r = await cmd($("nameGo"), "Nome salvo.", "Nome não salvo", "/api/node/name", { nome: $("ownName").value });
  if (r.ok) poll();
});

let coordsDirty = false;
$("coordsForm").addEventListener("input", () => (coordsDirty = true));
async function loadCoords() {
  if (coordsDirty) return;
  const { ok, body } = await api("/api/node/coords");
  if (!ok) return toast("Não foi possível ler as coordenadas.", true);
  if (coordsDirty) return; // o usuário começou a digitar durante a leitura
  $("coordLat").value = (body.latE7 || 0) / 1e7;
  $("coordLon").value = (body.lonE7 || 0) / 1e7;
}
$("coordsForm").addEventListener("submit", async (e) => {
  e.preventDefault();
  if (!valid($("coordsForm"))) return;
  const r = await cmd($("coordGo"), "Coordenadas salvas.", "Coordenadas não salvas", "/api/node/coords",
    { latE7: Math.round($("coordLat").value * 1e7), lonE7: Math.round($("coordLon").value * 1e7) });
  if (r.ok) coordsDirty = false;
});

async function loadFirmware() {
  const { ok, body: s } = await api("/api/node/ota/status");
  $("fw-arm").disabled = !ok || !s.canArm;
  if (ok) $("fw-version").textContent = s.fwVersion || "—";
  $("fw-loader").textContent = !ok ? "Não foi possível verificar se este nó pode ser atualizado."
    : !s.loaderPresent ? "Atualização indisponível: o módulo de atualização não está instalado neste nó."
    : !s.loaderBle ? "Atualização indisponível: o módulo instalado não aceita Bluetooth."
    : s.cycleActive ? "Feche as válvulas e desligue as saídas antes de atualizar."
    : "Pronto para atualizar por Bluetooth.";
}
$("fw-arm").onclick = () => confirmBox("fw-confirm", "O nó reinicia em modo atualização e fica alguns minutos fora do ar. Continuar?", "Entrar", async () => {
  const r = await cmd($("fw-arm"), "Modo atualização ativado.", "Não foi possível entrar em modo atualização", "/api/node/ota", {});
  if (!r.ok) return;
  $("fw-arm").disabled = true;
  $("fw-loader").textContent = "Modo atualização ativado. Envie o arquivo .bin pelo app Meshtastic.";
});

// ── Mais: sistema ───────────────────────────────────────────────────────────
function resetSistema() {
  show("sis-ble-btns", true);
  ["sis-ble-active", "sis-note"].forEach((id) => { $(id).textContent = ""; show(id, false); });
}
function sisNote(id, msg) { $(id).textContent = msg; show(id, true); }
onClick("sis-ble-btns", "[data-blemin]", (b) => {
  const minutes = +b.dataset.blemin;
  confirmBox("sis-ble-confirm", `O nó reinicia e este portal fica fora do ar por ${minutes} min. Não dá para encerrar antes. Continuar?`, "Abrir janela", async () => {
    const r = await cmd(b, "Janela Bluetooth aceita. O nó vai reiniciar.", "A janela Bluetooth não foi aberta", "/api/node/ble", { minutes });
    if (!r.ok) return;
    show("sis-ble-btns", false);
    sisNote("sis-ble-active", `Reiniciando com Bluetooth por ${r.body.minutes || minutes} min. O Wi-Fi do portal fica desligado nesse tempo; a janela se encerra sozinha e o portal volta. Depois, reconecte ao Wi-Fi do nó.`);
  }, true);
});
$("sis-backup-btn").onclick = (e) => download(e.currentTarget, "/api/node/node/backup", "node-backup.json", "Backup");
$("sis-restore-btn").onclick = async () => {
  const f = await pickedJson("sis-restore-file", 8192);
  if (!f) return;
  if (!f.data || typeof f.data !== "object" || f.data.numValves === undefined) return toast("Este arquivo não é um backup de nó.", true);
  confirmBox("sis-restore-confirm", "As válvulas, sensores, pinos e coordenadas atuais serão trocados pelos do arquivo. Continuar?", "Restaurar", () =>
    cmd($("sis-restore-btn"), "Backup aplicado. O gateway foi avisado.", "Backup não aplicado", "/api/node/node/restore", f.text, 20000));
};
$("sis-reboot-btn").onclick = () => confirmBox("sis-reset-confirm", "O nó fica fora do ar por alguns segundos. Reiniciar agora?", "Reiniciar", async () => {
  const r = await cmd($("sis-reboot-btn"), "Reiniciando o nó.", "O nó não reiniciou", "/api/node/node/reboot");
  if (r.ok) sisNote("sis-note", r.body.closing ? `Fechando bombas e válvulas antes de reiniciar (até ${r.body.maxS} s). Não desligue o gateway.`
    : "Reiniciando. Reconecte ao Wi-Fi do nó em cerca de 10 s.");
}, true);
$("sis-reset-btn").onclick = () => confirmBox("sis-reset-confirm", "Apaga o papel do nó, o vínculo com o gateway, o Wi-Fi, o fuso horário, as estações, zonas, programas e regras, e o registro de eventos. A chave da rede volta à de fábrica. Só ficam os pinos da placa e o número do nó. O nó volta ao assistente de 1º acesso. Não dá para desfazer.", "Apagar tudo", async () => {
  const r = await cmd($("sis-reset-btn"), "Reset de fábrica iniciado.", "O reset não foi feito", "/api/node/node/reset");
  if (r.ok) sisNote("sis-note", r.body.closing ? `Fechando bombas e válvulas antes de apagar (até ${r.body.maxS} s). Não desligue o gateway: sem energia agora, o reset é cancelado. Depois, reconecte ao Wi-Fi dele para configurar de novo.`
    : "Configuração apagada. O nó está reiniciando; reconecte ao Wi-Fi dele para configurar de novo.");
});

// ── Assistente de 1º acesso ─────────────────────────────────────────────────
let wizardShown = false;
function showWizard() {
  if (wizardShown) return;
  wizardShown = true;
  document.querySelector("header").classList.add("hidden");
  document.querySelector("nav.tabs").classList.add("hidden");
  document.querySelectorAll(".panel").forEach((t) => t.classList.add("hidden"));
  show("wizard", true);
}
let wzRole = ROLE_GATEWAY;
onClick("wizard", ".wz-role", (b) => {
  wzRole = +b.dataset.role;
  document.querySelectorAll(".wz-role").forEach((x) => {
    x.classList.toggle("active", x === b);
    x.setAttribute("aria-pressed", x === b);
  });
  const gw = wzRole === ROLE_GATEWAY;
  $("wz-farm-lbl").textContent = gw ? "Nome da fazenda (opcional)" : "Nome deste aparelho (opcional)";
  $("wz-farm").placeholder = gw ? "Ex.: Bela Vista" : "Ex.: Horta";
  $("wz-farm").dataset.maxb = gw ? 23 : 15;
  if (!gw) limitBytes($("wz-farm"));
});
$("wz-go").onclick = async () => {
  const payload = { role: wzRole }, farm = $("wz-farm").value.trim(), btn = $("wz-go");
  if (farm) payload.farmName = farm;
  $("wz-msg").textContent = "Gravando…";
  const r = await cmd(btn, "Dispositivo configurado.", "Não foi possível configurar", "/api/node/provision", payload);
  $("wz-msg").textContent = r.ok ? "Configurado. O dispositivo reinicia em cerca de 3 s; reconecte ao Wi-Fi dele depois."
    : "Não foi possível configurar: " + errText(r) + ". Tente de novo.";
  if (r.ok) document.querySelectorAll("#wizard button,#wizard input").forEach((x) => (x.disabled = true));
};

// ── Serviço: clientes ───────────────────────────────────────────────────────
let clients = [];
async function loadClients() {
  const el = $("clientsList");
  const { ok, body } = await api("/api/node/service/clients");
  if (!ok || !Array.isArray(body.clients)) return loadFailed(el);
  clients = body.clients;
  loaded(el, clients.map((c, i) => `<div class="fp-node"><div class="hd"><div><div class="fp-nm">${esc(c.nome || c.id)}</div>
      <div class="meta">canal ${esc(c.canal || "—")} · gateway ${c.gateway ? nodeHex(c.gateway) : "—"} · ${esc(c.estacoes || 0)} ${c.estacoes === 1 ? "estação" : "estações"}</div></div>
      ${c.active ? '<span class="fp-badge-green">Ativo</span>' : `<button type="button" data-client="${i}">Selecionar</button>`}</div></div>`).join("")
    || muted("nenhum cliente no cofre"));
}
onClick("clientsList", "[data-client]", (b) => {
  const c = clients[+b.dataset.client], nome = c.nome || c.id;
  confirmBox("clientsConfirm", `Mudar para a rede de ${nome}? Este dispositivo reinicia (cerca de 3 s) e você precisa reconectar ao Wi-Fi dele.`, "Mudar", async () => {
    const r = await cmd(b, `Mudando para ${nome}. Reconecte após o reinício.`, "Cliente não selecionado", "/api/node/service/select", { id: c.id });
    if (!r.ok) loadClients();
  }, true);
});
$("exportBtn").onclick = (e) => download(e.currentTarget, "/api/node/service/export", "irrig-vault.json", "Cofre");

async function importVault(replace) {
  const f = await pickedJson("importFile", 65536);
  if (!f) return;
  const n = f.data && Array.isArray(f.data.clients) ? f.data.clients.length : -1;
  if (n < 0) return toast("Este arquivo não é um cofre de clientes.", true);
  const send = async () => {
    const r = await cmd($(replace ? "importReplaceBtn" : "importBtn"), replace ? "Cofre substituído." : "Clientes importados.", "Cofre não importado",
      "/api/node/service/import" + (replace ? "/replace" : ""), f.text, 60000);
    if (r.ok) { $("importFile").value = ""; showPicked($("importFile")); }
    loadClients();
  };
  if (!replace) return send();
  confirmBox("importConfirm", `Todos os clientes gravados neste dispositivo serão apagados e trocados pelos ${n} do arquivo. Não dá para desfazer: exporte o cofre antes.`, "Apagar e substituir", send);
}
$("importBtn").onclick = () => importVault(false);
$("importReplaceBtn").onclick = () => importVault(true);

// ── Serviço: rede do cliente ────────────────────────────────────────────────
let scanRun = 0;
$("svcScanBtn").onclick = async () => {
  const run = ++scanRun, btn = $("svcScanBtn");
  const r = await cmd(btn, "Varredura iniciada.", "A varredura não começou", "/api/node/service/scan");
  if (!r.ok) return;
  btn.disabled = true;
  btn.textContent = "Varrendo…";
  for (let i = 0; i < 5 && run === scanRun; i++) { // os nós respondem espalhados no tempo
    await later(3000);
    if (curTab === "svcnet" && !document.hidden) await loadScan(i < 4);
  }
  btn.disabled = false;
  btn.textContent = "Varredura";
};
async function loadScan(searching) {
  const el = $("svcNodes");
  const { ok, body } = await api("/api/node/service/scan");
  if (!ok) return loadFailed(el);
  loaded(el, (body.nodes || []).map((n) => {
    const hx = nodeHex(n.node), b = (act, txt) => `<button type="button" class="fp-pill" data-act="${act}" data-node="${hx}">${txt}</button>`;
    // Zona é um pedido ao gateway (as estações o ignoram); repetidor não executa comandos.
    return `<div class="fp-node"><div class="hd"><span class="id">${hx}</span><span class="fp-badge-green">${esc(ROLES[n.role] || "papel " + n.role)}</span></div>
      <div class="meta">${fmtV(n.vbat)} · SNR ${dec(n.snr / 4, 1)} dB · configuração nº ${esc(n.epoch)} · firmware ${esc((n.fw || 0).toString(16))}</div>
      ${n.role === ROLE_REPETIDOR ? "" : `<div class="acts">${b("cfg", "Ler configuração")}${b("pulse", "Pulso")}${n.role === ROLE_GATEWAY ? b("zone", "Zona") : ""}${b("resync", "Ressincronizar")}</div>`}</div>`;
  }).join("") || muted(searching ? "Procurando… nenhuma resposta ainda" : "Nenhum nó encontrado. Toque em Varredura."));
}
onClick("svcNodes", "[data-act]", (b) => {
  const n = b.dataset.node, act = b.dataset.act;
  if (act === "cfg") return readConfig(n);
  // Só pergunta ao nó o último número de mensagem dele; não altera nada, por isso não pede confirmação.
  if (act === "resync") return cmd(b, `Ressincronização pedida a ${n}.`, "Pedido não enviado", "/api/node/service/node/action", { node: n, action: "resync" });
  actionForm(n, act);
});

function actionForm(n, act) {
  const el = $("svcAct"), zone = act === "zone";
  let open = true;
  el._html = null;
  setHtml(el, `<form id="actForm" class="fp-inline stack" novalidate><b>${zone ? "Comandar zona" : "Teste de pulso"} · ${esc(n)}</b>
    ${zone ? `<label>Número da zona <input type="number" id="actZone" min="1" max="255" required /></label>
      <div class="fp-seg" id="actSeg"><button type="button" class="sel" data-act="open" aria-pressed="true">Abrir</button><button type="button" data-act="close" aria-pressed="false">Fechar</button></div>`
      : `<label>Válvula <select id="actValve">${[1, 2, 3, 4, 5, 6, 7, 8].map((v) => `<option value="${v - 1}">${v}</option>`).join("")}</select></label>`}
    <label id="actDurWrap">Duração (segundos, até 7200) <input type="number" id="actDur" min="1" max="7200" value="${zone ? 300 : 10}" required /></label>
    <div class="fp-btns"><button type="button" class="btn ghost sm" id="actCancel">Cancelar</button><button type="submit" class="btn solid sm" id="actGo">Enviar</button></div></form>`);
  const close = () => setHtml(el, "");
  if (zone) openSeg("actSeg", "actDurWrap", (o) => (open = o));
  $("actCancel").onclick = close;
  $("actForm").onsubmit = async (e) => {
    e.preventDefault();
    if (!valid($("actForm"))) return;
    const body = { node: n, action: act };
    if (zone) { body.zoneId = +$("actZone").value; body.open = open ? 1 : 0; } else body.valveId = +$("actValve").value;
    body.durationS = open ? +$("actDur").value : 0;
    const r = await cmd($("actGo"), `Comando enviado por rádio a ${n}.`, "Comando não enviado", "/api/node/service/node/action", body);
    if (r.ok) close();
  };
  el.scrollIntoView({ block: "nearest" });
  el.querySelector("input,select").focus({ preventScroll: true });
}

// ── Serviço: editor de configuração ─────────────────────────────────────────
// [chave, rótulo, mínimo, máximo, escala]; pinos aceitam vazio = sem pino (-1).
const PIN_MAX = 48;
const CFG_NUMS = [
  ["numValves", "Quantidade de válvulas", 0, 8],
  ["hbMinutes", "Intervalo entre relatórios (min)", 1, 65535],
  ["vbatMinAbrirCentiV", "Bateria mínima para abrir (V)", 0, 655.35, 100],
  ["maxOpenConfigS", "Tempo máximo de válvula aberta (s; 0 = padrão)", 0, 65535],
  ["cmdRatePerMin", "Comandos aceitos por minuto", 1, 255],
  ["pulseMs", "Duração do pulso da válvula (ms)", 1, 1000],
  ["latE7", "Latitude (graus)", -90, 90, 1e7],
  ["lonE7", "Longitude (graus)", -180, 180, 1e7],
];
const CFG_PIN = [["pinBtn", "Pino do botão"], ["pinLed", "Pino do LED"]];
const CFG_PINS = [["pinsHbridgeA", "Válvulas: pinos do lado A", 8], ["pinsHbridgeB", "Válvulas: pinos do lado B", 8],
  ["pinsDigitalIn", "Entradas digitais: pinos", 4], ["pinsGpo", "Saídas auxiliares: pinos", 2]];
const CFG_BITS = [["digitalInActiveLow", "Entradas que acionam em nível baixo", ["1", "2", "3", "4"]]];
const CFG_JSON = [["sensores", "Sensores (JSON)"], ["localInterlocks", "Intertravamentos locais (JSON)"]];
let cfgNode = null, cfgRead = null, cfgRun = 0;
const cfgSent = {}; // nó → versão de que partiu a última gravação

async function readConfig(n) {
  const run = ++cfgRun, msg = $("cfgMsg");
  show("cfgEditor", false);
  show("cfgCard", true);
  $("cfgCard").scrollIntoView({ block: "start" });
  msg.textContent = `Lendo a configuração de ${n} por rádio… pode levar até 30 s.`;
  // O dispositivo só repete o pedido por rádio a cada 15 s; estas consultas apenas perguntam se a resposta chegou.
  for (let i = 0; i < 7; i++) {
    const r = await api("/api/node/service/node/config/read", { node: n });
    if (run !== cfgRun) return;
    if (r.ok && !r.body.pending) {
      fillEditor(n, r.body);
      msg.textContent = cfgSent[n] !== undefined && cfgSent[n] === r.body.configEpoch
        ? "Atenção: o nó ainda informa a versão anterior à sua última gravação. Aguarde um pouco e leia de novo antes de editar."
        : `Configuração lida de ${n}.`;
      return;
    }
    if (!r.ok) { msg.textContent = "Leitura falhou: " + errText(r) + "."; return; }
    await later(5000);
    if (run !== cfgRun) return;
  }
  msg.textContent = `${n} não respondeu. Verifique se está ligado e ao alcance e tente de novo.`;
}

function fillEditor(n, c) {
  cfgNode = n;
  cfgRead = c;
  const num = (k, label, min, max, scale, opt) => `<label>${label} <input id="cfg_${k}" type="number" min="${min}" max="${max}" step="${scale ? "any" : 1}"
    ${opt || c[k] === undefined ? "" : "required"} value="${esc(c[k] === undefined || (opt && c[k] < 0) ? "" : c[k] / (scale || 1))}"></label>`;
  const pins = (k) => { const a = (c[k] || []).slice(); while (a.length && a[a.length - 1] < 0) a.pop(); return a.join(", "); };
  $("cfgInfo").textContent = `${n} · ${ROLES[c.role] || "papel não informado"} · configuração nº ${c.configEpoch === undefined ? "—" : c.configEpoch} · gateway ${c.boundGateway ? nodeHex(c.boundGateway) : "—"}`;
  $("cfgFields").innerHTML = CFG_NUMS.map((f) => num(...f)).join("")
    + CFG_PIN.map(([k, l]) => num(k, l + " (vazio = sem pino)", -1, PIN_MAX, 0, true)).join("")
    + CFG_PINS.map(([k, l]) => `<label>${l}, na ordem e separados por vírgula <input id="cfg_${k}" inputmode="text" autocomplete="off" placeholder="sem pinos" value="${esc(pins(k))}"></label>`).join("")
    + CFG_BITS.map(([k, l, names]) => `<fieldset><legend>${l}</legend>${names.map((t, i) => `<label class="ck"><input type="checkbox" data-bit="${k}" value="${1 << i}"${(c[k] >> i) & 1 ? " checked" : ""}> ${t}</label>`).join("")}</fieldset>`).join("")
    + `<details><summary>Avançado: sensores e intertravamentos</summary>${CFG_JSON.map(([k, l]) => `<label>${l} <textarea id="cfg_${k}" rows="6" spellcheck="false">${esc(JSON.stringify(c[k] || [], null, 1))}</textarea></label>`).join("")}</details>`;
  show("cfgEditor", true);
}

// "4, , 7" → [4, -1, 7, -1…]; devolve texto com o motivo se inválido.
function parsePins(text, len) {
  const out = text.trim() ? text.split(",").map((x) => x.trim()) : [];
  if (out.length > len) return `Use no máximo ${len} pinos.`;
  for (let i = 0; i < len; i++) {
    const v = out[i] || "-1";
    if (!/^(-1|\d{1,2})$/.test(v) || +v > PIN_MAX) return `"${v}" não é um pino válido (0 a ${PIN_MAX}; vazio ou -1 = sem pino).`;
    out[i] = +v;
  }
  return out;
}
$("cfgEditor").addEventListener("input", (e) => e.target.setCustomValidity(""));
$("cfgEditor").addEventListener("submit", async (e) => {
  e.preventDefault();
  const config = {};
  const put = (k, v) => { if (cfgRead[k] !== undefined) config[k] = v; }; // campo que o nó não informou não é enviado
  CFG_PINS.forEach(([k, , len]) => {
    const v = parsePins($("cfg_" + k).value, (cfgRead[k] || []).length || len);
    $("cfg_" + k).setCustomValidity(typeof v === "string" ? v : "");
    put(k, v);
  });
  CFG_JSON.forEach(([k]) => {
    let v = null;
    try { v = JSON.parse($("cfg_" + k).value); } catch (err) {}
    const good = Array.isArray(v) && v.length <= 4 && v.every((x) => x && typeof x === "object" && !Array.isArray(x) && Object.values(x).every(Number.isInteger));
    $("cfg_" + k).setCustomValidity(good ? "" : "JSON inválido: use uma lista de até 4 itens só com números inteiros.");
    put(k, v);
  });
  if (!valid($("cfgEditor"))) return;
  CFG_NUMS.forEach(([k, , , , scale]) => put(k, Math.round($("cfg_" + k).value * (scale || 1))));
  ["pinTamper", "hwFlags"].forEach((k) => put(k, cfgRead[k])); // fora da tela, mas mantidos como estão no nó
  CFG_PIN.forEach(([k]) => put(k, $("cfg_" + k).value === "" ? -1 : +$("cfg_" + k).value));
  CFG_BITS.forEach(([k, , names]) => {
    let v = cfgRead[k] & ~((1 << names.length) - 1); // preserva os bits que a tela não mostra
    document.querySelectorAll(`[data-bit="${k}"]:checked`).forEach((x) => (v |= +x.value));
    put(k, v);
  });
  const n = cfgNode;
  const r = await cmd($("cfgSave"), "Configuração enviada por rádio.", "Configuração não enviada", "/api/node/service/node/config/write",
    { node: n, route: "direct", config }, 20000);
  if (!r.ok) return;
  cfgSent[n] = cfgRead.configEpoch;
  show("cfgEditor", false);
  $("cfgMsg").textContent = `Enviada a ${n}. Faça uma varredura: o número da configuração sobe quando o nó aceita.`;
});
$("cfgCancel").onclick = () => { cfgRun++; show("cfgCard", false); };

async function loadSvcLog() {
  const el = $("svcLogList");
  const { ok, body } = await api("/api/node/service/log");
  if (!ok) return loadFailed(el);
  // O nó manda do mais antigo para o mais novo.
  const rows = (body.log || []).slice().reverse().map((r) => [r.ts ? fmtDate(r.ts) : "ligado há " + fmtUptime(r.up || 0),
    SVC_EVENTOS[r.ev] || String(r.ev || "—").replace(/_/g, " "), r.node ? nodeHex(r.node) : ""]);
  loaded(el, rows.length ? logRows(rows) : muted("nenhum registro"));
}
$("svcLogRefresh").onclick = loadSvcLog;

loop();
