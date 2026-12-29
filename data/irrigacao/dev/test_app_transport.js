// Regras do aplicativo que decidem se uma válvula se mexe ou se a pessoa vê um estado falso: comando que sai duas vezes,
// comando mandado com dados velhos, resumo guardado no servidor passando por atual, relógio corrigido pela mensagem errada.
// Servidor MQTT de mentira e relógio falso; o caminho completo está em test_app_e2e.js.
const { mock } = require('node:test');
const { EventEmitter } = require('events');
const T = require('../app/mqtt-transport.js');

const T0 = 1800000000000;
mock.timers.enable({ apis: ['setTimeout', 'Date'], now: T0 });
const flush = async () => { for (let i = 0; i < 6; i++) await new Promise((r) => setImmediate(r)); };
const tick = async (ms) => {
  for (; ms > 0; ms -= 100) {
    mock.timers.tick(Math.min(ms, 100));
    await flush();
  }
};

let fail = 0;
const t = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); fail++; } };

const farm = { servidor: 'mqtt.exemplo.com', porta: 443, caminho: '/mqtt', tls: true, usuario: 'sitio', senha: 'x' };
const S1 = '11111111';
const S2 = '22222222';
const CID = 'aaaaaaaaaaaaaaaa';

// Cada conexão nova fica em `net.last`; `net.sent` junta os pedidos de todas.
function setup(opts = {}) {
  const net = { sent: [], conns: 0, opts: [], estado: { v: 1, online: true, sessao: S1 }, ...opts };
  net.connect = (url, o) => {
    const c = (net.last = new EventEmitter());
    net.conns++;
    net.opts.push({ url, ...o });
    c.subscribe = (topics, a, b) => {
      const cb = b || a;
      if (typeof cb === 'function') cb(null, [{ qos: 1 }]);
      if (net.estado) c.emit('message', 'fazenda/sitio/gw/estado', Buffer.from(JSON.stringify(net.estado)), { retain: true });
    };
    c.publish = (topic, p, o2) => net.sent.push({ topic, o: o2, ...JSON.parse(p) });
    c.end = () => { c.ended = true; };
    return c;
  };
  net.gw = (kind, m, retain) => net.last.emit('message', 'fazenda/sitio/' + kind, Buffer.from(typeof m === 'string' ? m : JSON.stringify(m)), { retain: !!retain });
  net.summary = (over, retain) => net.gw('gw/resumo', {
    v: 1, sessao: S1, n: (net.n = (net.n || 0) + 1), hora: Math.floor(Date.now() / 1000), geral: { alertCount: 0, runningRemainS: 0, farmName: 'Sítio' },
    zonas: [{ id: 1, a: 0, r: 0 }], est: [{ n: '!0000000a', s: 100, v: 1290 }], rev: { zonas: 1, prog: 1, grupos: 1, est: 1, regras: 1 }, ...over,
  }, retain);
  net.reply = (q, st, b) => net.gw('gw/resposta/' + CID, { v: 1, id: q.id, st, ...(b === undefined ? {} : { b }) });
  net.of = (m, r) => net.sent.filter((q) => q.m === m && q.r === r);
  net.link = T.create({ mqtt: net, farm, cid: CID });
  net.link.connect();
  net.up = () => net.last.emit('connect');
  return net;
}
const abortAfter = (ms) => {
  const a = new AbortController();
  setTimeout(() => a.abort(), ms);
  return a.signal;
};
const watch = (p) => {
  const w = {};
  p.then((v) => (w.v = v), (e) => (w.e = e));
  return w;
};
const OPEN = { kind: 'open', zoneId: 1, durationS: 60 };
const post = (net, body = OPEN, route = '/command') => watch(net.link.call('POST', route, body, abortAfter(15000)));
const get = (net, route) => watch(net.link.call('GET', route, {}, abortAfter(10000)));

