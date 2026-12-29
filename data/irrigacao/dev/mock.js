// mock.js — API mockada para testes de UI offline
// Ativado automaticamente via ?mock=1 na URL (injetado pelo index.html).
// Pode também ser incluído manualmente com ?mock=1 na URL para testes offline.
'use strict';

// Auditoria e clima: o firmware grava a hora LOCAL do gateway (computeLocalSecs), não UTC. Fuso inicial: UTC-3.
const localTs = (agoS = 0) => Math.floor(Date.now() / 1000) - 3 * 3600 - agoS;

const MOCK_DATA = {
  overview: {
    hasRtc: true,
    stationCount: 4,
    // running, runningZoneId, runningRemain*, openCount e nowEpoch: calculados em overviewView().
    alertCount: 3,
    pairingPending: true,
    pairingNodeId: 0xc0ffee01,
    pairingSecondsLeft: 90,
    farmName: 'Fazenda Bela Vista',
    selfNode: 0x0a0a0a0a, // "Gateway (local)" — saída na própria placa do gateway
    self: { outputs: [{ tipo: 0, index: 0 }, { tipo: 0, index: 1 }, { tipo: 1, index: 0 }, { tipo: 1, index: 1 }], inputMask: 15, sensorMask: 3 },
  },
  stations: [
    {
      node: 0xa1b2c3d4,
      name: 'Horta Norte',
      sync: 'sincronizada',
      heard: true,
      secsSinceHeard: 45,
      vbatCentiV: 1250,
      vpanelCentiV: 1380,
      snrQuarterDb: 33,
      rssiDbm: -72,
      rebootCount: 2,
      flags: 0,
      lat: -2290680,
      lon: -4706160,
      hbMinutes: 15,
      vbatAvisoCentiV: 1220,
      vbatCriticaCentiV: 1180,
      outputs: [
        { tipo: 0, index: 0, label: 'Válvula 1' },
        { tipo: 0, index: 1, label: 'Válvula 2' },
      ],
      inputMask: 15,
      sensorMask: 3,
    },
    {
      node: 0xe5f6a7b8,
      name: 'Pomar',
      sync: 'pendente',
      heard: true,
      secsSinceHeard: 180,
      vbatCentiV: 1100,
      vpanelCentiV: 1210,
      snrQuarterDb: 10,
      rssiDbm: -94,
      rebootCount: 0,
      flags: 0,
      lat: -2212350,
      lon: -4765430,
      hbMinutes: 30,
      vbatAvisoCentiV: 1220,
      vbatCriticaCentiV: 1180,
      outputs: [
        { tipo: 0, index: 0, label: 'Válvula 1' },
        { tipo: 1, index: 0, label: 'GPO 1' },
      ],
      inputMask: 15,
      sensorMask: 3,
    },
    {
      node: 0x12345678,
      name: 'Pastagem',
      sync: 'sincronizada',
      heard: true,
      secsSinceHeard: 12,
      vbatCentiV: 1320,
      vpanelCentiV: 1400,
      snrQuarterDb: 20,
      rssiDbm: -85,
      rebootCount: 1,
      flags: 0,
      lat: 0,
      lon: 0,
      hbMinutes: 30,
      vbatAvisoCentiV: 1220,
      vbatCriticaCentiV: 1180,
      outputs: [{ tipo: 1, index: 0, label: 'GPO 1' }],
      inputMask: 15,
      sensorMask: 3,
    },
    {
      node: 0x0badcafe, // cadastrada, mas nunca ouvida desde o boot do gateway
      name: 'Represa',
      sync: 'pendente',
      heard: false,
      secsSinceHeard: 0,
      vbatCentiV: 0,
      vpanelCentiV: 0,
      snrQuarterDb: 0,
      rssiDbm: 0,
      rebootCount: 0,
      flags: 0,
      lat: 0,
      lon: 0,
      hbMinutes: 10,
      vbatAvisoCentiV: 1220,
      vbatCriticaCentiV: 1180,
      outputs: [{ tipo: 0, index: 0, label: 'Válvula 1' }],
      inputMask: 15,
      sensorMask: 3,
    },
  ],
  zones: [
    {
      id: 9,
      name: 'Motor terreno',
      node: 0x0a0a0a0a, // Gateway (local) — motor irriga todo o terreno, sem válvula
      tipo: 1,
      index: 0,
      maxMin: 120,
      padraoMin: 30,
    },
    {
      id: 1,
      name: 'Horta',
      node: 0xa1b2c3d4,
      tipo: 0,
      index: 0,
      maxMin: 45,
      padraoMin: 20,
    },
    {
      id: 2,
      name: 'Pomar',
      node: 0xa1b2c3d4,
      tipo: 0,
      index: 1,
      maxMin: 60,
      padraoMin: 30,
    },
    {
      id: 3,
      name: 'Pastagem',
      node: 0xe5f6a7b8,
      tipo: 0,
      index: 0,
      maxMin: 90,
      padraoMin: 45,
    },
    {
      id: 4,
      name: 'Portão Curral',
      node: 0xe5f6a7b8,
      tipo: 1,
      index: 0,
      maxMin: 1,
      padraoMin: 0,
    },
  ],
  programs: [
    {
      id: 1,
      enabled: true,
      daysMask: 127,
      startMinute: 360,
      steps: [
        { zoneId: 1, durationMin: 20 },
        { zoneId: 2, durationMin: 30 },
      ],
    },
    {
      id: 2,
      enabled: true,
      daysMask: 31,
      startMinute: 720,
      steps: [
        { zoneId: 3, durationMin: 45 },
      ],
    },
  ],
  sensors: [
    {
      node: 0x0a0a0a0a,
      nome: 'Gateway (local)',
      tamper: false,
      sensores: [
        { idx: 0, nome: 'Boia poço', tipo: 0, valor: 1 },
        { idx: 1, nome: 'Pressão', tipo: 1, valor: 210 },
      ],
    },
    {
      node: 0xa1b2c3d4,
      nome: 'Estação Horta',
      tamper: false,
      sensores: [
        { idx: 0, nome: 'Pressão linha', tipo: 1, valor: 750 },
        { idx: 1, nome: 'Nível', tipo: 0, valor: 1 },
      ],
    },
    {
      node: 0xe5f6a7b8,
      nome: 'Estação Pomar',
      tamper: false,
      sensores: [
        { idx: 0, nome: 'Pressão', tipo: 1, valor: 650 },
        { idx: 1, nome: 'Boia caixa', tipo: 0, valor: 0 },
      ],
    },
  ],
  interlocks: [
    {
      id: 1,
      tipo: 0,
      node: 0xa1b2c3d4,
      sensor: 0,
      condicao: 2,
      valor: 500,
      histerese: 50,
      acao: 0,
      zonas: [1, 2],
      todas: false,
      mensagem: 'Pressão baixa — bloqueio',
      maxAbertas: 0,
    },
  ],
  // Do mais novo para o mais antigo, como o gateway envia.
  audit: [
    { ts: localTs(300), origem: 2, acao: 1, alvo: 2, resultado: 0, node: 0xa1b2c3d4, seq: 0 }, // "fechar tudo": zona 2
    { ts: localTs(420), origem: 1, acao: 3, alvo: 0, resultado: 0, node: 0x0a0a0a0a, seq: 0 }, // saída local do gateway
    { ts: localTs(600), origem: 9, acao: 0, alvo: 1, resultado: 0, node: 0xa1b2c3d4, seq: 0 }, // grupo: zona 1
    { ts: localTs(900), origem: 11, acao: 16, alvo: 3, resultado: 0, node: 0xe5f6a7b8, seq: 0 },
    { ts: localTs(3600), origem: 9, acao: 14, alvo: 0, resultado: 1, node: 0, seq: 0 },
    { ts: 0, origem: 0, acao: 11, alvo: 0, resultado: 0, node: 0, seq: 0 },
  ],
  groups: [
    {
      id: 1,
      nome: 'Grupo Principal',
      bombaZoneId: 4,
      zonas: [1, 2, 3],
      minOpen: 1,
      maxOpen: 2,
      transicao: 0,
      overlapS: 10,
      startAfterOpenS: 5,
      stopBeforeCloseS: 8,
      minRunMin: 5,
      maxStartsHour: 6,
    },
  ],
  levels: [
    {
      id: 1,
      sensorNode: 0xa1b2c3d4,
      sensorIdx: 1,
      ligaQuandoAtivo: true,
      targetZoneId: 1,
      minOnS: 300,
      minOffS: 600,
      staleTimeoutS: 3600,
      mensagem: 'Cisterna baixa',
    },
    {
      id: 2,
      sensorNode: 0xe5f6a7b8,
      sensorIdx: 1,
      ligaQuandoAtivo: false,
      targetZoneId: 3,
      minOnS: 60,
      minOffS: 120,
      staleTimeoutS: 90,
      mensagem: 'Caixa cheia',
    },
  ],
  survey: [
    {
      no: 0xa1b2c3d4,
      role: 0,
      lat: -221234567,
      lon: -476543210,
      coord: true,
      snr: 120,
      rssi: -95,
      idadeS: 45,
    },
    {
      no: 0xe5f6a7b8,
      role: 0,
      lat: 0,
      lon: 0,
      coord: false,
      snr: 90,
      rssi: -110,
      idadeS: 120,
    },
  ],
  // Fonte de Acionamento — entradas físicas de qualquer nó acionam zonas.
  // Chave: "<node>:<i>" → { node, i, mode, invertido, targetZoneId, active, driving }
  acInputs: {
    '168430090:0': { node: 168430090, i: 0, mode: 1, invertido: true, active: true, targetZoneId: 1, driving: true },
    '168430090:1': { node: 168430090, i: 1, mode: 0, invertido: true, active: false, targetZoneId: 0, driving: false },
    '168430090:2': { node: 168430090, i: 2, mode: 3, invertido: true, active: false, targetZoneId: 0, driving: false },
    '168430090:3': { node: 168430090, i: 3, mode: 0, invertido: true, active: false, targetZoneId: 0, driving: false },
    '2712847316:0': { node: 2712847316, i: 0, mode: 2, invertido: true, active: false, targetZoneId: 2, driving: false },
  },

  // Alertas não-reconhecidos (§8.1–§8.3). type = AlertType (StationMonitor.h).
  alerts: [
    { type: 5, node: 0xe5f6a7b8, arg: 0, atMs: 1000, ageS: 2400 }, // Estação silenciosa
    { type: 1, node: 0xa1b2c3d4, arg: 0, atMs: 2000, ageS: 300 },  // Bateria em aviso
    // Grupo hidráulico: arg = código | zona << 8 | grupo << 16. Código 4: zona 2 não abriu, bomba desligada.
    { type: 11, node: 0, arg: 4 | (2 << 8) | (1 << 16), atMs: 3000, ageS: 60 },
  ],
  // Portal do nó (/api/node/*). provisioned é ajustado abaixo por ?wizard=1.
  portalNode: {
    role: 0, name: 'Horta Norte', boundGateway: 0xa1b2c3d4, configEpoch: 17,
    safeMode: false, provisioned: true, numValves: 2, numGpos: 1,
    gpoStates: 0, vbatCentiV: 1250, vpanelCentiV: 1350,
    flags: 0, apSecondsLeft: 540, latE7: -221234567, lonE7: -476543210,
    uptimeS: 1234567,
    nowEpoch: Math.floor(Date.now() / 1000),
    hasTime: true,
    gwHeardS: 120, gwSnrQuarterDb: 26, hasBle: false,
  },
  portalSensors: {
    sensors: [
      { id: 0, tipo: 1, unidade: 'bar', valor: 152 },
      { id: 1, tipo: 0, unidade: '', valor: 100 },
    ],
  },
  portalLog: {
    log: [
      { ts: localTs(120), origem: 4, acao: 0, alvo: 1, res: 0, no: 0xa1b2c3d4, seq: 7 },
      { ts: 0, origem: 3, acao: 2, alvo: 0, res: 0, no: 0xa1b2c3d4, seq: 8 },
    ],
  },
  portalRoster: [
    { id: 1, name: 'Horta', padraoMin: 20 },
    { id: 2, name: 'Pomar', padraoMin: 30 },
    { id: 3, name: 'Pastagem', padraoMin: 45 },
  ],
  // WiFi — mock networks para testes de UI
  wifiNetworks: [
    { ssid: 'Casa', rssi: -45, secure: 1 },
    { ssid: 'Vizinhos', rssi: -62, secure: 1 },
    { ssid: 'Wifi Publico', rssi: -75, secure: 0 },
    { ssid: 'Irrigacao-IOT', rssi: -55, secure: 1 },
  ],

  // Meteorologia (§ supressão por previsão de chuva). Espelha WeatherCache +
  // WeatherRuleTable. Valores de exemplo simples: chuva leve, NÃO dispara
  // supressão (limiar da regra fica acima das métricas → badge "Suprimindo" off).
  // Desligada de fábrica, como no firmware. ?wx=1 começa ligada, com internet e previsão recente.
  weather: {
    enabled: false,
    lat: 0,
    lon: 0,
    fetchedAt: 0, // hora local da última consulta; 0 = nunca
    isMock: false, // dados "reais" fictícios; troque p/ true p/ ver banner "estimativa offline"
    location: 'Fazenda Bela Vista',
    metrics: {
      chuvaPrevista12hCenti: 320, // 3.2 mm (Σ próximas 12h)
      probChuva: 45,              // 45 % (máx 13h)
      chuvaAcum24hCenti: 180,     // 1.8 mm
      umidadeSolo: 32,            // 32 %
      tempMinCenti: 1780,         // 17.8 °C
      tempMaxCenti: 2960,         // 29.6 °C
      ventoRajadaCenti: 2450,     // 24.5 km/h
      et0Centi: 470,              // 4.7 mm
      tempAtualCenti: 2540,       // 25.4 °C
      umidadeRel: 57,             // 57 %
    },
    rules: [
      {
        id: 1,
        nome: 'Chuva forte',
        enabled: 1,
        limiarMmCenti: 1000, // 10 mm — acima da chuva prevista (3.2) → não dispara
        limiarPct: 70,       // 70 % — acima da prob (45) → não dispara
        mensagem: 'Chuva prevista nas próximas 12 h',
        zonaIds: [1, 2],
        grupoIds: [1],
      },
    ],
  },
};

