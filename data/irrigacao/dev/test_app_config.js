// O Acesso remoto do aplicativo vale só para o aparelho. Se Salvar, Testar, Remover ou Sair mandassem qualquer coisa ao
// gateway, trocar o servidor num celular mudaria (ou cortaria) o acesso remoto da fazenda inteira.
const { boot, farm, stored, settle } = require('./app_env.js');

let fail = 0;
const t = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); fail++; } };
async function run() {
  // ----- Primeira abertura -----
  let e = boot({});
  await settle();
  t(/value="mqtt\.padrao\.com"/.test(e.view.html) && /value="443"/.test(e.view.html) && /value="\/mqtt"/.test(e.view.html), 'padrões do site preenchidos');
  t(!/Entre na sua fazenda|Instalar no aparelho/.test(e.view.html), 'login sem os cartões de entrada e de instalação');
  const adv = /<details[^>]*>([\s\S]*?)<\/details>/.exec(e.view.html);
  t(adv && !/ open/.test(adv[0].slice(0, 40)) && /data-f="porta"/.test(adv[1]) && /data-f="caminho"/.test(adv[1]) && !/data-f="servidor"/.test(adv[1]), 'porta e caminho atrás de Avançado, fechado');
  e.type('usuario', 'sitio');
  e.type('senha', 'a"b<c');
  await e.tap('test');
  t(e.probes.length === 1 && e.probes[0].senha === 'a"b<c', 'Testar usa o que foi digitado');
  t(!e.view.html.includes('a"b<c') && !e.view.html.includes('a&quot;b'), 'senha não vai para o HTML');
  t(!e.saved().fazendas, 'Testar não grava');
  await e.tap('fsave');
  t(e.saved().fazendas[0].usuario === 'sitio' && e.saved().fazendas[0].servidor === 'mqtt.padrao.com' && e.reloads === 1, 'Entrar grava no aparelho');
  t(e.calls.length === 0, 'nenhum pedido ao gateway');

  // ----- Com fazenda salva -----
  e = boot(stored([farm(), farm({ id: '00000002', nome: '<img src=x>', usuario: 'outro' })]));
  await settle();
  e.js("nav('config')");
  t(/data-fedit/.test(e.view.html) && !e.view.html.includes('<img'), 'lista: nome escapado');
  t(!/data-exit|Ligar avisos|vale só para este/.test(e.view.html), 'lista sem os cartões de avisos e de sair');
  e.calls.length = 0; // a tela inicial faz as leituras dela
  await e.tap('fedit');
  t(/value="mqtt\.meu\.com"/.test(e.view.html) && !/padrao/.test(e.view.html), 'login salvo prevalece sobre os padrões');
  t(!e.view.html.includes('segredo'), 'senha salva não aparece');
  e.type('nome', 'Outro nome');
  await e.tap('fsave');
  t(e.saved().fazendas[0].senha === 'segredo' && e.saved().fazendas[0].nome === 'Outro nome', 'senha em branco mantém a salva');
  e.js("nav('config')");
  await e.tap('fedit');
  e.type('servidor', 'wss://192.168.0.300:443/mqtt');
  await e.tap('fsave');
  t(/tire o &quot;:&quot;|tire o ":"/.test(e.view.html), 'porta colada no servidor: diz o que tirar');
  e.type('servidor', '192.168.0.300');
  await e.tap('fsave');
  t(/IP inválido/.test(e.view.html), 'IPv4 malformado recusado');
  e.type('servidor', 'https://203.0.113.7/');
  await e.tap('fsave');
  t(/Digite a senha/.test(e.view.html) && e.saved().fazendas[0].servidor === 'mqtt.meu.com', 'outro servidor exige a senha de novo');
  e.type('senha', 'nova');
  await e.tap('test');
  await e.tap('fsave');
  t(e.saved().fazendas[0].servidor === '203.0.113.7' && e.saved().fazendas[0].senha === 'nova', 'IP limpo e gravado');
  e.js("nav('config')");
  await e.tap('use');
  await e.tap('fdel');
  await e.confirm();
  t(e.saved().fazendas.length === 1 && e.stops === 1, 'Remover tira do aparelho e desconecta só aquele');
  e.js("nav('config')");
  await e.tap('fdel');
  await e.confirm();
  t(Object.keys(e.store).length === 0, 'Remover o último apaga tudo do aparelho');
  t(e.calls.filter((c) => c !== 'GET /overview').length === 0, 'Salvar, Testar, Ver e Remover não falam com o gateway: ' + e.calls);

  // ----- A tela do gateway não se confunde com a do aplicativo -----
  e = boot(stored([farm()]));
  await settle();
  e.calls.length = 0;
  for (const s of ['wifi', 'sistema']) {
    e.js(`nav('${s}')`);
    await settle();
    t(/Disponível só no painel da fazenda/.test(e.view.html) && !/<input|<button/.test(e.view.html), s + ': só o aviso, sem campos');
  }
  t(e.calls.length === 0, 'telas locais não pedem nada');
  t(e.js("MENU.filter(([k]) => SCREENS[k].sub === 'Acesso remoto').length") === 1, 'um só Acesso remoto no menu, o do aparelho');

  // ----- Erro num campo escondido -----
  e.js("nav('config')");
  await e.tap('fedit');
  e.type('porta', '0');
  await e.tap('fsave');
  t(/<details[^>]* open>/.test(e.view.html), 'erro na porta abre o Avançado');

  // ----- Várias fazendas -----
  e = boot(stored([farm({ nome: '', fazenda: 'Gateway' }), farm({ id: '00000002', nome: '', fazenda: 'Gateway', usuario: 'outro' })]));
  await settle();
  t(e.made.length === 2 && e.made[0].cid !== e.made[1].cid && e.made.every((m) => /^[0-9a-f]{16}$/.test(m.cid)), 'uma ligação por fazenda, com identificadores diferentes');
  t(e.js('Login.label(Login.list()[1])') === 'Gateway (outro)', 'nomes iguais: o usuário desempata');
  e.js('window.onLinkChange')('00000002');
  const pick = e.ctx.document.getElementById('farmPick');
  t((pick.innerHTML.match(/<option/g) || []).length === 2 && pick.value === '00000001', 'seletor no alto com a fazenda da tela');
  e.js("nav('config')");
  await e.tap('use="00000002"');
  t(e.saved().ativa === '00000002' && e.reloads === 1, 'Ver troca a fazenda mostrada');

  // ----- Aviso tocado com o aplicativo fechado -----
  e = boot(stored([farm(), farm({ id: '00000002', usuario: 'outro' })]), {}, { location: { search: '?fazenda=00000002', pathname: '/', reload() {} } });
  t(e.saved().ativa === '00000002', 'abre na fazenda do aviso');
  e = boot(stored([farm()]), {}, { location: { search: '?fazenda=0000000f', pathname: '/', reload() {} } });
  t(e.js('Login.active().id') === '00000001', 'fazenda que não está salva é ignorada');
}
run().catch((x) => { console.error(x); fail++; }).then(() => {
  if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
  console.log('OK: configuração do aplicativo');
  process.exit(0);
});
