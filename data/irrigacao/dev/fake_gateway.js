// Gateway falso para testar o aplicativo contra um servidor MQTT de verdade: as respostas vêm do mock.js e as
// recusas seguem MqttPolicy.cpp (seções 5 a 7 da especificação).
// Uso à mão: node fake_gateway.js ws://localhost:9001/mqtt USUARIO SENHA
'use strict';
const fs = require('fs');
const path = require('path');
const load = (p) => fs.readFileSync(path.join(__dirname, p), 'utf-8');
const mqtt = new Function(load('../app/vendor/mqtt.min.js') + '\nreturn mqtt;')();

const GETS = 'overview zones programs groups groups/status stations sensors interlocks levels acionamento remote alerts audit weather time survey usage'.split(' ');
const POSTS = ('command groups/command remote/command stations/pulse zones zones/delete programs programs/toggle programs/delete groups groups/delete levels ' +
  'levels/delete interlocks interlocks/delete acionamento/entrada acionamento/entrada/delete remote remote/delete sensors/name weather/config weather/rule ' +
  'weather/rule/delete weather/refresh timezone usage/reset').split(' ');
const TABLES = { zonas: ['zones'], prog: ['programs'], grupos: ['groups'], est: ['stations'], regras: ['levels', 'interlocks', 'weather'] };

function mockApi() {
  const window = { fetch: () => Promise.reject(new Error('rota desconhecida')) };
  new Function('window', 'location', 'console', load('mock.js'))(window, { search: '?mock=1' }, { log() {} });
  return async (method, route, body) => {
    const r = await window.fetch('/api/gateway/' + route, { method, body: body && JSON.stringify(body) });
    return { st: r.status, b: await r.json() };
  };
}

class FakeGateway {
  constructor({ url, user, pass, clockS = 0 }) {
    Object.assign(this, { url, user, pass, clockS });
    this.base = `fazenda/${user}/`;
    this.api = mockApi();
    this.seen = []; // [cid, id, st]
    this.stamps = [];
    this.requests = []; // tudo o que chegou, na ordem
    this.executed = []; // só o que rodou
    this.answers = {}; // rota → resposta forçada: { st, b }, 'mudo' (executa e cala) ou 'perde' (não executa nem responde)
    this.rev = { zonas: 1, prog: 1, grupos: 1, est: 1, regras: 1 };
    this.n = 0;
    this.patch = (s) => s;
  }
  hora() {
    return Math.floor(Date.now() / 1000) + this.clockS;
  }
  start() {
    this.session = [...crypto.getRandomValues(new Uint8Array(4))].map((b) => b.toString(16).padStart(2, '0')).join('');
    const estado = this.base + 'gw/estado';
    const c = (this.client = mqtt.connect(this.url, {
      clientId: 'gw-' + this.user, keepalive: 2, username: this.user, password: this.pass, reconnectPeriod: 0, protocolVersion: 4, timerVariant: 'native', forceNativeWebSocket: true,
      will: { topic: estado, payload: '{"v":1,"online":false}', qos: 1, retain: true },
    }));
    c.on('message', (t, p, k) => this.receive(t, p, k));
    return new Promise((ok, bad) => {
      c.on('error', bad);
      c.on('connect', () => c.subscribe(this.base + 'app/+/pedido', { qos: 1 }, async () => {
        c.publish(estado, JSON.stringify({ v: 1, online: true, sessao: this.session, fw: 'teste' }), { qos: 1, retain: true });
        await this.summary();
        this.every = setInterval(() => this.changed(), 2000);
        ok(this);
      }));
    });
  }
  // Corte de energia: o servidor nota pelo silêncio (3 s com keepalive 2) e publica a última vontade.
  crash() {
    clearInterval(this.every);
    this.client.stream.destroy();
    this.client.end(true);
  }
  async restart() {
    this.crash();
    await new Promise((r) => setTimeout(r, 200));
    return this.start();
  }
  async build() {
    const get = async (r) => (await this.api('GET', r)).b;
    const [geral, zones, stations] = [await get('overview'), await get('zones'), await get('stations')];
    const hora = this.hora();
    geral.nowEpoch = hora;
    return this.patch({
      v: 1, sessao: this.session, n: ++this.n, hora, geral,
      zonas: zones.map((z) => ({ id: z.id, a: z.aberta ? 1 : 0, r: z.restanteS })),
      est: stations.map((s) => ({ n: '!' + (s.node >>> 0).toString(16).padStart(8, '0'), ...(s.heard ? { s: s.secsSinceHeard } : {}), v: s.vbatCentiV })),
      rev: { ...this.rev },
    });
  }
  async summary() {
    const s = await this.build();
    this.print = JSON.stringify([s.zonas.map((z) => z.a), s.rev, s.geral.alertCount]);
    this.sentAt = Date.now();
    this.client.publish(this.base + 'gw/resumo', JSON.stringify(s), { qos: 0, retain: true });
  }
  async changed() {
    if (this.quiet || !this.client.connected) return;
    const s = await this.build();
    if (JSON.stringify([s.zonas.map((z) => z.a), s.rev, s.geral.alertCount]) !== this.print || Date.now() - this.sentAt >= 60000) await this.summary();
  }
  async receive(topic, payload, packet) {
    const cid = (/^fazenda\/[a-z0-9_]+\/app\/([0-9a-f]{16})\/pedido$/.exec(topic) || [])[1];
    if (packet.retain || !cid || payload.length > 4608) return;
    let q;
    try {
      q = JSON.parse(payload);
    } catch (e) {
      return;
    }
    this.requests.push({ ...q, cid, at: Date.now() });
    const answer = (a) => this.client.publish(`${this.base}gw/resposta/${cid}`, JSON.stringify({ v: 1, id: q.id, ...a }), { qos: 1 });
    const post = q.m === 'POST';
    const route = q.r.slice(1).split('?')[0];
    if (q.v !== 1) return answer({ st: 400 });
    if (!(post ? POSTS : GETS).includes(route) || (route === 'command' && q.b.kind === 'approve_pairing' && !(q.b.node > 0))) return answer({ st: 403 });
    if (q.s !== this.session) return answer({ st: 409 });
    if (post) {
      if (!(Math.abs(q.t - this.hora()) <= 30)) return answer({ st: 408 });
      const dup = this.seen.find((s) => s[0] === cid && s[1] === q.id);
      if (dup) return answer({ st: dup[2], dup: true });
    }
    const now = Date.now();
    this.stamps = this.stamps.filter((t) => now - t < 1000);
    if (this.stamps.length >= 5) return answer({ st: 429 });
    this.stamps.push(now);
    const forced = this.answers[route];
    if (forced === 'perde') return;
    if (forced && forced.st) return answer(forced);
    const a = await this.api(q.m, q.r.slice(1), q.b);
    this.executed.push(q);
    if (post) {
      this.seen = [...this.seen.slice(-31), [cid, q.id, a.st]];
      if (a.st === 200) Object.keys(TABLES).forEach((t) => TABLES[t].includes(route.split('/')[0]) && this.rev[t]++);
    }
    if (forced !== 'mudo') answer(a);
  }
}
module.exports = { FakeGateway, mqtt };

if (require.main === module) {
  const [url, user, pass] = process.argv.slice(2);
  new FakeGateway({ url, user, pass }).start().then(() => console.log('Gateway falso no ar em ' + url), (e) => {
    console.error(String(e));
    process.exit(1);
  });
}