// ===== Modo Remoto — estado em memória =====
// 2 associações apontando para a MESMA saída (targetZoneId=1) para exercitar o dedup do card.
// ledSlot distintos: botoeira A → LED 1 (slot 0), botoeira B → LED 2 (slot 1).
let remoteAssociations = [
  {
    id: 1,
    enabled: true,
    targetZoneId: 1,
    triggers: [{ node: 0xa1b2c3d4, inputIdx: 0, ledSlot: 0 }], // Horta Norte · Entrada 1 · LED 1
  },
  {
    id: 2,
    enabled: true,
    targetZoneId: 1,
    triggers: [{ node: 0xe5f6a7b8, inputIdx: 2, ledSlot: 1 }], // Pomar · Entrada 3 · LED 2
  },
];
// Estado mutável (alterações de UI persiste até reload)
let STATE = JSON.parse(JSON.stringify(MOCK_DATA));
// ?wizard=1 → nó não-provisionado (wizard de 1º boot §6).
STATE.portalNode.provisioned = !/[?&]wizard(=1)?/.test(location.search);
// ?role=N → força papel do nó (ex.: ?role=3 para device SERVIÇO §11.8).
{ const m = location.search.match(/[?&]role=(\d)/); if (m) STATE.portalNode.role = +m[1]; }

