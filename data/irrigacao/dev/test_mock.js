const fs = require('fs');
let mockCode = fs.readFileSync('mock.js', 'utf-8');

// Simula ambiente browser
global.window = { fetch: null };
global.Response = class Response {
  constructor(body, opts = {}) {
    this.body = body;
    this.status = opts.status || 200;
    this.headers = opts.headers || {};
    this.ok = this.status >= 200 && this.status < 300;
  }
  json() {
    try {
      return Promise.resolve(JSON.parse(this.body));
    } catch (e) {
      return Promise.reject(e);
    }
  }
};
global.location = { search: '' };

// Executa mock.js using Function with global scope
// Change 'let STATE' to 'global.STATE' to make it globally accessible
mockCode = mockCode.replace('let STATE = ', 'global.STATE = ');
new Function(mockCode)();

// Testa consistência de STATE.levels com stations/zones/sensors
const STATE = global.STATE;

function digitalSensor(node, idx) {
  const st = STATE.sensors.find((s) => s.node === node);
  if (!st) return false;
  const sen = (st.sensores || []).find((x) => x.idx === idx);
  return !!sen && sen.tipo === 0;
}
function zoneExists(id) { return STATE.zones.some((z) => z.id === id); }

let fail = 0;
function check(cond, msg) { if (!cond) { console.error('FAIL:', msg); fail++; } }

check(Array.isArray(STATE.levels) && STATE.levels.length >= 2, 'levels deve ter >= 2 regras');
const polarities = new Set();
STATE.levels.forEach((r, i) => {
  check(digitalSensor(r.sensorNode, r.sensorIdx), `regra ${i}: sensor ${r.sensorIdx}@${r.sensorNode.toString(16)} deve ser digital existente`);
  check(zoneExists(r.targetZoneId), `regra ${i}: targetZoneId ${r.targetZoneId} deve existir em zones`);
  check((r.mensagem || '').length <= 23, `regra ${i}: mensagem <= 23 chars`);
  polarities.add(!!r.ligaQuandoAtivo);
});
check(polarities.size === 2, 'levels deve cobrir ambas polaridades (true e false)');

// Fase 9: mini-log da estação = /audit filtrado por node. Estação 0 precisa de >=1 evento.
check(
  Array.isArray(STATE.audit) && STATE.audit.some((a) => a.node === STATE.stations[0].node),
  'audit deve ter >=1 entrada do node da estação 0 (mini-log do sheet)'
);

// Fase 9: overview expõe estado de pareamento; quando pendente, tem nó válido.
check(typeof STATE.overview.pairingPending === 'boolean', 'overview.pairingPending deve ser boolean');
if (STATE.overview.pairingPending) {
  check(STATE.overview.pairingNodeId > 0, 'pairingPending=true exige pairingNodeId > 0 (card mostra o nó)');
}

// Fase 9: sheet de estação usa campos ricos + saídas p/ o teste de pulso.
STATE.stations.forEach((s, i) => {
  check(typeof s.hbMinutes === 'number', `estação ${i}: hbMinutes numérico`);
  check(typeof s.rssiDbm === 'number', `estação ${i}: rssiDbm numérico`);
  check(
    s.vbatAvisoCentiV > s.vbatCriticaCentiV,
    `estação ${i}: aviso (${s.vbatAvisoCentiV}) deve ser > crítica (${s.vbatCriticaCentiV})`
  );
  check(
    Array.isArray(s.outputs) && s.outputs.length >= 1 && s.outputs.every((o) => typeof o.index === 'number'),
    `estação ${i}: outputs[] com pelo menos 1 saída p/ o teste de pulso`
  );
});

// ---- Estado ao vivo (mesmo contrato do firmware), com relógio falso ----
let clockMs = 1800000000000;
Date.now = () => clockMs;
global.setTimeout = (fn) => { fn(); return 0; }; // sem a latência artificial
global.location = { search: '?mock=1' };
global.window = { fetch: null };
console.log = ((log) => (...a) => { if (!String(a[0]).startsWith('[MOCK]')) log(...a); })(console.log);
new Function(mockCode)();
const get = async (url) => (await window.fetch(url)).json();
const post = async (url, body) => {
  const r = await window.fetch(url, { method: 'POST', body: JSON.stringify(body) });
  return { status: r.status, ...(await r.json()) };
};
const zone = async (id) => (await get('/api/gateway/zones')).find((z) => z.id === id);
const command = (body) => post('/api/gateway/command', body);

