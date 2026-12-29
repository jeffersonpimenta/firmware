// config.js — o que muda nas telas do painel quando elas rodam no aplicativo:
// tela Acesso remoto, avisos de conexão e funções que só existem no painel da fazenda.
'use strict';
(function () {
  const ONLY_HERE = 'Esta configuração vale só para este aparelho e não muda nada no gateway.';
  const LOCAL_TXT = 'Disponível só no painel da fazenda.';
  const st0 = { ready: false, refused: false, online: null, newer: false, tries: 0, age: Infinity, fresh: false };
  const status = () => (link ? link.status() : st0);

  // ===== Telas só locais e funções que o gateway recusou =====
  const paintLocal = () => put(`<div class="card amberbox"><b>${LOCAL_TXT}</b> Conecte o aparelho à rede da fazenda e abra o painel do gateway no navegador.</div>`);
  ['wifi', 'sistema'].forEach((k) => (SCREENS[k] = { sub: SCREENS[k].sub, paint: paintLocal }));
  // Menos pedidos: dados do celular e o limite do gateway são divididos por todos.
  ['acionamento', 'grupos', 'sensores'].forEach((k) => (SCREENS[k].every = 5000));

  SCREENS.config = { sub: 'Acesso remoto', paint: paintConfig };
  // A do gateway só existe no painel dele; aqui o mesmo nome é a conexão deste aparelho.
  delete SCREENS.remoto;
  MENU.splice(MENU.findIndex(([k]) => k === 'remoto'), 1);
  MENU.unshift(['config', 'Controladores deste aparelho, login e avisos']);
  const MENU_ALL = MENU.slice();
  const SCREEN_ROUTE = { acionamento: '/acionamento', grupos: '/groups', niveis: '/levels', meteo: '/weather', sensores: '/sensors', auditlog: '/audit', historico: '/audit', radio: '/stations', horario: '/time' };
  const no = (method, route) => !!link && link.isDenied(method, route);
  function trimMenu() {
    const keep = MENU_ALL.filter(([k]) => !SCREEN_ROUTE[k] || !no('GET', SCREEN_ROUTE[k]));
    if (keep.length !== MENU.length) {
      MENU.splice(0, MENU.length, ...keep);
      if (curName === 'mais') nav('mais');
    }
    if (SCREEN_ROUTE[curName] && no('GET', SCREEN_ROUTE[curName])) {
      nav('mais');
      toast('O gateway desta fazenda não tem esta função à distância.', true);
    }
  }

  // Controle → rota que ele usa. Recusada: some da tela; com texto, o aviso fica no lugar.
  const CONTROLS = [
    ['#stEdit', '/stations/config', 'Editar e remover: disponível só no painel da fazenda.'],
    ['[data-pair]', '', 'Aprovar pareamento: disponível só no painel da fazenda.'],
    ['[data-setman],#srcMan .frow', '/time', 'Ajuste manual: disponível só no painel da fazenda.'],
    ['[data-sync]', '/time/sync', 'Sincronizar agora: disponível só no painel da fazenda.'],
    ['#cov-clear', '/survey/clear'], ['[data-znew],[data-zedit]', '/zones'], ['[data-pnew]', '/programs'], ['[data-ptoggle]', '/programs/toggle'],
    ['[data-gnew]', '/groups'], ['[data-nnew]', '/levels'], ['[data-itlnew]', '/interlocks'], ['[data-acedit]', '/acionamento/entrada'],
    ['[data-mtcfg]', '/weather/config'], ['[data-mtnew],[data-mttog]', '/weather/rule'], ['[data-mtref]', '/weather/refresh'], ['[data-tz]', '/timezone'],
    ['#stPulse', '/stations/pulse'],
  ];
  // Tudo o que manda um comando ou grava algo no gateway.
  const COMMANDS = '[data-zopen],[data-zclose],[data-closeall],[data-ack],[data-ptoggle],[data-mttog],[data-mtref],[data-tz],[data-save],[data-del],[data-yes],[data-sensor],[data-favopen],#stPulse';

  function guard() {
    if (curName === 'config') return;
    const fresh = status().fresh;
    document.querySelectorAll(COMMANDS).forEach((el) => {
      if (!fresh && !el.disabled) {
        el.disabled = true;
        el.dataset.old = '';
      } else if (fresh && 'old' in el.dataset) {
        el.disabled = false;
        delete el.dataset.old;
      }
    });
    CONTROLS.forEach(([sel, route, txt]) => {
      if (route && !no('POST', route)) return;
      document.querySelectorAll(sel).forEach((el, i) => {
        if (el.classList.contains('hidden')) return;
        el.classList.add('hidden');
        if (txt && !i) el.insertAdjacentHTML('afterend', `<div class="sub">${txt}</div>`);
      });
    });
    if (no('GET', '/survey')) document.querySelectorAll('[data-radioseg="cobertura"]').forEach((el) => el.classList.add('hidden'));
    // O arquivo inteiro do registro não cabe numa resposta MQTT.
    view.querySelectorAll('a[download]').forEach((el) => el.parentElement.classList.add('hidden'));
  }
  new MutationObserver(guard).observe(document.body, { childList: true, subtree: true });

  // Gateway fora do ar: a tela inicial ainda mostra o último resumo.
  const loadLive = SCREENS.overview.load;
  SCREENS.overview.load = () => {
    const s = status();
    const last = link && link.bare();
    if (!last || !last.ov || (s.ready && s.online !== false) || (!s.ready && !s.tries)) return loadLive();
    const list = (r) => last.list(r) || [];
    return Promise.resolve({
      ov: last.ov, alerts: list('/alerts'), zones: last.list('/zones') || last.zones, stations: list('/stations'), programs: list('/programs'),
      time: (cache['/time'] || {}).v || null, groups: list('/groups'),
    });
  };

  // ===== Conexão e idade dos dados =====
  function problem(s) {
    const data = Number.isFinite(s.age) ? ` Dados de ${fmtSince(s.age)}.` : '';
    const off = data + ' Comandos desativados.';
    if (otherTab) return 'O aplicativo foi aberto em outra aba ou janela. Recarregue para usar aqui.';
    if (s.refused) return 'Senha recusada pelo servidor. Confira em Mais › Acesso remoto.';
    if (s.newer) return 'O gateway usa uma versão mais nova. Atualize o aplicativo.';
    if (!s.ready) return s.tries ? 'Sem conexão com o servidor.' + off : 'Conectando…' + data;
    if (s.online === false) return 'O gateway está sem conexão.' + off;
    if (s.fresh) return '';
    return Number.isFinite(s.age) && s.age > 0 ? 'Dados antigos: ' + fmtSince(s.age) + '. Comandos desativados.' : 'Esperando os dados do gateway…';
  }
  function setText(id, t) {
    if ($(id).textContent !== t) $(id).textContent = t;
  }
  // Estado de uma fazenda da lista: [cor do chip, texto].
  function farmState(l) {
    const s = l.status();
    if (s.refused) return ['red', 'Senha recusada'];
    if (s.newer) return ['amber', 'Atualize o aplicativo'];
    if (!s.ready) return s.tries ? ['amber', 'Sem conexão'] : ['gray', 'Conectando…'];
    if (s.online === false) return ['red', 'Gateway sem conexão'];
    if (!s.fresh) return ['amber', 'Sem dados recentes'];
    const n = num((l.bare().ov || {}).alertCount);
    return ['green', 'Conectado' + (n ? ` · ${n} ${n === 1 ? 'alerta' : 'alertas'}` : '')];
  }
  function show(id) {
    if (!links.has(id) || id === Login.active().id) return;
    Login.use(id);
    location.reload();
  }
  const pick = $('farmPick');
  let picked = '';
  // Com mais de uma fazenda, o nome no alto vira o seletor.
  function paintPick() {
    const farms = Login.list();
    if (!link || farms.length < 2) return;
    const html = farms.map((f) => `<option value="${esc(f.id)}">${esc(Login.label(f))}</option>`).join('');
    if (html === picked) return;
    pick.innerHTML = picked = html;
    pick.value = Login.active().id;
    pick.classList.remove('hidden');
    $('farmName').classList.add('hidden');
  }
  pick.addEventListener('change', () => {
    if (formOpen && !confirm('Trocar de controlador e perder o que não foi salvo?')) return (pick.value = Login.active().id);
    return show(pick.value);
  });
  if ('serviceWorker' in navigator) navigator.serviceWorker.addEventListener('message', (e) => e.data && e.data.fazenda && show(e.data.fazenda));

  let wasFresh = false;
  function paintStatus() {
    const s = status();
    const msg = link ? problem(s) : '';
    // Primeiros instantes da abertura: ainda não é um problema.
    const calm = !s.tries && !otherTab && !s.refused && performance.now() < 4000;
    $('appbar').classList.toggle('hidden', !msg || calm);
    document.body.classList.toggle('appbar-on', !!msg);
    document.body.classList.toggle('antigos', !!link && !s.fresh && !['config', 'mais'].includes(curName));
    setText('appbar', msg);
    setText('linkState', !link ? 'nenhum controlador configurado' : s.fresh ? 'conectado' : s.ready || s.tries ? 'sem dados recentes' : 'conectando…');
    view.querySelectorAll('[data-fstate]').forEach((el) => {
      const l = links.get(el.dataset.fstate);
      const [cls, txt] = l ? farmState(l) : ['gray', ''];
      if (el.textContent !== txt) el.textContent = txt;
      el.className = 'chip ' + cls;
    });
    paintPick();
    if ($('cfgState')) setText('cfgState', msg || (link ? 'Conectado. Dados de ' + fmtSince(s.age) + '.' : ''));
  }
  window.onLinkChange = (id) => {
    const f = Login.list().find((x) => x.id === id);
    const { ov } = links.get(id).bare();
    if (f && ov && ov.farmName && f.fazenda !== String(ov.farmName)) Login.put({ ...f, fazenda: String(ov.farmName) });
    paintStatus();
    if (id !== Login.active().id) return;
    guard();
    trimMenu();
    const s = status();
    if (s.fresh !== wasFresh) {
      wasFresh = s.fresh;
      lastDone = 0; // a conexão caiu ou voltou: redesenhar já
    }
  };
  setInterval(() => {
    paintStatus();
    guard();
    trimMenu();
  }, 1000);

  let hiddenAt = 0;
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) hiddenAt = Date.now();
    else if (otherTab) location.reload();
    else if (hiddenAt && Date.now() - hiddenAt > 20000) links.forEach((l) => l.restart());
  });
  window.addEventListener('online', () => !otherTab && links.forEach((l) => l.status().ready || l.restart()));
  window.addEventListener('storage', (e) => (e.key === null || e.key === Login.KEY) && otherTab && location.reload());

  // ===== Tela Acesso remoto =====
  const PROBE = {
    ok: ['Login aceito e gateway conectado.', false],
    desligado: ['Login aceito, mas o gateway desta fazenda está sem conexão agora.', false],
    ausente: ['Login aceito, mas nenhum gateway apareceu com este usuário. Confira Mais › Acesso remoto no painel da fazenda.', true],
    senha: ['Usuário ou senha recusados pelo servidor.', true],
    servidor: ['Não foi possível falar com o servidor. Confira o endereço, a porta e a internet.', true],
  };
  let newVersion = false;
  const redraw = () => curName === 'config' && !formOpen && paintConfig();
  const storage = navigator.storage && navigator.storage.persisted ? navigator.storage : null;

  function paintConfig() {
    const farms = Login.list();
    if (!farms.length) return farmForm(null);
    const on_ = Login.active();
    put(`${newVersion ? '<div class="card greenbox"><b>Nova versão pronta.</b> Feche o aplicativo e abra de novo para usar.</div>' : ''}
      <div class="card"><div class="lbl">Conexão</div><div id="cfgState" role="status"></div></div>
      <p class="screen-sub">${ONLY_HERE}</p>
      <div class="sec-hdr"><h2>Controladores</h2></div>
      ${farms.map((f) => `<div class="card form"><div class="sens-hdr"><span class="name">${esc(Login.label(f))}</span><span class="chip gray" data-fstate="${esc(f.id)}"></span></div>
        <div class="sub">${esc(f.usuario)} em ${esc(f.servidor)}${f === on_ ? ' · <b>na tela agora</b>' : ''}</div>
        <div class="btnrow" data-askhere>${f === on_ ? '' : `<button class="btn solid sm" data-use="${esc(f.id)}">Ver</button>`}<button class="btn ghost sm" data-fedit="${esc(f.id)}">Editar</button><button class="btn ghost sm" data-fdel="${esc(f.id)}">Remover</button></div>
      </div>`).join('')}
      <button class="btn dashed" data-fnew>+ Adicionar controlador</button>
      ${Avisos.html()}
      <div class="card form"><h2 class="name">Sair</h2>
        <div class="sub">O login fica legível para quem tiver este aparelho desbloqueado. Se perder o aparelho, troque a senha no gateway.</div>
        <button class="btn dangerline" data-exit>Sair e apagar tudo deste aparelho</button></div>
      ${SITE_PADRAO.versao ? `<div class="sub">Versão ${esc(SITE_PADRAO.versao)}</div>` : ''}`);
    paintStatus();
    Avisos.wire(redraw);
    const find = (id) => farms.find((f) => f.id === id);
    on('[data-use]', (b) => show(b.dataset.use));
    on('[data-fedit]', (b) => farmForm(find(b.dataset.fedit)));
    on('[data-fnew]', () => farmForm(null));
    on('[data-fdel]', (b) => ask(b, `Remover ${Login.label(find(b.dataset.fdel))} deste aparelho? O controlador continua funcionando.`, 'Remover', () => {
      Login.remove(b.dataset.fdel);
      location.reload();
    }));
    on('[data-exit]', (b) => ask(b, 'Apagar todos os controladores e senhas deste aparelho? Para voltar será preciso digitar o login de novo.', 'Sair', async () => {
      links.forEach((l) => l.stop());
      await Avisos.clear().catch(() => {});
      Login.clear();
      location.reload();
    }));
  }

  const KEYS = ['servidor', 'porta', 'caminho', 'usuario', 'tls'];
  const clean = (st) => ({
    ...st, nome: String(st.nome || '').trim(), usuario: String(st.usuario).trim(), servidor: cleanHost(st.servidor), porta: num(st.porta),
    caminho: '/' + String(st.caminho).trim().replace(/^\/+/, ''), tls: !!st.tls,
  });
  // Senha em branco vale a salva, mas nunca para outro servidor ou usuário.
  const passOf = (f, old) => f.senha || (old && KEYS.every((k) => old[k] === f[k]) ? old.senha : '');
  function check(f, old) {
    const e = [];
    if (!/^[a-z0-9_]{3,32}$/.test(f.usuario)) e.push('Usuário: 3 a 32 letras minúsculas, números ou _.');
    if (!passOf(f, old)) e.push('Digite a senha.');
    if (!f.servidor) e.push('Informe o servidor.');
    else if (hostError(f.servidor)) e.push(hostError(f.servidor));
    else if (!f.tls && !(SITE_PADRAO.local && IrrigLink.isPrivate(f.servidor))) e.push('Sem conexão segura, só um servidor da rede local.');
    if (!Number.isInteger(f.porta) || f.porta < 1 || f.porta > 65535) e.push('A porta deve ficar entre 1 e 65535.');
    if (!/^\/[\w./-]*$/.test(f.caminho)) e.push('Caminho inválido. O normal é /mqtt.');
    if (Login.list().some((x) => x !== old && x.usuario === f.usuario && x.servidor === f.servidor)) e.push('Este controlador já está salvo neste aparelho.');
    return e;
  }

  function farmForm(old) {
    const { servidor, porta, caminho, tls } = SITE_PADRAO;
    const st = old ? { ...old, senha: '' } : { nome: '', usuario: '', senha: '', servidor, porta, caminho, tls };
    const first = !Login.list().length;
    let errors = [];
    let result = null;
    let adv = false; // porta, caminho e TLS à vista
    formOpen = !first;
    if (!first) subbar('Acesso remoto', old ? 'Editar controlador' : 'Adicionar controlador', () => nav('config'));
    const draw = () => {
      put(`<p class="screen-sub">${ONLY_HERE}</p>
        ${errBox(errors)}
        <div class="card form">
          ${field('Usuário', 'usuario', st.usuario, RAW + ' maxlength="32"')}
          ${field('Senha', 'senha', '', 'type="password" autocomplete="off" maxlength="64"')}
          ${old ? '<div class="sub">Há uma senha salva. Deixe em branco para mantê-la.</div>' : ''}
          ${field('Nome neste aparelho (opcional)', 'nome', st.nome, 'maxlength="40" placeholder="Ex.: Sítio do norte"')}
        </div>
        <div class="card form"><h2 class="name">Servidor</h2>
          ${field('Servidor (nome ou IP)', 'servidor', st.servidor, RAW + ' inputmode="url"')}
          <details class="adv" data-adv${adv ? ' open' : ''}><summary>Avançado</summary>
            <div class="frow">${field('Porta', 'porta', st.porta, numAttr(1, 65535))}${field('Caminho', 'caminho', st.caminho, RAW)}</div>
            ${SITE_PADRAO.local ? togRow('data-tls', 'Conexão segura (TLS)', st.tls) : ''}
          </details>
        </div>
        <div role="status">${result ? `<div class="card ${result[1] ? 'amberbox' : 'greenbox'}">${result[0]}</div>` : ''}</div>
        <button class="btn outline big" data-test>Testar</button>
        <button class="btn solid big" data-fsave>${first ? 'Entrar' : 'Salvar'}</button>`);
      view.querySelector('[data-f="senha"]').value = st.senha; // fora do HTML
      on('[data-f]', (el) => (st[el.dataset.f] = el.value), 'input');
      on('[data-adv]', (el) => (adv = el.open), 'toggle');
      on('[data-tls]', () => {
        st.tls = !st.tls;
        draw();
      });
      on('[data-test]', async (b) => {
        const f = valid();
        if (!f) return;
        b.textContent = 'Testando…';
        const g = gen;
        const r = await IrrigLink.probe(mqtt, f);
        if (g !== gen) return;
        result = PROBE[r];
        draw();
        view.querySelector('[role="status"]').scrollIntoView({ block: 'center' });
      });
      on('[data-fsave]', async () => {
        const f = valid();
        if (!f) return;
        const same = old && KEYS.every((k) => old[k] === f[k]);
        Login.use(Login.put({ ...f, fazenda: same ? old.fazenda : '', fav: same ? old.fav : {} }));
        if (storage) await Promise.race([storage.persist().catch(() => {}), new Promise((go) => setTimeout(go, 1500))]);
        location.reload();
      });
    };
    const valid = () => {
      const f = clean(st);
      errors = check(f, old);
      result = null;
      if (!errors.length) return { ...f, senha: passOf(f, old) };
      adv = adv || errors.some((x) => /porta|caminho|segura/i.test(x)); // o campo com erro não pode ficar escondido
      draw();
      view.scrollTop = 0;
      return null;
    };
    draw();
    view.scrollTop = 0;
  }

  // ===== Instalação e atualização =====
  if ('serviceWorker' in navigator && window.SITE) {
    navigator.serviceWorker.register('sw.js', { updateViaCache: 'none' }).then((reg) => {
      // Versão que ficou esperando: troca agora, na abertura, antes de a pessoa começar a usar.
      if (reg.waiting && navigator.serviceWorker.controller && performance.now() < 5000) {
        navigator.serviceWorker.addEventListener('controllerchange', () => location.reload(), { once: true });
        return reg.waiting.postMessage('trocar');
      }
      let asked = Date.now();
      // Chegou com o aplicativo em uso: espera a próxima abertura.
      const told = () => {
        if (!reg.waiting || !navigator.serviceWorker.controller || newVersion) return;
        newVersion = true;
        toast('Nova versão pronta. Feche o aplicativo e abra de novo para usar.');
        redraw();
      };
      reg.addEventListener('updatefound', () => {
        const w = reg.installing;
        if (w) w.addEventListener('statechange', () => w.state === 'installed' && told());
      });
      told();
      document.addEventListener('visibilitychange', () => {
        if (document.hidden || Date.now() - asked < 3600000) return;
        asked = Date.now();
        reg.update().catch(() => {});
      });
    }).catch(() => {});
  }

  paintStatus();
  if (!link) nav('config');
})();
