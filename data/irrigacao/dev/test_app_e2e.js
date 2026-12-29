// Aplicativo contra um servidor MQTT de verdade, com um gateway falso: o que o teste de unidade não vê é o comportamento
// do servidor (mensagem retida, última vontade, login recusado, separação por usuário).
// Sem MQTT_URL sobe um Mosquitto no Docker (contêiner mqtt-app-test) e apaga no fim. Com MQTT_URL usa o servidor dado;
// MQTT_LOGINS="usuario:senha,usuario:senha" traz dois logins separados pela regra "fazenda/%u/#".
'use strict';
const { execFileSync } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { FakeGateway, mqtt } = require('./fake_gateway.js');
const T = require('../app/mqtt-transport.js');

const NAME = 'mqtt-app-test';
const IMAGE = 'eclipse-mosquitto:2';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const secret = () => T.hex(10);
let fail = 0;
const t = (cond, msg) => { console.log((cond ? 'ok   ' : 'FAIL ') + msg); if (!cond) fail++; };

const docker = (...a) => execFileSync('docker', a, { encoding: 'utf-8', stdio: ['ignore', 'pipe', 'pipe'], env: { ...process.env, MSYS_NO_PATHCONV: '1' } });
function mosquitto(logins) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'mqtt-app-'));
  fs.writeFileSync(path.join(dir, 'permissoes'), 'pattern readwrite fazenda/%u/#\n');
  fs.writeFileSync(path.join(dir, 'mosquitto.conf'), 'per_listener_settings false\nallow_anonymous false\npassword_file /tmp/senhas\nacl_file /tmp/permissoes\n' +
    'persistence false\nmax_packet_size 40960\nlistener 9001\nprotocol websockets\n');
  const users = logins.map(([u, p]) => `mosquitto_passwd -b /tmp/senhas ${u} ${p}`).join(' && ');
  docker('run', '-d', '--name', NAME, '-p', '127.0.0.1:29001:9001', '-v', `${dir}:/origem:ro`, IMAGE, 'sh', '-c',
    `cp /origem/* /tmp/ && touch /tmp/senhas && ${users} && chmod 700 /tmp/senhas /tmp/permissoes && chown mosquitto /tmp/senhas /tmp/permissoes && exec mosquitto -c /tmp/mosquitto.conf`);
  return () => {
    docker('rm', '-f', NAME);
    fs.rmSync(dir, { recursive: true });
  };
}

async function main() {
  let url = process.env.MQTT_URL;
  let logins = (process.env.MQTT_LOGINS || '').split(',').filter(Boolean).map((x) => x.split(':'));
  let clean = () => {};
  if (!url) {
    logins = [['sitio_a', secret()], ['sitio_b', secret()]];
    clean = mosquitto(logins);
    url = 'ws://127.0.0.1:29001/mqtt';
    await sleep(2500);
  }
  try {
    await run(url, logins);
  } finally {
    clean();
  }
}