async function testLiveState() {
  const zones = await get('/api/gateway/zones');
  check(zones.every((z) => typeof z.aberta === 'boolean' && Number.isInteger(z.restanteS)), 'zones: aberta/restanteS em todas');
  let ov = await get('/api/gateway/overview');
  check(ov.running && ov.runningZoneId === 1 && ov.runningRemainS === 840 && ov.runningRemainMin === 14, 'overview: programa com restante');
  check(ov.openCount === zones.filter((z) => z.aberta).length && ov.openCount > 0, 'overview: openCount = zonas abertas');
  check(ov.nowEpoch === clockMs / 1000, 'overview: nowEpoch');

  // Zona livre por rádio não existe no mock inicial além do gateway: cria uma.
  await post('/api/gateway/zones', { id: 20, name: 'Livre', node: 0x12345678, tipo: 1, index: 0, maxMin: 5, padraoMin: 2, aberta: true });
  check((await zone(20)).aberta === false, 'zona nova não nasce aberta');
  await command({ kind: 'open', zoneId: 20, durationS: 3600 });
  check((await zone(20)).aberta === false, 'comando sem ACK não aparece como aberta');
  clockMs += 1000;
  let z = await zone(20);
  check(z.aberta && z.restanteS === 299, `aberta com contagem limitada ao maxMin (${z.restanteS})`);
  clockMs += 60000;
  check((await zone(20)).restanteS === 239, 'restanteS desce com o tempo');
  check((await get('/api/gateway/overview')).runningZoneId === 1, 'abertura manual não vira programa');
  await command({ kind: 'close', zoneId: 20 });
  clockMs += 1000;
  z = await zone(20);
  check(!z.aberta && z.restanteS === 0, 'close limpa aberta/restanteS');
  await command({ kind: 'open', zoneId: 20, durationS: 60 });
  clockMs += 60000;
  check((await zone(20)).aberta === false, 'fecha sozinha no fim do tempo');

  await command({ kind: 'open', zoneId: 9, durationS: 600 });
  check((await zone(9)).aberta, 'saída do próprio gateway abre na hora');
  const all = await command({ kind: 'close_all' });
  check(all.ok === true && all.sent === 3, `close_all: ok/sent (${JSON.stringify(all)})`);
  clockMs += 1000;
  check(!(await zone(4)).aberta && (await zone(1)).aberta, 'close_all: bomba do grupo desliga antes da válvula');
  clockMs += 3000;
  ov = await get('/api/gateway/overview');
  check(ov.openCount === 0 && !ov.running && ov.runningRemainS === 0 && ov.runningRemainMin === 0, 'close_all: nada aberto nem em execução');
  check((await command({ kind: 'close_all' })).sent === 0, 'close_all sem nada aberto: sent 0');
  check((await command({ kind: 'open', zoneId: 99, durationS: 60 })).status === 400, 'zona inexistente: 400');

  const st = await get('/api/gateway/stations');
  check(st.every((s) => typeof s.heard === 'boolean'), 'stations: heard em todas');
  check(st.some((s) => !s.heard && s.secsSinceHeard === 0), 'stations: há uma nunca ouvida');

  let n = await get('/api/node/node');
  check(n.valveRemainS.length === n.numValves && n.valveRemainS[1] === 0 && !(n.valveStates & 2), 'node: valveRemainS por válvula');
  check((await post('/api/node/node/pulse', { valveId: 1, durationS: 10 })).ok, 'node: pulso aceito');
  clockMs += 4000;
  n = await get('/api/node/node');
  check(n.valveRemainS[1] === 6 && (n.valveStates & 2) !== 0, 'node: valveRemainS desce após o pulso');
  check((await post('/api/node/node/close', { valveId: 1 })).ok, 'node: close aceito');
  n = await get('/api/node/node');
  check(n.valveRemainS[1] === 0 && !(n.valveStates & 2), 'node: close zera');
  const bad = await post('/api/node/node/close', { valveId: 8 });
  check(bad.status === 400 && Array.isArray(bad.errors), 'node: close com valveId inválido dá 400');

  // Telas de serviço e firmware do portal do nó.
  await post('/api/node/node/pulse', { valveId: 0, durationS: 10 });
  let ota = await get('/api/node/ota/status');
  check(ota.cycleActive === true && ota.canArm === false, 'ota: válvula aberta impede atualizar');
  await post('/api/node/node/close', { valveId: 0 });
  ota = await get('/api/node/ota/status');
  check(ota.canArm === true && typeof ota.fwVersion === 'string' && ota.loaderPresent && ota.loaderBle, 'ota: pronto');
  const { log } = await get('/api/node/service/log');
  check(log.every((e, i) => !i || e.up >= log[i - 1].up), 'service/log: mais antigo primeiro');
  const read = () => post('/api/node/service/node/config/read', { node: '!e5f6a7b8' });
  const write = () => post('/api/node/service/node/config/write', { node: '!e5f6a7b8', route: 'direct', config: { hbMinutes: 25 } });
  check((await write()).status === 409, 'config/write sem leitura: 409');
  let cfg = await read();
  check(cfg.status === 202 && cfg.pending === true, 'config/read: pendente até o nó responder');
  clockMs += 5000;
  cfg = await read();
  check(cfg.status === 200 && cfg.configEpoch === 17 && cfg.pinsHbridgeA.length === 8 && cfg.sensores.length === 4, 'config/read: corpo completo');
  check((await write()).ok && (await write()).status === 409, 'config/write exige nova leitura depois de gravar');
  await read();
  clockMs += 5000;
  cfg = await read();
  check(cfg.hbMinutes === 25 && cfg.configEpoch === 18, 'config/read devolve a versão gravada');

  // O mock recusa o que o firmware recusa: sem id a UI não pode contar com numeração automática.
  const zona = { id: 0, name: 'Nova', node: 0xa1b2c3d4, tipo: 0, index: 3, maxMin: 60, padraoMin: 10 };
  const prog = { id: 0, enabled: false, daysMask: 1, startMinute: 360, steps: [{ zoneId: 1, durationMin: 5 }] };
  for (const [url, b] of [['/api/gateway/zones', zona], ['/api/gateway/programs', prog]]) {
    const semId = { ...b };
    delete semId.id;
    for (const bad of [b, semId]) {
      const r = await post(url, bad);
      check(r.status === 400 && r.errors.length === 1, url + ': id 0 ou ausente recusado');
    }
    check((await post(url, { ...b, id: 200 })).ok === true, url + ': id válido aceito');
  }
  // Acesso remoto: a senha nunca volta e não vale para outro servidor, porta ou usuário.
  const rm = { ativo: true, servidor: 'mqtt.a.com', porta: 8883, usuario: 'sitio' };
  check((await post('/api/gateway/mqtt', rm)).status === 400, 'mqtt: ligar sem senha recusado');
  let m = await post('/api/gateway/mqtt', { ...rm, senha: 'segredo' });
  check(m.status === 200 && m.temSenha && !JSON.stringify(m).includes('segredo'), 'mqtt: salva e não devolve a senha');
  check((await post('/api/gateway/mqtt', rm)).status === 200, 'mqtt: sem senha mantém a guardada');
  check((await post('/api/gateway/mqtt', { ...rm, porta: 8884 })).status === 400, 'mqtt: outra porta exige a senha');
  check((await post('/api/gateway/mqtt', { ...rm, servidor: '1.2.3.999', senha: 'x' })).status === 400, 'mqtt: IPv4 malformado');
  clockMs += 5000;
  m = await get('/api/gateway/mqtt');
  check(m.estado === 'conectado' && m.haS === 3 && m.servidor === 'mqtt.a.com', 'mqtt: estado e tempo');
  // Meteorologia: desligada de fábrica; recusas como no firmware.
  const wx = () => get('/api/gateway/weather');
  const wxPost = (p, b) => post('/api/gateway/weather' + p, b);
  let w = await wx();
  check(!w.enabled && !w.updatedEpoch && !w.anySuppressed, 'clima: desligado e sem consulta');
  check((await wxPost('/refresh', {})).status === 400, 'clima: atualizar desligado recusado');
  check((await wxPost('/config', { enabled: true, lat: 0, lon: 0 })).status === 400, 'clima: ligar sem local recusado');
  check((await wxPost('/config', { enabled: true, lat: 91, lon: 0 })).status === 400, 'clima: latitude fora da faixa');
  check((await wxPost('/config', { enabled: true, lat: -22.5, lon: -47 })).ok, 'clima: liga');
  check((await wxPost('/refresh', {})).status === 400, 'clima: atualizar sem Wi-Fi recusado');
  await post('/api/node/wifi/connect', { ssid: 'Casa', psk: '12345678' });
  check((await wxPost('/refresh', {})).ok, 'clima: atualizar');

  // Grupo irrigando: edição, exclusão e importação recusadas.
  const g1 = (await get('/api/gateway/groups'))[0];
  const z1 = { id: 1, name: 'Horta', node: 0xa1b2c3d4, tipo: 0, index: 0, maxMin: 45, padraoMin: 20 };
  await command({ kind: 'open', zoneId: 1, durationS: 600 });
  for (const [u, b] of [['groups', g1], ['groups/delete', { id: 1 }], ['zones', { ...z1, index: 5 }], ['zones/delete', { id: 1 }], ['import', {}]]) {
    const r = await post('/api/gateway/' + u, b);
    check(r.status === 400 && /irrigação/.test(r.errors[0]), u + ': recusado com o grupo irrigando');
  }
  check((await post('/api/gateway/zones', { ...z1, name: 'Horta 2' })).ok, 'grupo irrigando: renomear a zona é aceito');
  await command({ kind: 'close_all' });
  clockMs += 5000;
  check((await post('/api/gateway/groups', g1)).ok && (await post('/api/gateway/zones', z1)).ok, 'grupo parado: edição aceita');
  check(/no grupo/.test((await post('/api/gateway/zones/delete', { id: 1 })).errors[0]), 'zona em uso não é excluída');
  await post('/api/gateway/stations/config', { node: 0xa1b2c3d4, name: 'Açude' });
  check((await get('/api/gateway/stations'))[0].name === 'Açude', 'stations/config grava o nome');
  check((await wxPost('/refresh', {})).ok, 'clima: atualizar de novo');
  const { nowEpoch } = await get('/api/gateway/overview');
  const { updatedEpoch } = await get('/api/gateway/weather');
  check(nowEpoch - updatedEpoch === 3 * 3600, 'clima: updatedEpoch em hora local');
}

testLiveState()
  .catch((e) => { console.error(e); fail++; })
  .then(() => {
    if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
    console.log('OK: mock consistente');
  });
