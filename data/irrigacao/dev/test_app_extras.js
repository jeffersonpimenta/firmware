// Avisos, favoritas e histórico do aplicativo. O que se protege: aviso falso ou repetido (a pessoa desliga todos e perde
// o que importa), aviso de coisa antiga ao abrir, zona aberta sem confirmação e histórico que conta duas vezes.
const { boot, farm, stored, settle } = require('./app_env.js');

let fail = 0;
const t = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); fail++; } };
const ST = 0xa1b2c3d4;
const SELF = 0x0a0a0a0a;
const zones = [
  { id: 1, name: 'Horta <b>', node: ST, tipo: 0, index: 0, maxMin: 60, padraoMin: 20, aberta: false, restanteS: 0 },
  { id: 2, name: 'Motor', node: SELF, tipo: 1, index: 1, maxMin: 60, padraoMin: 10, aberta: false, restanteS: 0 },
];
const answers = { '/zones': zones, '/stations': [{ node: ST, name: 'Casa' }], '/overview': { selfNode: SELF, nowEpoch: 1800000000, hasRtc: true }, '/time': { tz: '<-03>3' } };

async function run() {
  const e = boot(stored([farm({ fav: { 1: 25 } })]), answers);
  await settle();

  // ----- Avisos: o que mudou entre dois momentos -----
  const step = e.js('Avisos.step');
  const snap = (o) => ({ ready: true, online: true, fresh: true, live: true, sessao: 'a', n: 1, open: new Set(), ov: { alertCount: 0 }, ...o });
  const kinds = (r) => r.events.map((x) => x.join(' ')).join('|');
  let m = {};
  let r = step(m, snap({ live: false, open: new Set([1]), ov: { alertCount: 3 } }), 0);
  t(!r.events.length && !r.alerts && r.first, 'ao abrir: zona aberta e alertas que já existiam não avisam');
  r = step(m, snap({ n: 2, open: new Set([1, 2]), ov: { alertCount: 4 } }), 1000);
  t(kinds(r) === 'zonas 2 aberta' && r.alerts, 'zona aberta e alerta novo');
  r = step(m, snap({ n: 2, open: new Set([1, 2]), ov: { alertCount: 4 } }), 2000);
  t(!r.events.length && !r.alerts, 'mesmo resumo não avisa de novo');
  r = step(m, snap({ n: 3, open: new Set([2]), ov: { alertCount: 4 } }), 3000);
  t(kinds(r) === 'zonas 1 fechada', 'zona fechada');
  step(m, snap({ ready: false, online: null, fresh: false }), 4000);
  r = step(m, snap({ live: false, n: 9, open: new Set([1, 2]), ov: { alertCount: 6 } }), 5000);
  t(!r.events.length && !r.alerts, 'aparelho reconectou: resumo retido é só ponto de partida');
  const off = snap({ n: 9, online: false, fresh: false });
  t(!step(m, off, 10000).events.length && !step(m, off, 29000).events.length, 'queda curta do gateway não avisa');
  t(kinds(step(m, off, 30001)) === 'gateway O gateway está sem conexão.', 'gateway fora há 20 s: avisa');
  t(!step(m, off, 60000).events.length, 'avisa uma vez só');
  t(kinds(step(m, snap({ n: 1, sessao: 'b' }), 70000)) === 'gateway O gateway voltou.', 'gateway de volta');
  t(!step(m, snap({ n: 2, sessao: 'c', open: new Set([1]) }), 71000).events.length, 'sessão nova: recomeça a comparação');
  m = {};
  const ask = (n, id) => snap({ n, sessao: 'p', open: new Set(), ov: { alertCount: 0, pairingPending: !!id, pairingNodeId: id } });
  const mp = {};
  step(mp, ask(1, 0), 0);
  t(/^parear Uma estação nova/.test(kinds(step(mp, ask(2, 7), 1000))), 'pedido de pareamento avisa');
  t(!step(mp, ask(3, 7), 2000).events.length && !step(mp, ask(4, 0), 3000).events.length, 'o mesmo pedido avisa uma vez só');
  step(m, off, 0);
  t(!step(m, off, 90000).events.length, 'aberto com o gateway já fora: não avisa');

  // ----- Avisos de todas as fazendas, cada uma com a sua comparação -----
  const notices = [];
  const reg = { showNotification: (title, o) => notices.push([title, o.body, o.data.fazenda, o.tag]), getNotifications: async () => [] };
  const N = Object.assign(function () {}, { permission: 'default', asked: 0, async requestPermission() { this.asked++; return (this.permission = 'granted'); } });
  let badge = -1;
  const w = boot(stored([farm({ nome: 'Norte' }), farm({ id: '00000002', nome: 'Sul', usuario: 'outro' })]), answers, {
    Notification: N, navigator: { userAgent: '', platform: '', setAppBadge: async (n) => (badge = n), serviceWorker: { ready: Promise.resolve(reg), addEventListener() {}, register: () => new Promise(() => {}) } } });
  await settle();
  const put = (id, n, open, alerts) => (w.state[id] = { live: true, sessao: id, n, ov: { alertCount: alerts }, zones: [1, 2].map((z) => ({ id: z, aberta: open.includes(z) })) });
  const tick = async () => { w.every.forEach((fn) => fn()); await settle(); };
  t(N.asked === 0, 'não pergunta antes de um toque');
  await w.js('Avisos.request()');
  await w.js('Avisos.request()');
  t(N.asked === 1, 'pergunta uma vez só');
  put('00000001', 1, [1], 1);
  put('00000002', 1, [], 2);
  await tick();
  t(!notices.length && badge === 3, 'ponto de partida: nada avisa; o número soma as fazendas');
  put('00000002', 2, [2], 2);
  await tick();
  t(notices.length === 1 && notices[0][0] === 'Sul' && notices[0][1] === 'Motor aberta.' && notices[0][2] === '00000002', 'fazenda fora da tela avisa com o nome dela: ' + JSON.stringify(notices));
  put('00000001', 2, [1, 2], 1);
  await tick();
  t(notices.length === 2 && notices[1][0] === 'Norte' && notices[1][3] !== notices[0][3], 'mesma zona em outra fazenda é outro aviso');

  // ----- Favoritas -----
  e.js("nav('overview')");
  await settle();
  await settle();
  t(/Favoritas/.test(e.view.html) && /value="25"/.test(e.view.html) && !/Motor/.test(e.view.html.split('Favoritas')[1].split('</section>')[0]), 'favorita com o tempo da última vez');
  t(!e.view.html.includes('Horta <b>'), 'nome escapado');
  t(e.view.html.indexOf('data-closeall') < e.view.html.indexOf('Favoritas'), 'Fechar tudo vem antes');
  const field = e.view.querySelector('[data-favmin="1"]');
  field.value = '61';
  await e.tap('favopen');
  t(!e.posts.length, 'tempo acima do limite da zona é recusado');
  field.value = '30';
  await e.tap('favopen');
  t(!e.posts.length, 'abrir pede confirmação antes');
  await e.confirm();
  t(e.posts.length === 1 && e.posts[0][0] === '/command' && e.posts[0][1].kind === 'open' && e.posts[0][1].zoneId === 1 && e.posts[0][1].durationS === 1800, 'confirmado: um comando só');
  t(e.saved().fazendas[0].fav[1] === 30, 'guarda o tempo usado');
  e.js("nav('zones')");
  await settle();
  await settle();
  await e.tap('fav');
  t(!(1 in e.saved().fazendas[0].fav), 'estrela na tela Zonas tira a favorita');
  await e.tap('fav');
  t(e.saved().fazendas[0].fav[1] === 20, 'e põe de volta com o tempo padrão da zona');

  // ----- Histórico -----
  const day = 20000 * 86400;
  const row = (ts, origem, acao, alvo, node, resultado = 0) => ({ ts, origem, acao, alvo, node, resultado });
  const rows = [
    row(day + 100, 2, 0, 1, ST), row(day + 110, 9, 0, 1, ST), // o mesmo acionamento, contado pelo grupo e pela estação
    row(day + 5000, 1, 0, 1, ST), row(day + 5100, 1, 0, 1, ST, 1), row(day + 6000, 1, 1, 1, ST),
    row(day + 86400 + 50, 2, 3, 1, SELF), row(day + 86400 + 60, 13, 0, 1, 0), row(0, 2, 0, 1, ST),
  ];
  const d = { rows, zones, stations: answers['/stations'], programs: [], self: SELF, now: day + 3 * 86400 };
  const got = e.js('openings')(rows, d);
  t(JSON.stringify(got.map((o) => o.zone)) === '[1,1,2]', 'conta cada abertura confirmada uma vez: ' + JSON.stringify(got));
  const html = e.js('daysHtml')(d);
  t((html.match(/class="hrow"/g) || []).length === 4, 'um dia por linha, só a partir do primeiro registro');
  t(/Horta &lt;b&gt; \(2\)/.test(html) && !html.includes('Horta <b>') && !/style=/.test(html), 'zonas do dia, sem HTML solto nem estilo embutido (CSP)');
  const u = { id: 1, totalS: 181500, partidas: 412, parcialS: 0, parcialPartidas: 0, desde: day, dias: [2700, 5400, 0, 0, 0, 0, 60] };
  const cards = e.js('zonesUseHtml')({ ...d, usage: [u] });
  t(/50 h 25 min/.test(cards) && /412 partidas/.test(cards) && /2 h 16 min/.test(cards) && !cards.includes('Horta <b>'), 'horas da zona');
  t(!/data-uzero/.test(cards), 'nada na parcial: sem o que zerar');
  t(!/Total/.test(e.js('zonesUseHtml')({ ...d, usage: [] })), 'gateway com firmware anterior: sem horas');
  t(/não tem registros/.test(e.js('daysHtml')({ ...d, rows: [] })), 'sem registros');
}
run().catch((x) => { console.error(x); fail++; }).then(() => {
  if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
  console.log('OK: avisos, favoritas e histórico');
  process.exit(0);
});
