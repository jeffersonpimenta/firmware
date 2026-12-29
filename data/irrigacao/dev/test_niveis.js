const fs = require('fs');
const appCode = fs.readFileSync('../gateway/app.js', 'utf-8');

// Stub mínimo de DOM/browser para permitir eval de app.js (que tem wiring top-level).
const elStub = () => ({
  addEventListener() {}, removeEventListener() {},
  classList: { add() {}, remove() {}, toggle() { return false; } },
  querySelectorAll() { return []; }, querySelector() { return null; },
  setAttribute() {}, focus() {},
  appendChild() {}, replaceWith() {}, scrollIntoView() {},
  set innerHTML(_) {}, get innerHTML() { return ''; },
  dataset: {}, textContent: '', firstElementChild: null,
});
global.document = { getElementById: elStub, querySelectorAll: () => [], createElement: elStub, addEventListener() {}, body: elStub() };
global.abortGets = () => {}; // vem do api.js no navegador
global.getJson = () => Promise.resolve([]);
global.fetch = () => Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve({}) });
global.window = { location: { search: '' } }; global.location = { search: '' };
global.confirm = () => true; global.alert = () => {};

// Captura as funções puras (eval estrito não vaza declarações; Object.assign no fim, mesmo escopo).
global.L = {};
eval(appCode + '\nObject.assign(global.L, { fmtDur, sensorName, zoneName, nextId, nextFireMinutes, posixHours, fmtEpoch, fmtLeft, groupAlert, commandAlert, auditTarget, parseDeg, suppressed, nvDigitalSensors, nvCardHtml, nvListHtml, nvEditHtml });');

const stations = [
  { node: 0xa1b2c3d4, name: 'Horta Norte' },
  { node: 0xe5f6a7b8, name: 'Pomar' },
  { node: 0xd1e2f3a4, name: 'Represa' }, // sem sensores → sem boia
];
const zones = [{ id: 1, name: 'Horta' }, { id: 3, name: 'Pastagem' }];
const sensors = [
  { node: 0xa1b2c3d4, sensores: [{ idx: 0, nome: 'Pressão', tipo: 1 }, { idx: 1, nome: 'Nível', tipo: 0 }] },
  { node: 0xe5f6a7b8, sensores: [{ idx: 1, nome: 'Boia caixa', tipo: 0 }] },
];
const rule = { id: 1, sensorNode: 0xa1b2c3d4, sensorIdx: 1, ligaQuandoAtivo: true, targetZoneId: 1, minOnS: 300, minOffS: 600, staleTimeoutS: 3600, mensagem: 'Cisterna baixa' };
const A = String(0xa1b2c3d4); // node como decimal (num()), usado nos data-attrs

let fail = 0;
const t = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); fail++; } };

// ---- helpers puros de valor ----
t(L.fmtDur(300) === '5 min', 'fmtDur 300');
t(L.fmtDur(90) === '90 s', 'fmtDur 90');
t(L.fmtDur(3600) === '1 h', 'fmtDur 3600');
t(L.fmtDur(0) === '0 s', 'fmtDur 0');
t(L.fmtLeft(9) === '9 s' && L.fmtLeft(245) === '4:05' && L.fmtLeft(4800) === '1 h 20 min', 'fmtLeft');
t(L.sensorName(sensors, 0xa1b2c3d4, 1) === 'Nível', 'sensorName resolve nome');
t(L.sensorName(sensors, 0xa1b2c3d4, 9) === 'Sensor 10', 'sensorName: sem nome, número a partir de 1');
t(L.zoneName(zones, 3) === 'Pastagem', 'zoneName resolve nome');
t(L.zoneName(zones, 99) === 'zona 99', 'zoneName fallback');
t(L.nextId(zones) === 2 && L.nextId([]) === 1, 'nextId: menor id livre, nunca 0 (o gateway recusa)');

// ---- tempo: sempre no relógio e fuso do gateway ----
t(L.posixHours('<-03>3') === -3 && L.posixHours('GMT0') == 0 && L.posixHours('') === 0, 'posixHours');
t(L.fmtEpoch(0) === 'sem relógio', 'fmtEpoch sem relógio');
t(L.fmtEpoch(Date.UTC(2026, 0, 2, 6, 5) / 1000) === '02/01/26 06:05', 'fmtEpoch: epoch local, sem somar fuso');
const seg0600 = new Date(Date.UTC(2026, 0, 5, 6, 0)); // segunda-feira
t(L.nextFireMinutes(127, 420, seg0600) === 60, 'próxima: hoje');
t(L.nextFireMinutes(127, 360, seg0600) === 1440, 'próxima: já passou, amanhã');
t(L.nextFireMinutes(2, 300, seg0600) === 7 * 1440 - 60, 'próxima: só segunda, semana que vem');
t(L.nextFireMinutes(0, 300, seg0600) === Infinity, 'próxima: sem dias nunca roda');