// ===== Estado ao vivo das saídas (espelha o firmware: GET /zones, /overview e /node) =====
// Rádio: a zona só aparece aberta/fechada depois do ACK. Saída do próprio gateway é imediata.
const ACK_MS = 800;
const GROUP_DRAIN_MS = 3000; // grupo: bomba desliga primeiro, válvulas fecham depois
let zoneLive = {}; // zoneId -> { from, until } em ms
// Programa em execução: etapa de 20 min da zona 1 (grupo 1, com a bomba na zona 4), faltando 14 min.
let progRun = { zoneId: 1, endAt: Date.now() + 14 * 60000 };
zoneLive[1] = { from: 0, until: progRun.endAt };
zoneLive[4] = { from: 0, until: progRun.endAt };
const nodeValveUntil = [Date.now() + 90000, 0, 0, 0, 0, 0, 0, 0]; // portal do nó: válvula 1 aberta

const secsLeft = (until) => Math.max(0, Math.ceil((until - Date.now()) / 1000));

function zoneIsOpen(id) {
  const l = zoneLive[id];
  return !!l && l.from <= Date.now() && l.until > Date.now();
}
function zoneOpenNow(id, durationS) {
  const z = STATE.zones.find((x) => x.id === id);
  if (!z) return false;
  const ack = z.node === STATE.overview.selfNode ? 0 : ACK_MS;
  const from = zoneIsOpen(id) ? zoneLive[id].from : Date.now() + ack;
  const dur = z.maxMin > 0 ? Math.min(durationS, z.maxMin * 60) : durationS;
  zoneLive[id] = { from, until: Date.now() + dur * 1000 };
  return true;
}
function zoneCloseIn(id, extraMs) {
  const z = STATE.zones.find((x) => x.id === id);
  const l = zoneLive[id];
  if (!l) return;
  if (l.from > Date.now()) { delete zoneLive[id]; return; } // ainda sem ACK: nem chega a abrir
  l.until = Math.min(l.until, Date.now() + (z && z.node === STATE.overview.selfNode ? 0 : ACK_MS) + (extraMs || 0));
}
const groupOfZone = (id) => STATE.groups.find((g) => (g.zonas || []).includes(id));
// Abre/fecha pelo grupo hidráulico quando a zona pertence a um (a bomba acompanha).
function driveZone(id, open, durationS) {
  if (!STATE.zones.some((z) => z.id === id)) return false;
  const g = groupOfZone(id);
  if (open) {
    zoneOpenNow(id, durationS);
    // A bomba fica ligada com margem; o maxMin da zona-bomba não a limita.
    if (g && g.bombaZoneId) {
      const was = zoneIsOpen(g.bombaZoneId);
      zoneLive[g.bombaZoneId] = {
        from: was ? 0 : Date.now() + ACK_MS + (g.startAfterOpenS || 0) * 1000,
        until: Math.max(was ? zoneLive[g.bombaZoneId].until : 0, zoneLive[id].until),
      };
    }
    return true;
  }
  const others = g ? g.zonas.some((x) => x !== id && zoneIsOpen(x)) : true;
  if (g && g.bombaZoneId && !others) {
    zoneCloseIn(g.bombaZoneId);
    zoneCloseIn(id, GROUP_DRAIN_MS);
  } else zoneCloseIn(id);
  return true;
}
// "Fechar tudo": aborta o programa; grupos param a bomba antes das válvulas.
function closeAllZones() {
  progRun = null;
  let sent = 0;
  STATE.zones.forEach((z) => {
    if (!zoneLive[z.id] || zoneLive[z.id].until <= Date.now()) return;
    sent++;
    zoneCloseIn(z.id, groupOfZone(z.id) ? GROUP_DRAIN_MS : 0);
  });
  return sent;
}
function zonesView() {
  return STATE.zones.map((z) => {
    const aberta = zoneIsOpen(z.id);
    return { ...z, aberta, restanteS: aberta ? secsLeft(zoneLive[z.id].until) : 0 };
  });
}
function overviewView() {
  if (progRun && progRun.endAt <= Date.now()) progRun = null;
  const runningRemainS = progRun ? secsLeft(progRun.endAt) : 0;
  return {
    ...STATE.overview,
    running: progRun ? 1 : 0, // só programa; abertura manual aparece em openCount
    runningZoneId: progRun ? progRun.zoneId : 0,
    runningRemainMin: Math.ceil(runningRemainS / 60),
    runningRemainS,
    openCount: zonesView().filter((z) => z.aberta).length,
    nowEpoch: mockTimeStatus().nowEpoch,
  };
}
function groupsStatusView() {
  return STATE.groups.map((g) => {
    const abertas = (g.zonas || []).filter(zoneIsOpen);
    const bomba = zoneIsOpen(g.bombaZoneId);
    return {
      id: g.id, nome: g.nome, estado: bomba ? 'rodando' : abertas.length ? 'fechando' : 'ocioso',
      bomba, zonaCorrente: abertas[0] || 0, abertas: abertas.length,
    };
  });
}
function nodeView() {
  const n = STATE.portalNode;
  const valveRemainS = nodeValveUntil.slice(0, n.numValves).map(secsLeft);
  return {
    ...n,
    valveStates: valveRemainS.reduce((bm, s, i) => bm | (s > 0 ? 1 << i : 0), 0),
    valveRemainS,
    nowEpoch: Math.floor(Date.now() / 1000),
  };
}

// WiFi state — gerenciado pelos endpoints mock
let wifiState = {
  enabled: false,
  connectedSsid: null,
  scanInProgress: false,
  connectState: 'idle', // idle | connecting | success | failed
  connectSsid: null,
};

if (/[?&]wx=1/.test(location.search)) {
  Object.assign(STATE.weather, { enabled: true, lat: -22.9068, lon: -47.0616, fetchedAt: localTs() });
  Object.assign(wifiState, { enabled: true, connectedSsid: 'Casa' });
}

// Estado do relógio do gateway — endpoints /time, /timezone, /time/sync (página Horário).
// posix → rótulo (espelha tzLabelFor do backend: nome IANA, 'Personalizado' se desconhecido).
const TZ_LABELS = {
  '<-03>3': 'America/Sao_Paulo',
  '<-04>4': 'America/Manaus',
  '<-05>5': 'America/Rio_Branco',
  '<-02>2': 'America/Noronha',
  'GMT0': 'UTC',
};
let timeState = {
  tz: '<-03>3',
  source: 'ntp', // ntp | manual
  ntpServer: 'pool.ntp.org',
  lastSyncS: 0, // segundos desde o último NTP (0 = agora); só usado quando source==ntp
  manualEpoch: null,
  manualSetAtMs: null,
};

// Espelha MqttConfig::applyJson() e gwBuildMqttStatus(): a senha nunca volta.
const mqttState = { ativo: false, servidor: '', porta: 8883, usuario: '', senha: '', since: Date.now() };
function mqttView() {
  const { ativo, servidor, porta, usuario, senha, since } = mqttState;
  const haS = Math.floor((Date.now() - since) / 1000);
  const estado = !ativo ? 'desligado' : haS < 2 ? 'conectando' : 'conectado';
  return { ativo, servidor, porta, usuario, temSenha: !!senha, estado, haS: estado === 'conectado' ? haS - 2 : haS };
}

// Espelha buildTimeStatus() do backend (IrrigationWebApi.cpp).
function mockTimeStatus() {
  const nowEpoch =
    timeState.source === 'manual' && timeState.manualEpoch
      ? timeState.manualEpoch + Math.floor((Date.now() - timeState.manualSetAtMs) / 1000)
      : Math.floor(Date.now() / 1000);
  return {
    nowEpoch,
    hasRtc: true,
    source: timeState.source,
    quality: timeState.source === 'ntp' ? 4 : 2,
    ntpServer: timeState.ntpServer,
    lastSyncS: timeState.source === 'ntp' ? timeState.lastSyncS : -1,
    tz: timeState.tz,
    tzLabel: TZ_LABELS[timeState.tz] || 'Personalizado',
    staUp: !!wifiState.connectedSsid,
  };
}