async function run() {
  // ----- Conexão -----
  let net = setup();
  t(net.opts[0].url === 'wss://mqtt.exemplo.com:443/mqtt' && net.opts[0].clientId === 'app-' + CID, 'endereço e identificador');
  t(net.opts[0].reconnectPeriod === 0 && net.opts[0].clean === true, 'a biblioteca não reconecta sozinha: reenviaria comando pendente');
  let bad = false;
  try { T.urlOf({ ...farm, tls: false }); } catch (e) { bad = true; }
  t(bad, 'ws:// para fora da rede local é recusado');
  t(T.urlOf({ ...farm, tls: false, servidor: '192.168.0.9', porta: 9001 }) === 'ws://192.168.0.9:9001/mqtt', 'ws:// em IP privado');
  t(!T.isPrivate('localhost.evil.com') && !T.isPrivate('10.evil.com') && !T.isPrivate('172.32.0.1') && T.isPrivate('172.20.0.1'), 'rede privada');

  // ----- Pedido e resposta -----
  let ov = get(net, '/overview');
  net.up();
  await flush();
  t(!ov.v, 'overview espera o resumo');
  net.summary();
  await flush();
  t(ov.v && ov.v.body.farmName === 'Sítio' && net.sent.length === 0, 'overview sai do resumo, sem pedido');
  let p = post(net);
  await flush();
  let q = net.sent[0];
  t(q && q.topic === `fazenda/sitio/app/${CID}/pedido` && q.o.qos === 1 && q.o.retain === false, 'tópico, QoS 1, não retida');
  t(q.v === 1 && /^[0-9a-f]{8}$/.test(q.id) && q.s === S1 && q.m === 'POST' && q.r === '/command' && q.t === Math.round(Date.now() / 1000) && q.b.zoneId === 1, 'campos do pedido');
  net.reply({ id: 'ffffffff' }, 200, { ok: true });
  await flush();
  t(!p.v, 'resposta de outro pedido é ignorada');
  net.reply(q, 200, { ok: true });
  await flush();
  t(p.v.status === 200 && p.v.body.ok, 'resposta entregue');

  // ----- POST nunca sai duas vezes -----
  net.sent.length = 0;
  p = post(net);
  await tick(14900);
  t(!p.v, 'espera até 15 s');
  await tick(200);
  t(p.v && /confira o estado/i.test(p.v.body.aviso) && !p.v.body.ok, 'sem resposta: "sem confirmação, confira o estado"');
  await tick(60000);
  t(net.of('POST', '/command').length === 1, 'sem resposta: não reenvia');
  net.summary();
  p = post(net);
  await flush();
  net.last.emit('close');
  await flush();
  t(p.v && p.v.body.aviso, 'conexão caiu com o comando no ar: avisa na hora');
  const before = net.of('POST', '/command').length;
  await tick(3000);
  net.up();
  net.summary();
  await tick(20000);
  t(net.conns === 2 && net.of('POST', '/command').length === before, 'reconectou: não reenvia');

  for (const [st, re] of [[408, /hora deste aparelho/], [429, /ocupado/], [409, /reconectou/]]) {
    net = setup();
    net.up();
    net.summary();
    p = post(net);
    await flush();
    if (st === 409) net.estado = { v: 1, online: true, sessao: S2 };
    net.reply(net.sent[0], st);
    await tick(20000);
    t(p.v.status === st && re.test(p.v.body.errors[0]) && net.sent.length === 1, `POST com ${st}: avisa e não reenvia`);
    if (st === 409) t(net.link.status().session === S2, '409: releu gw/estado');
  }

  // ----- GET pode repetir -----
  net = setup();
  net.up();
  net.summary();
  let g = watch(net.link.call('GET', '/audit?fmt=json&n=500', {}, abortAfter(25000)));
  await flush();
  t(net.sent[0].r === '/audit?fmt=json&n=250' && !('t' in net.sent[0]) && !('b' in net.sent[0]), 'audit limitado a 250; GET sem hora nem corpo');
  await tick(10100);
  t(net.sent.length === 2 && net.sent[1].id !== net.sent[0].id, 'GET sem resposta em 10 s: repete com outro id');
  net.reply(net.sent[1], 200, []);
  await flush();
  t(g.v && g.v.status === 200, 'GET repetido responde');
  g = get(net, '/sensors');
  await tick(300);
  net.estado = { v: 1, online: true, sessao: S2 };
  net.reply(net.sent[2], 409);
  await tick(500);
  t(net.sent[3] && net.sent[3].s === S2, 'GET com 409: segue com a sessão nova');

  // ----- Ritmo -----
  net = setup();
  net.up();
  net.summary();
  const at = [];
  const pub = net.last.publish;
  net.last.publish = (...a) => { at.push(Date.now()); pub(...a); };
  for (let i = 0; i < 12; i++) get(net, '/sensors');
  await tick(500);
  post(net);
  await tick(5000);
  t(at.length === 13 && at.every((x, i) => i < 5 || x - at[i - 5] > 1000), 'nunca mais de 5 pedidos em 1 s');
  t(net.sent.findIndex((x) => x.m === 'POST') <= 3, 'comando passa à frente das leituras');

  // ----- Idade dos dados -----
  const hora = () => Math.floor(Date.now() / 1000);
  net = setup();
  net.up();
  net.summary({ hora: hora() - 600 }, true);
  t(Math.floor(net.link.status().age) === 600 && !net.link.status().fresh, 'resumo retido velho: idade pela hora de geração');
  p = post(net);
  await flush();
  t(p.v && /não enviado/.test(p.v.body.aviso) && net.sent.length === 0, 'dados antigos: comando nem sai');
  net.summary({ hora: hora() + 600 }, true);
  t(!net.link.status().fresh, 'retido com hora no futuro: relógio do aparelho atrasado, idade desconhecida');
  net.summary({ hora: hora() + 600 });
  t(net.link.status().fresh, 'ao vivo: corrige o relógio');
  p = post(net);
  await flush();
  t(net.sent[0].t === hora() + 600, 'POST leva a hora do gateway');
  await tick(149000);
  t(net.link.status().fresh, 'com 149 s ainda vale');
  await tick(3000);
  t(!net.link.status().fresh, 'passou de 150 s: antigo');

  net = setup();
  net.up();
  net.summary({ hora: hora() - 600 }, true);
  net.summary({ hora: 0 }, true);
  t(!net.link.status().fresh, 'retido de gateway sem hora: idade desconhecida');

  // O aparelho dormiu: mensagens "ao vivo" paradas na rede chegam juntas, com hora velha.
  net = setup();
  net.up();
  net.summary();
  mock.timers.setTime(Date.now() + 900000);
  net.summary({ hora: hora() - 840 });
  net.summary({ hora: hora() - 780 });
  t(!net.link.status().fresh && net.link.status().age > 700, 'resumos atrasados não passam por novos');
  net.summary();
  t(net.link.status().fresh, 'o primeiro em dia vale');
  mock.timers.setTime(Date.now() + 300000); // agora o relógio do aparelho é que foi adiantado 5 min
  net.summary({ hora: hora() - 300 });
  t(!net.link.status().fresh, 'uma amostra só não basta para mudar o relógio');
  await tick(10000);
  net.summary({ hora: hora() - 300 });
  t(net.link.status().fresh, 'duas no mesmo ritmo: relógio do aparelho mudou');

  // ----- online:false -----
  net = setup();
  net.up();
  net.summary();
  net.gw('gw/estado', { v: 1, online: false });
  t(!net.link.status().fresh, 'gateway desligado: antigo na hora');
  p = post(net);
  g = get(net, '/sensors');
  await flush();
  t(p.v && g.e && net.sent.length === 0, 'gateway desligado: nada sai');

  // ----- Listas -----
  net = setup();
  net.up();
  net.summary();
  const answer = (r, b) => net.reply(net.sent.filter((x) => x.r === r).pop(), 200, b);
  const zones = [{ id: 1, name: 'A', aberta: false, restanteS: 0 }, { id: 2, name: 'B', aberta: false, restanteS: 0 }];
  g = get(net, '/zones');
  await flush();
  answer('/zones', zones);
  await tick(2000);
  net.summary({ zonas: [{ id: 1, a: 1, r: 50 }] });
  g = get(net, '/zones');
  await flush();
  t(g.v.body[0].aberta && g.v.body[0].restanteS === 50 && net.of('GET', '/zones').length === 1, 'estado da zona vem do resumo, sem novo pedido');
  await tick(10000);
  g = get(net, '/zones');
  await flush();
  t(g.v.body[0].restanteS === 40, 'tempo restante desconta a idade do resumo');
  net.summary({ rev: { zonas: 2, prog: 1, grupos: 1, est: 1, regras: 1 } });
  g = get(net, '/zones');
  await flush();
  t(net.of('GET', '/zones').length === 2, 'rev mudou: pede de novo');
  answer('/zones', zones);
  await flush();
  p = post(net, { id: 1 }, '/zones');
  await tick(300);
  net.reply(net.of('POST', '/zones')[0], 200, { ok: true });
  await flush();
  g = get(net, '/zones');
  await tick(300);
  t(net.of('GET', '/zones').length === 3, 'depois de gravar: pede de novo sem esperar o rev');
  answer('/zones', zones);
  await tick(1000);
  net.gw('gw/estado', { v: 1, online: true, sessao: S2 });
  net.summary({ sessao: S2, n: 1, rev: { zonas: 2, prog: 1, grupos: 1, est: 1, regras: 1 } });
  g = get(net, '/zones');
  await tick(300);
  t(net.of('GET', '/zones').length === 4, 'sessão nova com o mesmo rev: pede de novo');

  net = setup();
  net.up();
  net.summary();
  g = get(net, '/stations');
  await flush();
  net.reply(net.sent[0], 200, [{ node: 10, heard: true, secsSinceHeard: 100, vbatCentiV: 1290, snrQuarterDb: 8 }]);
  await tick(5000);
  net.summary({ est: [{ n: '!0000000a', s: 105, v: 1280 }] });
  g = get(net, '/stations');
  await flush();
  t(net.sent.length === 1 && g.v.body[0].secsSinceHeard === 105 && g.v.body[0].vbatCentiV === 1280, 'estações: contato e bateria do resumo');
  net.summary({ est: [{ n: '!0000000a', s: 1, v: 1280 }] });
  g = get(net, '/stations');
  await tick(300);
  t(net.sent.length === 2, 'a estação falou: sinal e sincronia são pedidos de novo');

  // ----- Funções recusadas -----
  net = setup();
  net.up();
  net.summary();
  for (const [m, r, b] of [['GET', '/export'], ['POST', '/stations/delete', {}], ['POST', '/stations/config', {}], ['POST', '/time', {}], ['GET', '/mqtt'], ['POST', '/import', {}], ['POST', '/command', { kind: 'approve_pairing' }]]) {
    const a = await net.link.call(m, r, b, abortAfter(1000));
    t(a.status === 403 && /painel da fazenda/.test(a.body.errors[0]), `${m} ${r}: só no painel`);
  }
  t(net.sent.length === 0, 'rotas locais nem saem do aparelho');
  g = get(net, '/weather');
  await flush();
  net.reply(net.sent[0], 404);
  await flush();
  t(g.v.status === 404 && net.link.isDenied('GET', '/weather') && !net.link.isDenied('GET', '/zones'), '404: função escondida');
  p = post(net, { id: 1 }, '/zones');
  await tick(300);
  net.reply(net.sent[1], 403, { errors: ['regra do painel'] });
  await flush();
  t(!net.link.isDenied('POST', '/zones'), 'recusa com motivo não esconde a função');

  // ----- Senha recusada e lixo na rede -----
  net = setup();
  net.last.emit('error', { code: 5 });
  await tick(300000);
  t(net.conns === 1 && net.link.status().refused, 'senha recusada: não insiste (o servidor bloquearia o endereço)');
  net = setup();
  net.up();
  for (const x of ['', '[]', 'null', '{', '{"v":1}', '{"v":1,"geral":[]}', '{"v":1,"geral":{},"zonas":5,"est":[null,1],"rev":3}']) {
    net.gw('gw/resumo', x);
    net.gw('gw/estado', x);
    net.gw('gw/resposta/' + CID, x);
  }
  net.gw('gw/estado', { v: 2, online: true });
  t(net.link.status().newer && !net.link.status().fresh, 'versão desconhecida: avisa e não comanda');
}

run().catch((e) => { console.error(e); fail++; }).then(() => {
  if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
  console.log('OK: transporte MQTT do aplicativo');
  process.exit(0);
});
