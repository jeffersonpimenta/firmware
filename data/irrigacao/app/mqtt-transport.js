// mqtt-transport.js — as telas do painel falam com o gateway por MQTT em vez de HTTP.
// Troca window.fetch nas rotas /api/*, como o mock.js faz na demonstração.
'use strict';
(function () {
  const GET_RETRY_MS = 10000;
  const GAP_MS = 300; // o gateway aceita 5 pedidos por segundo, somados todos os celulares
  const OLD_S = 150;
  const ALERTS_MS = 60000;
  const AUDIT_MAX = 250; // acima disto a resposta passa de 32 KB (507)
  const BODY_MAX = 4096;

  // Rota → contador em `rev` do resumo: só é pedida de novo quando ele muda.
  const LISTS = { '/zones': 'zonas', '/programs': 'prog', '/groups': 'grupos', '/stations': 'est', '/levels': 'regras', '/interlocks': 'regras' };
  // Nunca saem daqui: o gateway responderia 403.
  const LOCAL = ['GET /export', 'POST /import', 'POST /stations/delete', 'POST /stations/config', 'POST /maint', 'POST /system/ble-window',
    'POST /time', 'POST /time/sync', 'POST /survey/clear', 'GET /mqtt', 'POST /mqtt'];
  const COMMANDS = ['/command', '/groups/command', '/remote/command', '/stations/pulse'];

  const LOCAL_MSG = 'disponível só no painel da fazenda';
  const NO_ANSWER = 'Sem confirmação: confira o estado antes de repetir.';
  const NOT_SENT = 'Comando não enviado: sem dados recentes da fazenda.';
  const REASONS = {
    400: 'este aplicativo não combina com a versão do gateway',
    403: LOCAL_MSG,
    404: 'o gateway desta fazenda não tem esta função',
    408: 'a hora deste aparelho não bate com a do gateway. Nada foi feito; confira o estado e tente de novo',
    413: 'pedido grande demais',
    429: 'o gateway está ocupado. Nada foi feito; tente de novo em instantes',
    503: 'o gateway está sem memória livre. Tente de novo em instantes',
    507: 'a resposta não coube na memória do gateway',
  };

  const isObj = (v) => !!v && typeof v === 'object' && !Array.isArray(v);
  const n0 = (v) => (Number.isFinite(Number(v)) ? Number(v) : 0);
  const hex = (bytes) => [...crypto.getRandomValues(new Uint8Array(bytes))].map((b) => b.toString(16).padStart(2, '0')).join('');

  // localhost e redes privadas: os únicos lugares onde a montagem local aceita ws://.
  const isPrivate = (h) => /^(localhost|127\.|10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/.test(h) && /^(localhost|[\d.]+)$/.test(h);
  function urlOf(f) {
    if (!f.tls && !isPrivate(f.servidor)) throw new Error('sem TLS só em rede local');
    return (f.tls ? 'wss://' : 'ws://') + f.servidor + ':' + f.porta + f.caminho;
  }
  // Uma conexão nova por tentativa: a biblioteca reenvia sozinha o que ficou sem confirmação, e comando não pode repetir.
  function open(mqtt, farm, clientId) {
    return mqtt.connect(urlOf(farm), {
      clientId, username: farm.usuario, password: farm.senha, clean: true, protocolVersion: 4, keepalive: 30, connectTimeout: 10000,
      reconnectPeriod: 0, resubscribe: false, queueQoSZero: false, timerVariant: 'native', forceNativeWebSocket: true,
    });
  }
  function shut(c) {
    // Quem ouve os eventos já deixou de olhar para esta conexão.
    c.on('error', () => {});
    c.end(true);
  }
  const refusedBy = (e) => !!e && (e.code === 4 || e.code === 5);
  const parse = (payload) => {
    try {
      const m = JSON.parse(new TextDecoder().decode(payload));
      return isObj(m) ? m : null;
    } catch (e) {
      return null;
    }
  };

  function create({ mqtt, farm, cid, onChange, now = Date.now }) {
    const base = 'fazenda/' + farm.usuario + '/';
    let client = null;
    let ready = false; // conectado e com as assinaturas aceitas
    let refused = false;
    let stopped = false;
    let tries = 0;
    let timer = 0; // nova tentativa
    let steady = 0;
    let online = null; // null = o servidor ainda não disse
    let session = '';
    let newer = false; // o gateway fala uma versão que este app não conhece
    let summary = null;
    let off = null; // relógio do gateway menos o deste aparelho, em ms
    let slow = null; // última amostra de hora que não bateu com `off`
    let edits = 0; // sobe a cada comando: lista pedida antes dele não vale
    let lastSend = 0;
    let pumpTimer = 0;
    const lists = {};
    const pending = new Map();
    const queue = [];
    const waiters = new Set();
    let denied = new Set(LOCAL);

    function changed() {
      waiters.forEach((w) => w());
      if (onChange) onChange();
    }
    // Espera `ok()` virar verdade; cancela junto com o pedido.
    function until(ok, signal) {
      return new Promise((done, fail) => {
        const end = (fn, v) => {
          waiters.delete(check);
          if (signal) signal.removeEventListener('abort', gone);
          fn(v);
        };
        const gone = () => end(fail, new DOMException('cancelado', 'AbortError'));
        const check = () => {
          if (ok()) end(done);
          else if (offline()) end(fail, new TypeError('sem conexão'));
        };
        waiters.add(check);
        if (signal && signal.aborted) return gone();
        if (signal) signal.addEventListener('abort', gone);
        check();
      });
    }
    const reachable = () => ready && online === true;
    const offline = () => refused || stopped || newer || online === false || (!ready && tries > 0);

    // ----- Relógio e idade dos dados -----
    const gwNow = () => (now() + (off || 0)) / 1000;
    // Mensagem que esperou na rede traz hora velha. Só aceita um relógio mais atrasado depois de duas no mesmo ritmo.
    function sample(hora) {
      const t = now();
      const o = hora * 1000 - t;
      if (off === null || o >= off || off - o < 2000) {
        off = off === null ? o : Math.max(off, o);
        slow = null;
      } else if (slow && t - slow.t >= 1500 && Math.abs(t - slow.t - (hora - slow.hora) * 1000) <= 2500) {
        off = o;
        slow = null;
      } else slow = { t, hora };
    }
    // Segundos desde que o gateway gerou o resumo (não desde que chegou). Infinity = não dá para saber.
    function age() {
      if (!summary) return Infinity;
      if (!summary.hora) return summary.live ? (now() - summary.got) / 1000 : Infinity;
      const a = gwNow() - summary.hora;
      return a < -60 ? Infinity : Math.max(0, a);
    }
    const fresh = () => reachable() && age() <= OLD_S;
    const elapsed = () => (Number.isFinite(age()) ? Math.floor(age()) : 0);

    // ----- Conexão -----
    function connect() {
      clearTimeout(timer);
      if (client || stopped || refused) return;
      let c;
      try {
        c = client = open(mqtt, farm, 'app-' + cid);
      } catch (e) {
        client = null;
        tries++;
        return changed();
      }
      const mine = (fn) => (...a) => client === c && fn(...a);
      c.on('connect', mine(() => {
        const topics = { [base + 'gw/estado']: { qos: 1 }, [base + 'gw/resumo']: { qos: 0 }, [base + 'gw/resposta/' + cid]: { qos: 1 } };
        c.subscribe(topics, mine((err, granted) => {
          if (err || (granted || []).some((g) => g.qos > 2)) return drop();
          ready = true;
          steady = setTimeout(() => (tries = 0), 30000);
          setTimeout(mine(() => {
            if (online !== null) return;
            online = false; // nenhum gateway apareceu neste login
            changed();
          }), 4000);
          changed();
          pump();
        }));
      }));
      c.on('message', mine(receive));
      c.on('error', mine((e) => {
        refused = refusedBy(e);
        drop();
      }));
      c.on('close', mine(drop));
      changed();
    }
    function drop() {
      const c = client;
      client = null;
      ready = false;
      online = null;
      session = '';
      clearTimeout(steady);
      if (c) shut(c);
      queue.splice(0).forEach((r) => r.lost(false));
      [...pending.values()].forEach((r) => r.lost(true));
      if (!stopped && !refused) {
        const wait = Math.min(60000, 1000 * 2 ** Math.min(tries, 6)) * (0.5 + Math.random() / 2);
        tries++;
        timer = setTimeout(connect, wait);
      }
      changed();
    }
    // Depois de o aparelho dormir a conexão pode parecer viva e não estar.
    function restart() {
      if (stopped || refused) return;
      if (client) drop();
      tries = 0;
      connect();
    }

    // ----- Mensagens do gateway -----
    function receive(topic, payload, packet) {
      const m = parse(payload);
      if (!m) return;
      const kind = topic.slice(base.length);
      if (kind === 'gw/resposta/' + cid) return answer(m);
      if (m.v !== 1) {
        newer = true;
        return changed();
      }
      if (kind === 'gw/estado') {
        newer = false;
        online = m.online === true;
        const s = online && /^[0-9a-f]{8}$/.test(m.sessao) ? m.sessao : '';
        if (s !== session) denied = new Set(LOCAL);
        session = s;
        changed();
      } else if (kind === 'gw/resumo') takeSummary(m, !packet.retain);
    }
    function takeSummary(m, live) {
      if (!isObj(m.geral)) return;
      if (summary && summary.sessao === m.sessao && n0(m.n) < summary.n) return;
      const hora = n0(m.hora);
      if (live && hora) sample(hora);
      summary = {
        live, hora, got: now(), sessao: String(m.sessao), n: n0(m.n), geral: m.geral, rev: isObj(m.rev) ? m.rev : {},
        zonas: new Map((Array.isArray(m.zonas) ? m.zonas : []).filter(isObj).map((z) => [n0(z.id), z])),
        est: new Map((Array.isArray(m.est) ? m.est : []).filter(isObj).map((s) => [parseInt(String(s.n).slice(1), 16), s])),
      };
      changed();
    }

    // ----- Pedidos -----
    // GET pode ser repetido; POST sai uma única vez, aconteça o que acontecer.
    function send(method, path, body, signal) {
      const post = method === 'POST';
      return new Promise((resolve, reject) => {
        const route = path.split('?')[0];
        const r = { post, path, route, body, tries: 0, id: '', timer: 0 };
        const finish = (fn, v) => {
          clearTimeout(r.timer);
          pending.delete(r.id);
          const i = queue.indexOf(r);
          if (i >= 0) queue.splice(i, 1);
          if (signal) signal.removeEventListener('abort', gone);
          r.over = true;
          fn(v);
        };
        r.done = (v) => finish(resolve, v);
        r.lost = (sent) => {
          if (!post) return finish(reject, new TypeError('sem conexão'));
          finish(resolve, sent ? warn(504, NO_ANSWER) : warn(503, NOT_SENT));
        };
        const gone = () => (post ? r.lost(!!r.id) : finish(reject, new DOMException('cancelado', 'AbortError')));
        if (signal && signal.aborted) return gone();
        if (signal) signal.addEventListener('abort', gone);
        enqueue(r);
      });
    }
    function enqueue(r) {
      if (r.over) return;
      const i = r.post ? queue.findIndex((q) => !q.post) : -1; // comando passa à frente das leituras
      queue.splice(i < 0 ? queue.length : i, 0, r);
      pump();
    }
    function pump() {
      if (pumpTimer || !queue.length) return;
      const wait = Math.min(GAP_MS, lastSend + GAP_MS - now());
      if (wait > 0) {
        pumpTimer = setTimeout(() => {
          pumpTimer = 0;
          pump();
        }, wait);
        return;
      }
      const r = queue.shift();
      if (r.post ? !fresh() : !reachable()) r.lost(false);
      else transmit(r);
      pump();
    }
    function transmit(r) {
      lastSend = now();
      r.tries++;
      r.id = hex(4);
      r.session = session;
      const m = { v: 1, id: r.id, s: session, m: r.post ? 'POST' : 'GET', r: r.path };
      if (r.post) Object.assign(m, { t: Math.round(gwNow()), b: r.body });
      pending.set(r.id, r);
      if (!r.post) {
        r.timer = setTimeout(() => {
          pending.delete(r.id);
          enqueue(r);
        }, GET_RETRY_MS);
      }
      client.publish(base + 'app/' + cid + '/pedido', JSON.stringify(m), { qos: 1, retain: false });
    }
    function answer(m) {
      const r = pending.get(m.id);
      if (!r) return;
      pending.delete(m.id);
      clearTimeout(r.timer);
      const st = Number.isInteger(m.st) && m.st >= 200 && m.st <= 599 ? m.st : 502;
      if (st === 409 && m.b === undefined) return conflict(r);
      if (st === 429 && !r.post && r.tries < 4) {
        r.timer = setTimeout(() => enqueue(r), 1000 + Math.random() * 1000);
        return;
      }
      // Sem corpo = recusa do próprio acesso remoto ou rota que esta versão não tem.
      if ((st === 403 || st === 404) && m.b === undefined && r.route !== '/command') {
        denied.add((r.post ? 'POST ' : 'GET ') + r.route);
        changed();
      }
      r.done({ status: st, body: m.b === undefined && st !== 200 ? { errors: [REASONS[st] || 'o gateway recusou (' + st + ')'] } : m.b });
    }
    // Sessão antiga: relê gw/estado. A leitura segue com a sessão nova; o comando volta para a pessoa decidir.
    async function conflict(r) {
      if (client) client.subscribe(base + 'gw/estado', { qos: 1 });
      const wait = new AbortController();
      const t = setTimeout(() => wait.abort(), 5000);
      await until(() => reachable() && session && session !== r.session, wait.signal).catch(() => {});
      clearTimeout(t);
      if (r.over) return;
      if (r.post) r.done(warn(409, 'O gateway reconectou e o comando não foi executado. Confira o estado e tente de novo.'));
      else if (r.tries < 3 && reachable()) enqueue(r);
      else r.lost(true);
    }
    const warn = (status, aviso) => ({ status, body: { errors: [aviso], aviso } });

    // ----- Respostas montadas com o resumo -----
    function overview() {
      const g = { ...summary.geral };
      const e = elapsed();
      g.nowEpoch = summary.hora ? Math.floor(gwNow()) : 0;
      g.runningRemainS = Math.max(0, n0(g.runningRemainS) - e);
      g.runningRemainMin = Math.ceil(g.runningRemainS / 60);
      g.pairingSecondsLeft = Math.max(0, n0(g.pairingSecondsLeft) - e);
      return g;
    }
    // `rev` só vale dentro da mesma sessão.
    const revOf = (route) => (summary && session && summary.sessao === session ? session + ':' + summary.rev[LISTS[route]] : null);
    function valid(route, e) {
      if (e.edits !== edits || !summary) return false;
      if (route === '/alerts') return e.alerts === summary.geral.alertCount && now() - e.got < ALERTS_MS;
      if (!e.rev || e.rev !== revOf(route)) return false;
      if (route !== '/stations') return true;
      // Sinal, sincronia e avisos só mudam quando a estação fala, e isso não sobe o `rev`.
      return e.alerts === summary.geral.alertCount &&
        ![...summary.est.values()].some((s) => s.s != null && summary.hora - n0(s.s) > e.at - 2);
    }
    async function list(route, signal) {
      const e = lists[route];
      if (e && (!reachable() || valid(route, e))) return { status: 200, body: withState(route, e) };
      const mark = { rev: LISTS[route] ? revOf(route) : null, edits, at: gwNow(), got: now(), alerts: summary && summary.geral.alertCount };
      const a = await send('GET', route, null, signal);
      if (a.status !== 200 || !Array.isArray(a.body)) return a;
      lists[route] = { ...mark, body: a.body.filter(isObj) };
      return { status: 200, body: withState(route, lists[route]) };
    }
    function withState(route, e) {
      const live = summary && (!summary.hora || summary.hora >= Math.floor(e.at)); // senão a lista é mais nova que o resumo
      const past = live ? elapsed() : Math.max(0, Math.floor(gwNow() - e.at));
      if (route === '/zones') {
        return e.body.map((z) => {
          const s = live ? summary.zonas.get(n0(z.id)) || {} : { a: z.aberta, r: z.restanteS };
          return { ...z, aberta: !!s.a, restanteS: s.a ? Math.max(0, n0(s.r) - past) : 0 };
        });
      }
      if (route === '/stations') {
        return e.body.map((x) => {
          const s = live && summary.est.get(n0(x.node));
          if (!s) return x.heard === false ? x : { ...x, secsSinceHeard: n0(x.secsSinceHeard) + (live ? 0 : past) };
          return { ...x, heard: s.s != null, secsSinceHeard: s.s != null ? n0(s.s) + past : 0, vbatCentiV: n0(s.v) };
        });
      }
      return e.body;
    }

    async function call(method, path, body, signal) {
      const route = path.split('?')[0];
      if (denied.has(method + ' ' + route) || (route === '/command' && body && body.kind === 'approve_pairing')) {
        return { status: 403, body: { errors: [LOCAL.includes(method + ' ' + route) || route === '/command' ? LOCAL_MSG : REASONS[404]] } };
      }
      if (method === 'POST') {
        if (!fresh()) return warn(503, NOT_SENT);
        if (new TextEncoder().encode(JSON.stringify(body)).length > BODY_MAX) return { status: 413, body: { errors: [REASONS[413]] } };
        if (COMMANDS.includes(route)) delete lists['/alerts'];
        else edits++;
        const a = await send(method, path, body, signal);
        if (COMMANDS.includes(route)) delete lists['/alerts'];
        else edits++;
        return a;
      }
      if (route === '/overview') {
        if (!summary) await until(() => summary, signal);
        return { status: 200, body: overview() };
      }
      const cached = LISTS[route] || route === '/alerts';
      if (!(cached && lists[route]) && !reachable()) await until(reachable, signal);
      if (cached) return list(route, signal);
      const p = route === '/audit' ? path.replace(/([?&]n=)(\d+)/, (_, k, n) => k + Math.min(n, AUDIT_MAX)) : path;
      return send('GET', p, null, signal);
    }

    // Estado das zonas sem nenhum pedido, para abrir a tela inicial com o gateway fora do ar.
    const bare = () => ({
      ov: summary && overview(),
      n: summary && summary.n,
      sessao: summary && summary.sessao,
      live: !!summary && summary.live,
      zones: summary ? [...summary.zonas.values()].map((z) => ({ id: n0(z.id), name: '', aberta: !!z.a, restanteS: z.a ? Math.max(0, n0(z.r) - elapsed()) : 0 })) : [],
      list: (route) => (lists[route] ? withState(route, lists[route]) : null),
    });

    return {
      connect, restart, call, bare,
      stop() {
        stopped = true;
        clearTimeout(timer);
        drop();
      },
      isDenied: (method, route) => denied.has(method + ' ' + route),
      status: () => ({ ready, refused, online, newer, tries, age: age(), fresh: fresh(), session }),
    };
  }

  // Botão "Testar": conexão à parte, com outro identificador, só para ler gw/estado.
  function probe(mqtt, farm, ms = 12000) {
    return new Promise((done) => {
      let c;
      let got = 'servidor';
      let over = false;
      const end = (v) => {
        if (over) return;
        over = true;
        clearTimeout(t);
        if (c) shut(c);
        done(v);
      };
      const t = setTimeout(() => end(got), ms);
      try {
        c = open(mqtt, farm, 'app-' + hex(8));
      } catch (e) {
        return end('servidor');
      }
      c.on('error', (e) => end(refusedBy(e) ? 'senha' : 'servidor'));
      c.on('close', () => end('servidor'));
      c.on('message', (topic, payload) => {
        const m = parse(payload);
        if (m) end(m.online === true ? 'ok' : 'desligado');
      });
      c.on('connect', () => c.subscribe('fazenda/' + farm.usuario + '/gw/estado', { qos: 1 }, (err, granted) => {
        if (err || (granted || []).some((g) => g.qos > 2)) return end('senha');
        got = 'ausente';
        setTimeout(() => end(got), 3000);
      }));
    });
  }

  // Resposta no formato do fetch, para api.js e as telas não saberem da diferença.
  function install(link) {
    const real = window.fetch.bind(window);
    window.fetch = async (url, opts) => {
      const m = /^\/api\/(gateway|node)(\/.*)$/.exec(url);
      if (!m) return real(url, opts);
      const o = opts || {};
      const a = m[1] === 'node' ? { status: 403, body: { errors: [LOCAL_MSG] } }
        : await link.call(o.method || 'GET', m[2], o.body ? JSON.parse(o.body) : {}, o.signal);
      return new Response(a.body === undefined ? '' : JSON.stringify(a.body), { status: [204, 205].includes(a.status) ? 200 : a.status });
    };
  }

  const api = { create, probe, install, hex, isPrivate, urlOf };
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  else window.IrrigLink = api;
})();