// Espelha buildWeatherStatus() do backend (IrrigationWebApi.cpp) +
// WeatherEngine::ruleTriggered. Recalcula triggered/anySuppressed a partir das
// métricas e regras em STATE.weather; carimba updatedEpoch com "agora", em hora local do gateway.
const mockNum = (v) => Number(v) || 0;
function mockWeatherStatus() {
  const w = STATE.weather;
  const m = w.metrics || {};
  const fresh = w.fetchedAt > 0 && localTs() - w.fetchedAt < 24 * 3600;
  // regra dispara ⟺ enabled && chuva12h > limiarMm && prob > limiarPct (ambos ">").
  const rules = (Array.isArray(w.rules) ? w.rules : []).map((r) => {
    const trig = !!r.enabled && fresh &&
      mockNum(m.chuvaPrevista12hCenti) > mockNum(r.limiarMmCenti) &&
      mockNum(m.probChuva) > mockNum(r.limiarPct);
    return {
      id: r.id,
      nome: r.nome,
      enabled: !!r.enabled,
      limiarMmCenti: mockNum(r.limiarMmCenti),
      limiarPct: mockNum(r.limiarPct),
      mensagem: r.mensagem || '',
      zonaIds: Array.isArray(r.zonaIds) ? r.zonaIds : [],
      grupoIds: Array.isArray(r.grupoIds) ? r.grupoIds : [],
      triggered: trig,
      fresh,
      chuvaAtualCenti: mockNum(m.chuvaPrevista12hCenti),
      probAtual: mockNum(m.probChuva),
    };
  });
  return {
    enabled: !!w.enabled,
    lat: w.lat,
    lon: w.lon,
    updatedEpoch: w.fetchedAt,
    isMock: !!w.isMock,
    staUp: !!wifiState.connectedSsid,
    location: w.location || '',
    metrics: w.fetchedAt ? m : Object.fromEntries(Object.keys(m).map((k) => [k, 0])),
    rules,
    anySuppressed: rules.some((r) => r.triggered),
  };
}

