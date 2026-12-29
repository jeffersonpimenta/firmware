// Tela Acesso remoto do painel local. Dois erros aqui custam caro: a senha aparecer na tela, e a tela deixar trocar o
// servidor sem pedir a senha de novo (o gateway descarta a guardada e o acesso remoto cai sem explicação).
const fs = require('fs');
const appCode = fs.readFileSync('../gateway/app.js', 'utf-8');
const nodeCode = fs.readFileSync('../node/app.js', 'utf-8');

const elStub = () => ({
  addEventListener() {}, removeEventListener() {}, classList: { add() {}, remove() {}, toggle() { return false; } },
  querySelectorAll() { return []; }, querySelector() { return null; }, setAttribute() {}, focus() {}, textContent: '', dataset: {},
  set innerHTML(h) { this.html = h; global.html = h; }, get innerHTML() { return this.html || ''; },
});
global.document = { getElementById: elStub, querySelectorAll: () => [], addEventListener() {}, body: elStub() };
global.abortGets = () => {};
global.getJson = () => Promise.resolve([]);
global.window = {};
global.location = { search: '' };
global.L = {};
eval(appCode + `
let form = null;
openForm = (o) => (form = o);
Object.assign(global.L, { hostError, cleanHost, paintRemoto, ORIGENS_LABEL, ACOES_LABEL, form: (r) => { remotoForm(r); return form; } });`);

let fail = 0;
const t = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); fail++; } };

// ---- Servidor: nome ou IPv4, as mesmas regras de MqttConfig::validHost() ----
['mqtt.fazenda.com.br', 'servidor', '192.168.0.10', '0.0.0.0', '255.255.255.255', 'a-b.c'].forEach((h) => t(!L.hostError(h), 'aceita ' + h));
['256.1.1.1', '1.2.3', '1.2.3.4.5', '1..2.3', '1.2.3.'].forEach((h) => t(/IP inválido/.test(L.hostError(h)), 'IPv4 malformado: ' + h));
['::1', '[fe80::1]', '2001:db8::1'].forEach((h) => t(/IPv6/.test(L.hostError(h)), 'IPv6 recusado: ' + h));
t(/porta tem um campo/.test(L.hostError('mqtt.a.com:8883')), 'porta colada: diz o que tirar');
['', '-a', '.a', 'a b', 'a_b', 'a'.repeat(64)].forEach((h) => t(L.hostError(h), 'recusa ' + JSON.stringify(h)));
t(L.cleanHost(' https://mqtt.a.com/ ') === 'mqtt.a.com' && L.cleanHost('wss://10.0.0.1/mqtt') === '10.0.0.1', 'endereço colado inteiro é limpo');

// ---- Tela ----
const cfg = { ativo: true, servidor: 'mqtt.a.com', porta: 8883, usuario: 'sitio', temSenha: true, estado: 'conectado', haS: 10900 };
const screen = (over) => { L.paintRemoto({ ...cfg, ...over }); return global.html; };
t(/Conectado há 3 h/.test(screen()), 'conectado há 3 h');
t(/Senha<\/span><span class="v">salva/.test(screen()) && /nenhuma/.test(screen({ temSenha: false })), 'diz se há senha salva');
for (const [e, txt] of [['desligado', 'Desligado'], ['sem_wifi', 'Sem Wi-Fi'], ['sem_hora', 'Sem hora certa'], ['conectando', 'Conectando'], ['senha_recusada', 'Senha recusada'],
  ['servidor_ausente', 'Servidor não encontrado'], ['certificado_invalido', 'Certificado inválido'], ['conexao_perdida', 'Conexão perdida'], ['sem_memoria', 'pouca memória']])
  t(screen({ estado: e }).includes(txt) && !/ há \d/.test(screen({ estado: e })), 'estado ' + e);
t(/desconhecido/.test(screen({ estado: 'x' })), 'estado novo não quebra a tela');
t(!screen({ servidor: '<img>', usuario: '<img>' }).includes('<img>'), 'escapa');

// ---- Formulário ----
const form = L.form(cfg);
const st = (over) => ({ ...form.st, ...over });
t(form.st.senha === '' && !/value="[^"]*segredo/.test(form.html(form.st)) && /type="password"/.test(form.html(form.st)), 'senha nasce em branco');
t(/Há uma senha salva/.test(form.html(form.st)) && form.check(st()).length === 0, 'nada mudou: mantém a senha');
t(!('senha' in form.save(st())[1]), 'sem senha digitada, o campo não vai');
for (const c of [{ servidor: 'b.com' }, { porta: '1883' }, { usuario: 'outro' }]) {
  t(form.check(st(c)).includes('Digite a senha.') && /Digite a senha de novo/.test(form.html(st(c))), 'mudou ' + Object.keys(c) + ': exige a senha');
  t(form.check(st({ ...c, senha: 'x' })).length === 0, 'mudou ' + Object.keys(c) + ' com senha: aceita');
}
t(form.check(st({ servidor: 'https://mqtt.a.com/' })).length === 0, 'mesmo servidor com https:// não conta como mudança');
t(form.save(st({ porta: '8884', senha: 's' }))[1].porta === 8884, 'porta vai como número');
t(form.check(st({ usuario: 'Sítio' })).length > 0 && form.check(st({ porta: '0' })).length > 0, 'usuário e porta inválidos');
t(L.form({ ativo: false, servidor: '', porta: 8883, usuario: '', temSenha: false }).check({ ativo: false, servidor: '', porta: 8883, usuario: '', senha: '' }).length === 0, 'desligado pode ficar em branco');

// ---- Rótulos de auditoria (AuditLog.h) ----
t(L.ORIGENS_LABEL[13] === 'App' && L.ACOES_LABEL[19] === 'Acesso remoto pausado (pouca memória)' && L.ACOES_LABEL.length === 20, 'rótulos 13 e 19 no gateway');
const nodeLabels = new Function(nodeCode.slice(nodeCode.indexOf('const ORIGENS'), nodeCode.indexOf('const RESULTADOS')) + 'return [ORIGENS, ACOES];')();
t(nodeLabels[0][13] === 'App' && nodeLabels[1][19] === L.ACOES_LABEL[19] && nodeLabels[1][18] === L.ACOES_LABEL[18], 'rótulos 13, 18 e 19 no portal');

if (fail) { console.error(`\n${fail} verificação(ões) falharam`); process.exit(1); }
console.log('OK: acesso remoto');
process.exit(0);