// ---- alerta de comando: arg = zona | motivo << 8 ----
t(L.commandAlert(1, zones)[0] === 'Comando sem confirmação: ' + L.zoneName(zones, 1), 'commandAlert: ninguém respondeu');
t(L.commandAlert(1 | (1 << 8), zones)[0].includes('recusado') && L.commandAlert(1 | (1 << 8), zones)[0].includes('bateria baixa'), 'commandAlert: motivo da recusa');
t(L.commandAlert(200, zones)[0] === 'Comando sem confirmação', 'commandAlert: zona apagada');

// ---- alerta de grupo: arg = código | zona << 8 | grupo << 16 ----
const groups = [{ id: 2, nome: 'Norte', bombaZoneId: 3 }];
const ga = (code, zone) => L.groupAlert(code | (zone << 8) | (2 << 16), zones, groups);
t([3, 4, 5, 6, 7, 8, 9].every((c) => ga(c, 1)[2] === 'Norte' && !ga(c, 1)[0].startsWith('Problema')), 'groupAlert: texto e grupo para todos os códigos');
t(ga(4, 1)[0].includes('Horta') && ga(4, 1)[1] === 'red' && ga(3, 1)[1] === 'amber', 'groupAlert: zona e cor');
t(ga(4, 3)[0].includes('bomba não ligou') && ga(5, 3)[0].includes('bomba não desligou'), 'groupAlert: falha na própria bomba');
t(ga(99, 0)[0] === 'Problema no grupo hidráulico', 'groupAlert: código desconhecido');

// ---- alvo do registro ----
const ad = { zones, stations, programs: [{ id: 4, startMinute: 390 }], groups: [{ id: 1, nome: 'Norte' }], self: 0xa0a0a0a };
const alvo = (origem, acao, v, node) => L.auditTarget({ origem, acao, alvo: v, node }, ad);
const st0 = 0xa1b2c3d4;
t(alvo(2, 1, 3, st0) === 'Pastagem' && alvo(2, 1, 3, ad.self) === 'válvula 4', 'alvo: painel fecha zona (rádio) ou válvula local');
t(alvo(13, 0, 1, st0) === 'Horta' && alvo(13, 0, 1, 0) === 'grupo Norte' && alvo(2, 0, 7, 0) === 'grupo 7' && alvo(13, 1, 0, 0) === 'tudo' && alvo(13, 0, 2, ad.self) === 'válvula 3', 'alvo: pedido do App');
t(alvo(9, 0, 1, st0) === 'Horta' && alvo(9, 0, 1, ad.self) === 'Horta' && alvo(9, 4, 0, ad.self) === 'saída 1', 'alvo: grupo');
t(alvo(6, 1, 1, st0) === 'Horta' && alvo(6, 1, 1, 0) === 'válvula 2', 'alvo: intertravamento por zona ou local');
t(alvo(1, 14, 4, 0) === 'programa das 06:30' && alvo(2, 14, 1, st0) === 'Horta' && L.auditTarget({ origem: 2, acao: 14, alvo: 1, node: st0, seq: 9 }, ad) === '', 'alvo: rejeitado');
t(alvo(3, 1, 1, 0) === '' && alvo(3, 0, 1, 0) === 'Horta' && alvo(0, 11, 0, 0) === '', 'alvo: portal e reinício');
t([1, 2, 12].every((o) => alvo(o, 0, 1, st0) === 'Horta' && alvo(o, 4, 1, st0) === 'Horta') && alvo(2, 2, 1, st0) === 'válvula 2', 'alvo: comandos por rádio');
const own = { ...ad, zones: [...zones, { id: 21, name: 'Motor', node: ad.self, index: 0, tipo: 1 }, { id: 22, name: 'Z1', node: ad.self, index: 0, tipo: 0 }] };
t(L.auditTarget({ origem: 13, acao: 4, alvo: 0, node: ad.self }, own) === 'Motor' && L.auditTarget({ origem: 2, acao: 0, alvo: 0, node: ad.self }, own) === 'Z1', 'alvo: saída do gateway leva o nome da zona');
t(alvo(2, 1, 3, 0x999) === '', 'alvo: nó desconhecido não arrisca');

// ---- meteorologia ----
t(L.parseDeg('-22,9068') === -22.9068 && L.parseDeg(' -22.5 ') === -22.5 && L.parseDeg('') === 0 && Number.isNaN(L.parseDeg('22,9,1')), 'parseDeg');
const wx = { enabled: true, lat: -22, lon: -47, rules: [{ triggered: true, zonaIds: [1], nome: 'R' }] };
t(L.suppressed(wx, 'zonaIds')[1] === 'R' && !L.suppressed({ ...wx, enabled: false }, 'zonaIds')[1] && !L.suppressed({ ...wx, lat: 0, lon: 0 }, 'zonaIds')[1], 'suspensão só com a meteorologia ligada');