// Auto-ativação: instala o patch de fetch apenas quando ?mock (ou ?mock=1) está na URL.
// Inclui suporte ao caminho manual (descomentando o <script> no HTML + ?mock=1 na URL).
if (new URLSearchParams(location.search).has('mock')) {

// Substitui fetch global
const origFetch = window.fetch;
window.fetch = async function (url, opts) {
  const method = (opts && opts.method) || 'GET';
  const path = url.replace(/.*\/api\/gateway/, '');

  // Latência artificial
  await new Promise(r => setTimeout(r, Math.random() * 300 + 100));

  // Portal do nó (/api/node/*) — para preview do portal, inclua este mock em portal/index.html.
  const clean = url.split('?')[0];
  if (clean.includes('/api/node')) {
    const ppath = clean.replace(/.*\/api\/node/, '');
    if (method === 'POST') {
      if (ppath === '/node/pulse' || ppath === '/node/close') {
        const b = opts.body ? JSON.parse(opts.body) : {};
        const errors = [];
        if (!(Number.isInteger(b.valveId) && b.valveId >= 0 && b.valveId <= 7)) errors.push('valveId fora de 0..7');
        const pulse = ppath === '/node/pulse';
        if (pulse && !(b.durationS >= 1 && b.durationS <= 7200)) errors.push('durationS fora de 1..7200');
        if (!errors.length && b.valveId >= STATE.portalNode.numValves)
          errors.push(pulse ? 'pulso rejeitado' : 'válvula inexistente');
        if (errors.length) return mockResponse({ errors }, 400);
        nodeValveUntil[b.valveId] = pulse ? Date.now() + b.durationS * 1000 : 0;
        return mockResponse({ ok: true });
      }
      if (ppath === '/net/command') {
        const b = opts.body ? JSON.parse(opts.body) : {};
        if (!driveZone(Number(b.zoneId), b.kind === 'open', Number(b.durationS)))
          return mockResponse({ errors: ['comando rejeitado (sem gateway ou zona inexistente)'] }, 400);
        return mockResponse({ ok: true });
      }
      if (ppath === '/service/node/config/read') return svcConfigRead(opts.body ? JSON.parse(opts.body) : {});
      if (ppath === '/service/node/config/write') return svcConfigWrite(opts.body ? JSON.parse(opts.body) : {});
      if (ppath === '/provision') { STATE.portalNode.provisioned = true; return mockResponse({ ok: true, reboot: true }); }
      // WiFi toggle
      if (ppath === '/wifi/toggle') {
        const body = opts.body ? JSON.parse(opts.body) : {};
        wifiState.enabled = body.enabled;
        if (body.enabled) wifiState.scanInProgress = true;
        return mockResponse({ ok: true });
      }
      // Sistema do nó
      if (ppath === '/node/restore') return mockResponse({ ok: true, epoch: 15 });
      if (ppath === '/node/reboot') return mockResponse({ ok: true, reboot: true });
      if (ppath === '/node/reset') { STATE.portalNode.provisioned = false; return mockResponse({ ok: true, reboot: true }); }
      if (ppath === '/ble') { const b = opts.body ? JSON.parse(opts.body) : {}; return mockResponse({ ok: true, minutes: b.minutes }); }
      // Demais POSTs (/wifi/scan, /wifi/connect, /wifi/forget) caem nos handlers
      // dedicados abaixo, que tratam método — não retornar aqui.
    }
    if (ppath === '/ota/status') {
      const cycleActive = nodeView().valveStates !== 0 || STATE.portalNode.gpoStates !== 0;
      return mockResponse({ fwVersion: '2.8.3.901c538', loaderPresent: true, loaderBle: true, cycleActive, canArm: !cycleActive });
    }
    if (ppath.startsWith('/node/backup')) return mockResponse({
      version: 7, role: STATE.portalNode.role, configEpoch: STATE.portalNode.configEpoch, boundGateway: STATE.portalNode.boundGateway,
      numValves: 2, hbMinutes: 10, vbatMinAbrirCentiV: 1150, maxOpenConfigS: 7200, cmdRatePerMin: 12, pulseMs: 80,
      pinsHbridgeA: [25, 26], pinsHbridgeB: [27, 14], pinsDigitalIn: [32, 33], pinsGpo: [12],
      digitalInActiveLow: 0, pinBtn: 0, pinLed: 2, pinTamper: 34, hwFlags: 1, latE7: -229071000, lonE7: -470632000,
      sensores: [], localInterlocks: [],
    });
    if (ppath.startsWith('/node')) return mockResponse(nodeView());
    if (ppath.startsWith('/sensors')) return mockResponse(STATE.portalSensors);
    if (ppath.startsWith('/log')) return mockResponse(STATE.portalLog);
    if (ppath.startsWith('/coords')) return mockResponse({ latE7: STATE.portalNode.latE7, lonE7: STATE.portalNode.lonE7 });
    if (ppath.startsWith('/net/roster')) return mockResponse(STATE.portalRoster);
    if (ppath.startsWith('/link')) return mockResponse({
      snrQuarterDb: 33, rssiDbm: -72,
      history: [40, 55, 50, 65, 70, 60, 75, 80, 72, 78, 85, 82],
      neighbors: [
        { node: 0xa1b2c3d4, snrQuarterDb: 33, hops: 1, name: 'GW' },
        { node: 0x12345678, snrQuarterDb: 20, hops: 2, name: 'EST-2' },
      ],
    });
    if (ppath.startsWith('/service/clients')) return mockResponse({
      clients: [
        { id: 'fazenda-bela-vista', nome: 'Fazenda Bela Vista', canal: 'farm', gateway: 0xa1b2c3d4, estacoes: 4, active: true },
        { id: 'sitio-sao-joao',    nome: 'Sítio São João',    canal: 'sitio', gateway: 0x12345678, estacoes: 2, active: false },
      ],
    });
    if (ppath.startsWith('/service/log')) return mockResponse({
      log: [
        // Mais antigo primeiro; sem ts, porque o device de serviço não tem relógio.
        { up: 3, ev: 'boot' },
        { up: 120, ev: 'client_select' },
        { up: 3720, ev: 'get_config', node: 0xa1b2c3d4 },
      ],
    });
    if (ppath.startsWith('/service/scan')) return mockResponse({
      nodes: [
        { node: 0xa1b2c3d4, role: 1, epoch: 17, vbat: 1250, fw: 0x20301, snr: 12 },
        { node: 0xe5f6a7b8, role: 0, epoch: 17, vbat: 1180, fw: 0x20301, snr: 8  },
      ],
    });
    // WiFi endpoints
    if (ppath.startsWith('/wifi/toggle')) return mockResponse({ ok: true });
    if (ppath.startsWith('/wifi/scan') && method === 'POST') {
      wifiState.scanInProgress = true;
      setTimeout(() => { wifiState.scanInProgress = false; }, 1500);
      return mockResponse({ ok: true });
    }
    if (ppath.startsWith('/wifi/scan') && method === 'GET') {
      return mockResponse({ scanning: wifiState.scanInProgress, networks: wifiState.scanInProgress ? [] : MOCK_DATA.wifiNetworks });
    }
    if (ppath.startsWith('/wifi/connect') && method === 'POST') {
      wifiState.connectState = 'connecting';
      wifiState.connectSsid = (opts.body ? JSON.parse(opts.body) : {}).ssid;
      setTimeout(() => { wifiState.connectState = 'success'; wifiState.connectedSsid = wifiState.connectSsid; }, 1500);
      return mockResponse({ ok: true });
    }
    if (ppath.startsWith('/wifi/connect') && method === 'GET') {
      return mockResponse({ state: wifiState.connectState, ssid: wifiState.connectSsid, error: null });
    }
    if (ppath.startsWith('/wifi/forget')) {
      wifiState.connectedSsid = null;
      wifiState.connectSsid = null;
      return mockResponse({ ok: true });
    }
    if (ppath.startsWith('/wifi') && method === 'GET') {
      return mockResponse({ enabled: wifiState.enabled, connectedSsid: wifiState.connectedSsid });
    }
    return mockResponse({ ok: true });
  }

  // Intercepta POST + DELETE
  if (method === 'POST') {
    const body = opts.body ? JSON.parse(opts.body) : {};
    return handlePost(path, body);
  }

  // GET
  if (path.startsWith('/time')) return mockResponse(mockTimeStatus());
  if (path === '/mqtt') return mockResponse(mqttView());
  if (path.startsWith('/zones')) return mockResponse(zonesView());
  if (path.startsWith('/stations')) return mockResponse(STATE.stations);
  if (path.startsWith('/overview')) return mockResponse(overviewView());
  if (path.startsWith('/alerts')) return mockResponse(STATE.alerts);
  if (path.startsWith('/programs')) return mockResponse(STATE.programs);
  if (path.startsWith('/sensors')) return mockResponse(STATE.sensors);
  if (path.startsWith('/interlocks')) return mockResponse(STATE.interlocks);
  if (path.startsWith('/audit')) return mockResponse(STATE.audit);
  if (path.startsWith('/groups/status')) return mockResponse(groupsStatusView());
  if (path.startsWith('/groups')) return mockResponse(STATE.groups);
  if (path.startsWith('/export'))
    return mockResponse({
      fmt: 'irrig-vault',
      version: 1,
      clients: [
        {
          id: 'gw-a1b2c3d4',
          nome: 'Fazenda Bela Vista',
          canalNome: 'farm',
          psk_base64: 'QWJjREVGR0hJSktMTW4v',
          preset: 0,
          gateway: STATE.stations[0] ? STATE.stations[0].node : 0,
          estacoes: STATE.stations.map((s) => ({
            no: '!' + (s.node >>> 0).toString(16).padStart(8, '0'),
            nome: s.name,
            lat: s.lat,
            lon: s.lon,
            hbMinutes: s.hbMinutes,
            vbatAvisoCentiV: s.vbatAvisoCentiV,
            vbatCriticaCentiV: s.vbatCriticaCentiV,
          })),
          config: {
            zonas: STATE.zones,
            programas: STATE.programs,
            intertravamentos: STATE.interlocks,
            grupos: STATE.groups,
            niveis: STATE.levels,
            remoteButtons: [],
            nomesSensores: [],
            regrasClima: STATE.weather.rules,
            clima: [{ enabled: true, lat: -23.5, lon: -47.6 }],
            entradas: [],
          },
        },
      ],
    });
  if (path.startsWith('/survey')) return mockResponse(STATE.survey);
  if (path.startsWith('/weather')) return mockResponse(mockWeatherStatus());
  if (path.startsWith('/levels')) return mockResponse(STATE.levels);
  if (path.startsWith('/usage')) {
    return mockResponse(STATE.zones.map((z) => {
      const zeroed = (STATE.usageZero || {})[z.id];
      return { id: z.id, totalS: z.id * 181500, partidas: z.id * 412, parcialS: zeroed ? 0 : z.id * 36900, parcialPartidas: zeroed ? 0 : z.id * 38, desde: zeroed || 0, dias: [2700, 5400, 0, 5400, 5400, 0, 1800] };
    }));
  }
  if (path.startsWith('/remote')) {
    // GET /remote — dedup por saída: um entry por targetZoneId (status) + lista de associações.
    const zoneMap = {};
    remoteAssociations.forEach((a) => {
      const zid = a.targetZoneId;
      if (!zoneMap[zid]) {
        const zone = STATE.zones.find((z) => z.id === zid);
        const name = zone ? (zone.name || zone.nome || ('Zona ' + zid)) : ('Zona ' + zid);
        zoneMap[zid] = { targetZoneId: zid, name, on: zoneIsOpen(zid), triggers: [] };
      }
      (a.triggers || []).forEach((t) => {
        if (!zoneMap[zid].triggers.some((x) => x.node === t.node && x.inputIdx === t.inputIdx)) {
          zoneMap[zid].triggers.push(t);
        }
      });
    });
    return mockResponse({
      status: Object.values(zoneMap),
      associations: remoteAssociations,
    });
  }
  if (path.startsWith('/acionamento')) {
    // GET /acionamento — fonte de acionamento: nós com entradas físicas configuradas.
    // Constrói a resposta a partir de STATE.acInputs (mutável via POST /acionamento/entrada).
    const selfNode = STATE.overview.selfNode;
    const stationMap = {};
    (STATE.stations || []).forEach((s) => { stationMap[s.node] = s.name || null; });
    const zoneMap = {};
    (STATE.zones || []).forEach((z) => { zoneMap[z.id] = z.name || ('Zona ' + z.id); });
    // Agrupa entradas por nó
    const byNode = {};
    Object.values(STATE.acInputs || {}).forEach((inp) => {
      const nk = inp.node;
      if (!byNode[nk]) byNode[nk] = [];
      byNode[nk].push(inp);
    });
    const nodes = Object.entries(byNode).map(([nodeStr, inputs]) => {
      const nid = Number(nodeStr);
      const isSelf = nid === selfNode;
      const name = isSelf ? 'Gateway' : (stationMap[nid] || ('Nó ' + nid.toString(16)));
      return {
        node: nid,
        name,
        isSelf,
        inputs: inputs.sort((a, b) => a.i - b.i).map((inp) => ({
          i: inp.i,
          mode: STATE.levels.some((l) => l.sensorNode === inp.node && l.sensorIdx === 4 + inp.i) ? 6 : inp.mode, // 6 = boia de uma regra de nível
          invertido: !!inp.invertido,
          live: isSelf,
          active: !!inp.active,
          targetZoneId: inp.targetZoneId || 0,
          zoneName: inp.targetZoneId ? (zoneMap[inp.targetZoneId] || '') : '',
          driving: !!inp.driving,
        })),
      };
    });
    return mockResponse({ nodes });
  }

  // Fallback API real
  return origFetch(url, opts);
};

function mockResponse(data, status = 200) {
  return new Response(JSON.stringify(data), {
    status,
    headers: { 'Content-Type': 'application/json' },
  });
}

// Leitura de config por rádio (device SERVIÇO): 202 {pending} até o nó responder. Corpo = buildStationConfig().
function svcStationConfig() {
  const pad = (a, n) => a.concat(Array(n - a.length).fill(-1));
  return {
    version: 9, role: 0, configEpoch: 17, boundGateway: 0xa1b2c3d4, numValves: 2, hbMinutes: 10,
    vbatMinAbrirCentiV: 1150, maxOpenConfigS: 7200, cmdRatePerMin: 12, pulseMs: 80,
    pinsHbridgeA: pad([25, 26], 8), pinsHbridgeB: pad([27, 14], 8), pinsDigitalIn: pad([32, 33], 4),
    digitalInActiveLow: 0, digitalInMode: [1, 0, 0, 0], pinBtn: 0, pinLed: 2, pinsGpo: pad([12], 2), pinTamper: 34,
    hwFlags: 1, latE7: -229071000, lonE7: -470632000,
    sensores: [0, 1, 2, 3].map((i) => ({
      pino: i === 0 ? 35 : -1, tipo: i === 0 ? 1 : 0, flags: 0, amostragemS: 10, debounceMs: 50,
      adcMin: 0, adcMax: 4095, engMin: 0, engMax: 1000, unidade: i === 0 ? 1 : 0,
    })),
    localInterlocks: [0, 1, 2, 3].map(() => ({
      sensorIdx: 255, condicao: 0, acao: 0, saidasValvMask: 0, valorCenti: 0, histereseCenti: 0, saidasGpoMask: 0,
    })),
  };
}
const svcConfigs = {}; // nó -> config guardada
let svcRead = { node: 0, readyAt: 0 };
const parseNodeHex = (s) => parseInt(String(s || '').replace(/^(!|0x)/, ''), 16) || 0;
function svcConfigRead(b) {
  if (!b.node) return mockResponse({ errors: ['node ausente'] }, 400);
  const node = parseNodeHex(b.node);
  if (!node) return mockResponse({ errors: ['node invalido'] }, 400);
  if (svcRead.node !== node || Date.now() - svcRead.readyAt > 20000) svcRead = { node, readyAt: Date.now() + 4000 };
  if (Date.now() < svcRead.readyAt) return mockResponse({ pending: true }, 202);
  if (!svcConfigs[node]) svcConfigs[node] = svcStationConfig();
  return mockResponse(svcConfigs[node]);
}
function svcConfigWrite(b) {
  const node = parseNodeHex(b.node);
  if (!node || svcRead.node !== node || Date.now() < svcRead.readyAt || !svcConfigs[node])
    return mockResponse({ errors: ['leia a config do no primeiro'] }, 409);
  if (b.route && b.route !== 'direct')
    return mockResponse({ errors: ['escrita rejeitada (rota via-gateway nao suportada; use direta)'] }, 400);
  const old = svcConfigs[node];
  svcConfigs[node] = { ...old, ...b.config, version: old.version, role: old.role, boundGateway: old.boundGateway, configEpoch: old.configEpoch + 1 };
  svcRead = { node: 0, readyAt: 0 };
  return mockResponse({ ok: true });
}

// Recusas do firmware enquanto um grupo irriga (HydraulicGroupEngine::busy).
const groupBusy = (g) => !!g && [g.bombaZoneId, ...(g.zonas || [])].some((id) => zoneLive[id] && zoneLive[id].until > Date.now());
const busyReply = () => mockResponse({ errors: ['grupo em irrigação: feche as zonas e aguarde a bomba parar'] }, 400);
const zoneBusy = (id) => STATE.groups.some((g) => (g.bombaZoneId === id || (g.zonas || []).includes(id)) && groupBusy(g));
// Onde a zona ainda é usada; '' = pode excluir.
function zoneInUse(id) {
  const g = STATE.groups.find((x) => x.bombaZoneId === id || (x.zonas || []).includes(id));
  if (g) return 'no grupo ' + g.nome;
  if (STATE.levels.some((l) => l.targetZoneId === id)) return 'no controle de nível';
  const p = STATE.programs.find((x) => x.steps.some((s) => s.zoneId === id));
  if (p) return 'no programa ' + p.id;
  return Object.values(STATE.acInputs).some((i) => i.targetZoneId === id) ? 'numa entrada de acionamento' : '';
}

const intIn = (v, min, max) => Number.isInteger(v) && v >= min && v <= max;
function mqttApply(b) {
  const err = (m) => mockResponse({ errors: [m] }, 400);
  if (typeof b.ativo !== 'boolean') return err('campo ativo ausente');
  if (typeof b.servidor !== 'string') return err('servidor inválido');
  if (typeof b.usuario !== 'string') return err('usuário inválido');
  if (!intIn(b.porta, 1, 65535)) return err('porta inválida');
  const ip = /^[\d.]+$/.test(b.servidor);
  const okHost = ip ? /^\d{1,3}(\.\d{1,3}){3}$/.test(b.servidor) && b.servidor.split('.').every((n) => n <= 255) : /^[A-Za-z0-9][A-Za-z0-9.-]*$/.test(b.servidor);
  if ((b.ativo || b.servidor) && !okHost) return err('servidor inválido: só o nome, sem https:// nem barras');
  if ((b.ativo || b.usuario) && !/^[a-z0-9_]{3,32}$/.test(b.usuario)) return err('usuário inválido: 3 a 32 letras minúsculas, números ou _');
  const same = ['servidor', 'porta', 'usuario'].every((k) => b[k] === mqttState[k]);
  const senha = b.senha || (same ? mqttState.senha : '');
  if (b.ativo && !senha) return err('digite a senha');
  Object.assign(mqttState, { ativo: b.ativo, servidor: b.servidor, porta: b.porta, usuario: b.usuario, senha, since: Date.now() });
  return mockResponse(mqttView());
}

function handlePost(path, body) {
  if (path === '/mqtt') return mqttApply(body);
  // Horário (relógio do gateway) — espelha hTimeSet/hTimezone/hTimeSync do backend.
  if (path === '/time/sync') {
    if (!wifiState.connectedSsid) return mockResponse({ ok: false, reason: 'sem WiFi' }, 409);
    timeState.source = 'ntp';
    timeState.lastSyncS = 0;
    return mockResponse({ ok: true });
  }
  if (path === '/time') {
    if (!body.epoch || body.epoch < 1600000000) return mockResponse({ ok: false, reason: 'epoch inválido' }, 400);
    timeState.source = 'manual';
    timeState.manualEpoch = body.epoch;
    timeState.manualSetAtMs = Date.now();
    return mockResponse(mockTimeStatus()); // backend devolve o status completo no sucesso
  }
  if (path === '/timezone') {
    if (!TZ_LABELS[body.tz]) return mockResponse({ ok: false, reason: 'fuso desconhecido' }, 400);
    timeState.tz = body.tz;
    return mockResponse({ ok: true });
  }
  // Zonas
  if (path === '/zones') { // mesmas regras de parseZoneUpsert(); quem escolhe o id é a UI
    const errors = [];
    if (!intIn(body.id, 1, 255)) errors.push('id invalido (1..255)');
    if (!body.name || !String(body.name).trim()) errors.push('nome vazio/ausente');
    if (!intIn(body.node, 1, 0xffffffff)) errors.push('node ausente/zero');
    if (!intIn(body.tipo, 0, 1)) errors.push('tipo deve ser 0 ou 1');
    if (!intIn(body.index, 0, 7)) errors.push('index fora de 0..7');
    if (!intIn(body.maxMin, 1, 120)) errors.push('maxMin fora de 1..120');
    if (!intIn(body.padraoMin, 1, body.maxMin)) errors.push('padraoMin fora de 1..maxMin');
    if (errors.length) return mockResponse({ errors }, 400);
    const old = STATE.zones.find((z) => z.id === body.id); // nome e limites mudam a qualquer hora; a saída, não
    if (old && ['node', 'tipo', 'index'].some((k) => old[k] !== body[k]) && zoneBusy(body.id)) return busyReply();
    delete body.aberta; // campos ao vivo não são configuração
    delete body.restanteS;
    const idx = STATE.zones.findIndex(z => z.id === body.id);
    if (idx >= 0) STATE.zones[idx] = body;
    else STATE.zones.push(body);
    return mockResponse({ ok: true });
  }
  if (path === '/zones/delete') {
    if (zoneBusy(body.id)) return busyReply();
    const where = zoneInUse(body.id);
    if (where) return mockResponse({ errors: ['zona em uso ' + where + ': retire-a de lá antes de excluir'] }, 400);
    STATE.zones = STATE.zones.filter(z => z.id !== body.id);
    delete zoneLive[body.id];
    return mockResponse({ ok: true });
  }

  // Programas
  if (path === '/programs') {
    const errors = []; // mesmas regras de parseProgramUpsert()
    if (!intIn(body.id, 1, 255)) errors.push('id invalido (1..255)');
    if (!intIn(body.daysMask, 0, 127)) errors.push('daysMask fora de 0..127');
    if (!intIn(body.startMinute, 0, 1439)) errors.push('startMinute fora de 0..1439');
    if (!Array.isArray(body.steps)) errors.push('steps ausente');
    const steps = Array.isArray(body.steps) ? body.steps : [];
    if (steps.length > 8) errors.push('mais de 8 etapas');
    if (!steps.every((s) => intIn(s.zoneId, 1, 255))) errors.push('zoneId de etapa invalido');
    if (!steps.every((s) => intIn(s.durationMin, 1, 120))) errors.push('durationMin de etapa fora de 1..120');
    if (steps.length === 0) errors.push('programa sem etapas');
    if (errors.length) return mockResponse({ errors }, 400);
    const idx = STATE.programs.findIndex(p => p.id === body.id);
    if (idx >= 0) STATE.programs[idx] = body;
    else STATE.programs.push(body);
    return mockResponse({ ok: true });
  }
  if (path === '/programs/delete') {
    STATE.programs = STATE.programs.filter(p => p.id !== body.id);
    return mockResponse({ ok: true });
  }
  if (path === '/programs/toggle') {
    const p = STATE.programs.find(x => x.id === body.id);
    if (p) p.enabled = body.enabled;
    return mockResponse({ ok: true });
  }

  // Comando (abrir/fechar zona)
  if (path === '/command') {
    console.log('[MOCK] Comando:', body);
    if (body.kind === 'approve_pairing') {
      // §6: aprova → abre janela; simula o nó pareando (vira estação nova "pendente").
      const node = STATE.overview.pairingNodeId;
      setTimeout(() => { // a estação só pergunta de novo a cada 10 s
        STATE.overview.pairingPending = false;
        STATE.overview.pairingSecondsLeft = 0;
        if (node && !STATE.stations.some((s) => s.node === node)) {
          STATE.stations.push({
            node,
            name: 'Nova estação',
            sync: 'pendente',
            heard: false,
            secsSinceHeard: 0,
            vbatCentiV: 0,
            vpanelCentiV: 0,
            snrQuarterDb: 0,
            rssiDbm: 0,
            rebootCount: 0,
            flags: 0,
            lat: 0,
            lon: 0,
            hbMinutes: 10,
            vbatAvisoCentiV: 1220,
            vbatCriticaCentiV: 1180,
            outputs: [],
          });
          STATE.overview.stationCount = STATE.stations.length;
        }
      }, 6000);
      return mockResponse({ ok: true });
    }
    if (body.kind === 'ack') {
      if (body.atMs) {
        // ack por-alerta: remove só o alerta cuja identidade (node+type+arg+atMs) casa.
        STATE.alerts = STATE.alerts.filter(
          (a) => !(a.node === body.node && a.type === body.type && a.arg === body.arg && a.atMs === body.atMs)
        );
      } else {
        STATE.alerts = []; // sem identidade ⇒ reconhecer todos (legado)
      }
      STATE.overview.alertCount = STATE.alerts.length;
      return mockResponse({ ok: true });
    }
    if (body.kind === 'close_all') return mockResponse({ ok: true, sent: closeAllZones() });
    if (body.kind !== 'open' && body.kind !== 'close' && body.kind !== 'pulse')
      return mockResponse({ errors: ['kind desconhecido'] }, 400);
    if (body.kind === 'open' && !(body.durationS >= 1 && body.durationS <= 7200))
      return mockResponse({ errors: ['durationS fora de 1..7200'] }, 400);
    if (!driveZone(Number(body.zoneId), body.kind !== 'close', body.kind === 'pulse' ? 10 : Number(body.durationS)))
      return mockResponse({ errors: ['comando rejeitado'] }, 400);
    return mockResponse({ ok: true });
  }

  // Sensores
  if (path === '/sensors/name') {
    const st = STATE.sensors.find(s => s.node === body.node);
    if (st) {
      const sen = st.sensores.find(s => s.idx === body.sensor);
      if (sen) sen.nome = body.nome;
    }
    return mockResponse({ ok: true });
  }

  // Estações (Fase 9)
  if (path === '/stations/config') {
    const st = STATE.stations.find((s) => s.node === body.node);
    if (!st) return mockResponse({ errors: ['estação inexistente'] }, 400);
    if (body.name !== undefined && body.hbMinutes === undefined) { // só o nome
      st.name = String(body.name);
      return mockResponse({ ok: true });
    }
    const aviso = Number(body.vbatAvisoCentiV);
    const critica = Number(body.vbatCriticaCentiV);
    const hb = Number(body.hbMinutes);
    if (!(hb >= 1 && hb <= 1440)) return mockResponse({ errors: ['Heartbeat deve ser 1..1440 min.'] }, 400);
    if (!(aviso > critica)) return mockResponse({ errors: ['Limiar de aviso deve ser maior que o crítico.'] }, 400);
    if (body.name !== undefined) st.name = String(body.name); // opcional
    st.hbMinutes = hb;
    st.vbatAvisoCentiV = aviso;
    st.vbatCriticaCentiV = critica;
    st.lat = Math.round(Number(body.latE7) / 100); // ×1e7 → ×1e5 (escala do /stations)
    st.lon = Math.round(Number(body.lonE7) / 100);
    st.sync = 'pendente'; // re-push muda o epoch → estação aguarda ACK do nó
    return mockResponse({ ok: true });
  }
  if (path === '/stations/delete') {
    const deps = STATE.zones.filter((z) => z.node === body.node);
    if (deps.length) {
      return mockResponse({ errors: ['zonas vinculadas: ' + deps.map((z) => z.name).join(', ')] }, 400);
    }
    STATE.stations = STATE.stations.filter((s) => s.node !== body.node);
    return mockResponse({ ok: true });
  }
  if (path === '/stations/pulse') {
    console.log('[MOCK] Pulso de teste:', body);
    STATE.zones
      .filter((z) => z.node === body.node && z.tipo === body.tipo && z.index === body.index)
      .forEach((z) => zoneOpenNow(z.id, Number(body.durationS) || 10));
    return mockResponse({ ok: true });
  }

  // Intertravamentos
  if (path === '/interlocks') {
    body.id = body.id || (Math.max(...STATE.interlocks.map(i => i.id), 0) + 1);
    const idx = STATE.interlocks.findIndex(i => i.id === body.id);
    if (idx >= 0) STATE.interlocks[idx] = body;
    else STATE.interlocks.push(body);
    return mockResponse({ ok: true });
  }
  if (path === '/interlocks/delete') {
    STATE.interlocks = STATE.interlocks.filter(i => i.id !== body.id);
    return mockResponse({ ok: true });
  }

  // Manutenção (tamper)
  if (path === '/maint') {
    console.log('[MOCK] Manutenção:', body);
    return mockResponse({ ok: true });
  }

  // Grupos
  if (path === '/groups') {
    if (groupBusy(STATE.groups.find((g) => g.id === body.id))) return busyReply();
    body.id = body.id || (Math.max(...STATE.groups.map(g => g.id), 0) + 1);
    const idx = STATE.groups.findIndex(g => g.id === body.id);
    if (idx >= 0) STATE.groups[idx] = body;
    else STATE.groups.push(body);
    return mockResponse({ ok: true });
  }
  if (path === '/groups/delete') {
    if (groupBusy(STATE.groups.find((g) => g.id === body.id))) return busyReply();
    STATE.groups = STATE.groups.filter(g => g.id !== body.id);
    return mockResponse({ ok: true });
  }
  if (path === '/groups/command') {
    const g = STATE.groups.find(s => s.id === body.id);
    if (g) {
      if (body.acao === 'abrir') g.zonas.forEach((id) => driveZone(id, true, Number(body.durationS) || 600));
      else {
        zoneCloseIn(g.bombaZoneId);
        g.zonas.forEach((id) => zoneCloseIn(id, GROUP_DRAIN_MS));
      }
    }
    return mockResponse({ ok: true });
  }

  // Controle de nível (boia)
  if (path === '/levels') {
    body.id = body.id || (Math.max(...STATE.levels.map(l => l.id), 0) + 1);
    const idx = STATE.levels.findIndex(l => l.id === body.id);
    if (idx >= 0) STATE.levels[idx] = body;
    else STATE.levels.push(body);
    return mockResponse({ ok: true });
  }
  if (path === '/usage/reset') {
    STATE.usageZero = { ...STATE.usageZero, [body.id]: Math.floor(Date.now() / 1000) };
    return mockResponse({ ok: true });
  }
  if (path === '/levels/delete') {
    STATE.levels = STATE.levels.filter(l => l.id !== body.id);
    return mockResponse({ ok: true });
  }

  // Survey
  if (path === '/survey/clear') {
    STATE.survey = [];
    return mockResponse({ ok: true });
  }

  // Meteorologia
  if (path === '/weather/refresh') {
    const w = STATE.weather;
    if (!w.enabled) return mockResponse({ errors: ['meteorologia desativada: ative-a e informe a localização'] }, 400);
    if (!wifiState.connectedSsid) return mockResponse({ errors: ['gateway sem Wi-Fi'] }, 400);
    w.isMock = false;
    w.fetchedAt = localTs();
    return mockResponse({ ok: true });
  }
  if (path === '/weather/config') { // mesmas regras de parseWeatherConfig()
    const { enabled, lat, lon } = body;
    const errors = [];
    if (typeof enabled !== 'boolean') errors.push('enabled ausente');
    if (typeof lat !== 'number' || typeof lon !== 'number') errors.push('lat/lon ausentes');
    else if (Math.abs(lat) > 90) errors.push('lat fora de -90..90');
    else if (Math.abs(lon) > 180) errors.push('lon fora de -180..180');
    else if (enabled && !lat && !lon) errors.push('informe a localização');
    if (errors.length) return mockResponse({ errors: errors.slice(0, 1) }, 400);
    if (lat !== STATE.weather.lat || lon !== STATE.weather.lon) STATE.weather.fetchedAt = 0; // previsão de outro lugar
    Object.assign(STATE.weather, { enabled, lat, lon });
    if (enabled && wifiState.connectedSsid) STATE.weather.fetchedAt = localTs(); // o gateway consulta em seguida
    return mockResponse({ ok: true });
  }
  if (path === '/weather/rule') {
    // Form envia limiarMm em mm; backend/cache guardam em centi-mm (×100).
    const rule = {
      id: body.id || (Math.max(0, ...STATE.weather.rules.map((r) => r.id)) + 1),
      nome: body.nome || '',
      enabled: body.enabled ? 1 : 0,
      limiarMmCenti: Math.round(Number(body.limiarMm) * 100),
      limiarPct: mockNum(body.limiarPct),
      mensagem: body.mensagem || '',
      zonaIds: Array.isArray(body.zonaIds) ? body.zonaIds : [],
      grupoIds: Array.isArray(body.grupoIds) ? body.grupoIds : [],
    };
    const idx = STATE.weather.rules.findIndex((r) => r.id === rule.id);
    if (idx >= 0) STATE.weather.rules[idx] = rule;
    else STATE.weather.rules.push(rule);
    return mockResponse({ ok: true });
  }
  if (path === '/weather/rule/delete') {
    STATE.weather.rules = STATE.weather.rules.filter((r) => r.id !== body.id);
    return mockResponse({ ok: true });
  }

  // Modo Remoto
  if (path === '/remote/command') {
    const zid = Number(body.targetZoneId);
    const rz = STATE.zones.find((z) => z.id === zid);
    driveZone(zid, !zoneIsOpen(zid), ((rz && rz.padraoMin) || 20) * 60);
    return mockResponse({ ok: true });
  }
  if (path === '/remote/delete') {
    remoteAssociations = remoteAssociations.filter((a) => a.id !== body.id);
    return mockResponse({ ok: true });
  }
  if (path === '/remote') {
    if (!Array.isArray(body.triggers) || body.triggers.length === 0)
      return mockResponse({ errors: ['Selecione ao menos um gatilho.'] }, 400);
    if (!body.targetZoneId)
      return mockResponse({ errors: ['Selecione a saída a ser acionada.'] }, 400);
    const id = body.id || (Math.max(0, ...remoteAssociations.map((a) => a.id)) + 1);
    const record = {
      id,
      enabled: body.enabled !== false,
      targetZoneId: Number(body.targetZoneId),
      triggers: body.triggers.map((t) => ({ node: Number(t.node), inputIdx: Number(t.inputIdx), ledSlot: t.ledSlot != null ? Number(t.ledSlot) : 255 })),
    };
    const idx = remoteAssociations.findIndex((a) => a.id === id);
    if (idx >= 0) remoteAssociations[idx] = record;
    else remoteAssociations.push(record);
    return mockResponse({ ok: true });
  }
  // Fonte de Acionamento — POST /acionamento/entrada (upsert) e /acionamento/entrada/delete
  if (path === '/acionamento/entrada') {
    const node = Number(body.node);
    const i = Number(body.i);
    const mode = Number(body.mode);
    if (!Number.isFinite(node) || !Number.isFinite(i))
      return mockResponse({ errors: ['node e i são obrigatórios.'] }, 400);
    const key = node + ':' + i;
    STATE.acInputs[key] = {
      node,
      i,
      mode,
      invertido: !!body.invertido,
      active: !!(STATE.acInputs[key] || {}).active, // preserva estado ao vivo
      targetZoneId: Number(body.targetZoneId) || 0,
      driving: false,
    };
    return mockResponse({ ok: true });
  }
  if (path === '/acionamento/entrada/delete') {
    const node = Number(body.node);
    const i = Number(body.i);
    const key = node + ':' + i;
    if (STATE.acInputs[key]) Object.assign(STATE.acInputs[key], { mode: 0, invertido: false, targetZoneId: 0, driving: false }); // como o gateway: a entrada continua na lista
    return mockResponse({ ok: true });
  }
  // Importar backup (restaurar)
  if (path === '/import') {
    if (STATE.groups.some(groupBusy)) return busyReply();
    // body já é o objeto parseado (o fetch intercept faz JSON.parse(opts.body))
    const clients = Array.isArray(body.clients) ? body.clients : [];
    const client = clients[0] || {};
    // Backups reais aninham os arrays sob client.config (como buildClientBackup gera).
    // Mantém fallback para client direto caso config esteja ausente (formato legado).
    const cfg = (client.config && typeof client.config === 'object') ? client.config : client;
    // Seção presente substitui (mesmo vazia); ausente fica como está e volta em "mantidos". Botões e nomes só contam.
    const keys = ['zonas', 'programas', 'intertravamentos', 'grupos', 'niveis', 'remoteButtons', 'nomesSensores', 'regrasClima', 'clima', 'entradas'];
    const bad = keys.find((k) => k in cfg && !Array.isArray(cfg[k]));
    if (bad) return mockResponse({ ok: false, errors: [bad + ': não é uma lista'] }, 400);
    const has = (k) => k in cfg;
    if (has('zonas')) STATE.zones = cfg.zonas;
    if (has('programas')) STATE.programs = cfg.programas;
    if (has('intertravamentos')) STATE.interlocks = cfg.intertravamentos;
    if (has('grupos')) STATE.groups = cfg.grupos;
    if (has('niveis')) STATE.levels = cfg.niveis;
    if (has('regrasClima')) STATE.weather.rules = cfg.regrasClima;
    return mockResponse({
      ok: true,
      ...Object.fromEntries(keys.map((k) => [k, has(k) ? cfg[k].length : 0])),
      mantidos: keys.filter((k) => !has(k)),
    });
  }

  // Fallback 404
  return mockResponse({ error: 'Endpoint não mockado: ' + path }, 404);
}

console.log('[MOCK] API mockada ativada. Dados fake em STATE global.');
} // fim do bloco if has('mock')