async function run(url, [[userA, passA], [userB, passB]]) {
  const u = new URL(url);
  const farm = (usuario, senha) => ({ servidor: u.hostname, porta: +u.port, caminho: u.pathname, tls: u.protocol === 'wss:', usuario, senha });
  const app = (f, onChange) => {
    const link = T.create({ mqtt, farm: f, cid: T.hex(8), onChange });
    link.connect();
    const call = (m, r, b, ms = 15000) => link.call(m, r, b, AbortSignal.timeout(ms));
    return { link, call, get: async (r) => (await call('GET', r, {}, 10000)).body };
  };
  const until = async (ok, ms) => {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) if (await ok()) return true;
    return false;
  };

  t((await T.probe(mqtt, farm(userA, 'errada'))) === 'senha', 'Testar: senha errada');
  t((await T.probe(mqtt, farm(userA, passA))) === 'ausente', 'Testar: login certo sem gateway');
  t((await T.probe(mqtt, { ...farm(userA, passA), porta: 1 })) === 'servidor', 'Testar: servidor não responde');

  const gwA = await new FakeGateway({ url, user: userA, pass: passA, clockS: 400 }).start();
  const gwB = await new FakeGateway({ url, user: userB, pass: passB }).start();
  t((await T.probe(mqtt, farm(userA, passA))) === 'ok', 'Testar: tudo certo');

  // Relógio do aparelho 400 s atrasado em relação ao do gateway.
  const a = app(farm(userA, passA));
  const ov = await a.get('/overview');
  t(ov.farmName && gwA.requests.length === 0, 'tela inicial abre sem nenhum pedido');
  t(!a.link.status().fresh, 'resumo guardado com hora 400 s à frente: idade desconhecida até chegar um ao vivo');
  await gwA.summary();
  t(await until(() => a.link.status().fresh, 2000), 'resumo ao vivo: dados atuais');
  let r = await a.call('POST', '/command', { kind: 'close', zoneId: 1 });
  t(r.status === 200 && r.body.ok, 'comando aceito com o relógio corrigido (sem isso seria 408)');

  // Todas as leituras liberadas respondem igual ao painel.
  for (const route of ['/zones', '/programs', '/groups', '/groups/status', '/stations', '/sensors', '/interlocks', '/levels', '/acionamento', '/alerts', '/audit?fmt=json&n=500', '/weather', '/time', '/survey', '/remote']) {
    r = await a.call('GET', route);
    t(r.status === 200 && r.body, 'GET ' + route);
  }
  t(!gwA.requests.some((q) => /n=500/.test(q.r)), 'audit nunca pede mais de 250');
  t(!gwA.requests.some((q, i, l) => i >= 5 && q.at - l[i - 5].at < 1000), 'ritmo abaixo de 5 pedidos por segundo');

  r = await a.call('POST', '/command', { kind: 'open', zoneId: 9, durationS: 600 });
  t(r.status === 200 && await until(async () => (await a.get('/zones')).find((z) => z.id === 9).aberta, 6000), 'abrir zona: o estado chega pelo resumo');
  const n = gwA.requests.filter((q) => q.r === '/zones').length;
  await a.get('/zones');
  t(gwA.requests.filter((q) => q.r === '/zones').length === n, 'lista não é pedida de novo');
  const z = { id: 40, name: 'Nova <b>', node: 0xa1b2c3d4, tipo: 0, index: 1, maxMin: 30, padraoMin: 10 };
  t((await a.call('POST', '/zones', z)).status === 200 && (await a.get('/zones')).some((x) => x.id === 40), 'zona gravada aparece na lista');

  // Comando executado cuja resposta se perdeu.
  gwA.answers.command = 'mudo';
  let ran = gwA.executed.length;
  r = await a.call('POST', '/command', { kind: 'close', zoneId: 9 }, 1500);
  t(/confira o estado/.test(r.body.aviso), 'resposta perdida: sem confirmação');
  await sleep(1500);
  t(gwA.executed.length === ran + 1, 'resposta perdida: executado uma vez só');
  delete gwA.answers.command;

  // O gateway reconecta com sessão nova entre o toque e a chegada do pedido.
  gwA.session = 'deadbeef';
  gwA.client.publish(`fazenda/${userA}/gw/estado`, JSON.stringify({ v: 1, online: true, sessao: 'deadbeef' }), { qos: 1, retain: true });
  ran = gwA.executed.length;
  r = await a.call('POST', '/command', { kind: 'close', zoneId: 9 });
  t((r.status === 409 && gwA.executed.length === ran) || r.status === 200, 'sessão trocada: recusa ou já sabia da nova');
  gwA.session = 'feedbeef'; // agora sem avisar
  r = await a.call('POST', '/command', { kind: 'close', zoneId: 9 });
  t(r.status === 409 && gwA.executed.filter((q) => q.s === 'feedbeef').length === 0, 'sessão antiga: 409 e não reenvia');

  await gwA.restart();
  t(await until(() => a.link.status().fresh && a.link.status().session === gwA.session, 5000), 'gateway voltou com outra sessão');
  t((await a.get('/zones')).length > 0, 'listas relidas na sessão nova');

  // Um CID aceita só as próprias respostas; outra fazenda não vê nada.
  const spy = [];
  const b = app(farm(userB, passB));
  await b.get('/overview');
  const raw = mqtt.connect(url, { username: userB, password: passB, clientId: 'espia', reconnectPeriod: 0, timerVariant: 'native', forceNativeWebSocket: true, protocolVersion: 4 });
  raw.on('error', () => {});
  raw.on('message', (topic) => spy.push(topic));
  await new Promise((ok) => raw.on('connect', () => raw.subscribe(['#', `fazenda/${userA}/#`, 'fazenda/+/gw/resumo'], ok)));
  const seen = gwA.requests.length;
  if (raw.connected) raw.publish(`fazenda/${userA}/app/0123456789abcdef/pedido`, '{"v":1,"id":"00000000","m":"GET","r":"/zones"}');
  await gwA.summary();
  await a.get('/sensors');
  await sleep(500);
  t(!spy.some((x) => x.startsWith(`fazenda/${userA}/`)), 'login B não recebe nada da fazenda A');
  t(!gwA.requests.slice(seen).some((q) => q.cid === '0123456789abcdef'), 'login B não alcança o gateway A');
  raw.end(true);

  gwA.crash();
  t(await until(() => a.link.status().online === false, 10000), 'gateway caiu: a última vontade avisa');
  ran = gwA.requests.length;
  r = await a.call('POST', '/command', { kind: 'open', zoneId: 9, durationS: 60 });
  t(/não enviado/.test(r.body.aviso), 'gateway fora: comando não sai');
  await gwA.start();
  t(await until(() => a.link.status().fresh, 5000), 'gateway de volta');
  await sleep(500);
  t(!gwA.requests.slice(ran).some((q) => q.m === 'POST'), 'nada do que foi pedido antes aparece depois');

  // Resumo guardado de um gateway que sumiu sem a última vontade chegar.
  gwB.quiet = true;
  gwB.patch = (s) => ({ ...s, hora: s.hora - 900 });
  await gwB.summary();
  const c = app(farm(userB, passB));
  await c.get('/overview');
  t(c.link.status().online && !c.link.status().fresh && c.link.status().age > 800, 'resumo guardado velho não parece novo');

  [a, b, c].forEach((x) => x.link.stop());
  gwA.crash();
  gwB.crash();
}

main().catch((e) => { console.error(e); fail++; }).then(() => {
  console.log(fail ? `\n${fail} verificação(ões) falharam` : '\nOK: aplicativo de ponta a ponta');
  process.exit(fail ? 1 : 0);
});