// ---- nvDigitalSensors: só tipo 0 ----
const digs = L.nvDigitalSensors(sensors, 0xa1b2c3d4);
t(digs.length === 1 && digs[0].nome === 'Nível', 'nvDigitalSensors filtra só digitais (tipo 0)');
t(L.nvDigitalSensors(sensors, 0xd1e2f3a4).length === 0, 'nvDigitalSensors vazio p/ nó sem sensores');

// ---- card da lista ----
const d = { stations, zones, sensors, rules: [rule] };
const card = L.nvCardHtml(rule, d);
t(card.includes('Horta Norte') && card.includes('Nível'), 'card mostra estação/boia');
t(card.includes('Liga Horta quando a boia está ativa'), 'card mostra bomba e polaridade');
t(card.includes('ligada 5 min, desligada 10 min') && card.includes('após 1 h sem sinal'), 'card mostra durações formatadas');
t(card.includes('data-nedit="1"') && card.includes('role="button"'), 'card editável, também por teclado');
t(!/0x[0-9a-f]+/.test(card), 'card não mostra hex cru quando há nomes');
const xss = [{ node: 0xa1b2c3d4, sensores: [{ idx: 1, nome: '<img onerror=1>', tipo: 0 }] }];
const xssCard = L.nvCardHtml(rule, { ...d, sensors: xss });
t(xssCard.includes('&lt;img onerror=1&gt;') && !xssCard.includes('<img onerror=1>'), 'card escapa nome de sensor (XSS)');

// ---- tela lista ----
const listHtml = L.nvListHtml(d);
t(listHtml.includes('+ Nova regra') && listHtml.includes('data-nedit="1"'), 'lista: botão nova + card');
t(L.nvListHtml({ ...d, rules: [] }).includes('Nenhuma regra de nível.'), 'lista vazia');
const listFull = L.nvListHtml({ ...d, rules: [rule, rule, rule, rule] });
t(listFull.includes('Limite de 4 regras atingido.') && !listFull.includes('+ Nova regra'), 'lista no limite esconde nova regra');

// ---- formulário ----
const edit = L.nvEditHtml(rule, d);
t(edit.includes(`pill active" data-set="sensorNode:${A}"`), 'edição: estação selecionada');
t(edit.includes('pill active" data-set="sensorIdx:1"'), 'edição: boia selecionada');
t(edit.includes('Nível') && !edit.includes('Pressão'), 'edição: boia lista só digitais');
t(edit.includes('seg active" data-set="ligaQuandoAtivo:1"'), 'edição: polaridade ativa');
t(edit.includes('pill active" data-set="targetZoneId:1"'), 'edição: bomba selecionada');
t(edit.includes('Reservatório baixo'), 'edição: explica a polaridade');
t(L.nvEditHtml({ ...rule, ligaQuandoAtivo: false }, d).includes('seg active" data-set="ligaQuandoAtivo:0"'), 'edição: polaridade inativa');
t(L.nvEditHtml({ ...rule, sensorNode: 0xd1e2f3a4, sensorIdx: '' }, d).includes('Esta placa não tem entradas nem sensores de contato.'), 'edição: estado sem boia');

{
  const why = (st, sens) => L.nvEditHtml({ sensorNode: 7, sensorIdx: '' }, { stations: [{ node: 7, ...st }], sensors: sens, zones, rules: [] });
  t(/ainda não enviou as leituras/.test(why({ sensorMask: 3 }, [])), 'estação muda: diz que falta a leitura');
  t(/não tem entradas/.test(why({ sensorMask: 0 }, [])), 'estação sem entradas nem sensores');
  const inputs = [{ node: 7, inputs: [{ i: 0, mode: 3 }, { i: 1, mode: 0 }, { i: 2, mode: 6 }] }];
  const din = L.nvEditHtml({ sensorNode: 7, sensorIdx: 5, ligaQuandoAtivo: true }, { stations: [{ node: 7 }], sensors: [], zones, rules: [], inputs });
  t(!/Entrada 1</.test(din) && /Entrada 2</.test(din) && /Entrada 3</.test(din), 'oferece só as entradas livres ou já de nível');
  t(/Fechada/.test(din), 'entrada: contato fechado ou aberto');
  t(/é boia/.test(why({ sensorMask: 1 }, [{ node: 7, sensores: [{ idx: 0, tipo: 1 }] }])), 'só sensor de medida');
}
if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
console.log('OK: helpers de nível');
// eval de app.js agenda setInterval (poll da Visão Geral) que mantém o event loop vivo;
// saída explícita p/ o teste terminar em CI em vez de pendurar.
process.exit(0);
