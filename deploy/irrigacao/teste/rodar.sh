#!/usr/bin/env bash
# Sobe um Mosquitto à parte com a configuração desta pasta, testa login e separação entre fazendas e apaga tudo.
#   ./rodar.sh          precisa de Docker e Python 3
set -euo pipefail
aqui=$(cd "$(dirname "$0")" && pwd)
vps=$(dirname "$aqui")
export IMAGEM=${IMAGEM:-eclipse-mosquitto:2.1.4-alpine}
nome=mqtt-sep-test
tmp=$(mktemp -d)
limpar() {
    docker rm -f "$nome" >/dev/null 2>&1 || true
    rm -rf -- "${tmp:?}"
}
trap limpar EXIT
export DADOS=$tmp/dados SENHAS=$tmp/dados/mosquitto/senhas
mkdir -p "$DADOS/mosquitto"
senha_de() { sed -n 's/^senha: //p'; }

echo "== script de clientes"
for ruim in 'a/b' 'sitio+' 'sitio#' '+' '#' 'a+b#c/d' 'ab' 'Sitio' 'sítio' 'a b' 'a:b' $'abc\ndef' '' "$(printf 'x%.0s' {1..33})"; do
    if RECARREGAR=nao "$vps/novo-cliente.sh" "$ruim" >/dev/null 2>&1; then
        echo "FALHA aceitou o nome '$ruim'"
        exit 1
    fi
done
[[ ! -s $SENHAS ]] || { echo "FALHA nome recusado deixou rastro"; exit 1; }
SENHA_A=$(RECARREGAR=nao "$vps/novo-cliente.sh" sitio_a 2>/dev/null | senha_de)
SENHA_VELHA=$(RECARREGAR=nao "$vps/novo-cliente.sh" sitio_b 2>/dev/null | senha_de)
if RECARREGAR=nao "$vps/novo-cliente.sh" sitio_b >/dev/null 2>&1; then echo "FALHA sobrescreveu sem --trocar"; exit 1; fi
for ruim in 'curta' 'tem espaco aqui' 'dois:pontos:aqui' 'aspas"duplas"aqui' 'barra\invertida' 'senhaçcomacento' 'sitio_b-2026-senha' '' \
    "$(printf 'x%.0s' {1..65})"; do
    if printf '%s\n' "$ruim" | RECARREGAR=nao "$vps/novo-cliente.sh" sitio_b --trocar --senha >/dev/null 2>&1; then
        echo "FALHA aceitou a senha '$ruim'"
        exit 1
    fi
done
# Escolhida por quem administra, com os símbolos permitidos: os testes de login abaixo usam esta.
SENHA_B="!#\$%&'()*+,-./;<=>?@[]^_\`{|}~aZ9"
printf '%s\n' "$SENHA_B" | RECARREGAR=nao "$vps/novo-cliente.sh" sitio_b --trocar --senha >/dev/null 2>&1
[[ $(wc -l <"$SENHAS") == 2 ]] || { echo "FALHA arquivo de senhas"; exit 1; }
if grep -qF -e "$SENHA_A" -e "$SENHA_B" "$SENHAS"; then echo "FALHA senha em texto claro"; exit 1; fi
echo "ok    nomes inválidos barrados, senhas cifradas"
cliente() { RECARREGAR=nao "$vps/novo-cliente.sh" "$@" >/dev/null 2>&1; }
antes=$(sort "$SENHAS")
cliente sitio_b --reativar && { echo "FALHA reativou quem está ativo"; exit 1; }
cliente sitio_x --desativar && { echo "FALHA desativou quem não existe"; exit 1; }
for op in --apagar "--desativar --senha" "--senha --trocar" "--senha --senha"; do
    # shellcheck disable=SC2086
    cliente sitio_b $op </dev/null && { echo "FALHA aceitou $op"; exit 1; }
done
cliente sitio_b --desativar
if grep -q '^sitio_b:' "$SENHAS"; then echo "FALHA continua ativo"; exit 1; fi
cliente sitio_b && { echo "FALHA recriou por cima do desativado"; exit 1; }
cliente sitio_b --trocar && { echo "FALHA trocou a senha do desativado"; exit 1; }
cliente sitio_b --reativar
[[ $(sort "$SENHAS") == "$antes" ]] || { echo "FALHA desativar e reativar mudou o arquivo"; exit 1; }
cliente sitio_c --senha <<<'uma-senha-escolhida'
cliente sitio_c --remover
cliente sitio_c
cliente sitio_c --desativar
cliente sitio_c --remover
[[ $(sort "$SENHAS") == "$antes" ]] || { echo "FALHA remover deixou rastro ou apagou outro"; exit 1; }
echo "ok    desativar, reativar e remover"
sed -n 's/^sitio_a:/+:/p' "$SENHAS" >>"$SENHAS" # usuário "+" que o script nunca criaria

echo "== servidor"
CONTEINER=$nome PORTA_TLS=127.0.0.1:18883 PORTA_WS=127.0.0.1:19001 "$vps/local/iniciar.sh" 127.0.0.1 sitio_a >/dev/null
docker exec "$nome" mosquitto -h 2>/dev/null | head -1 || true
docker logs "$nome" 2>&1 | grep -iE 'warn|error|deprecat' || echo "sem avisos na partida"

echo "== clientes"
py=python3
"$py" -c '' 2>/dev/null || py=python # no Windows, python3 pode ser só o atalho da loja
"$py" -m venv "$tmp/venv"
bin=$tmp/venv/bin
[[ -d $bin ]] || bin=$tmp/venv/Scripts
"$bin/python" -m pip -q install --disable-pip-version-check paho-mqtt==2.1.0
ca=$DADOS/certificado/ca.pem
if command -v cygpath >/dev/null; then ca=$(cygpath -m "$ca"); fi
fim=0
PYTHONIOENCODING=utf-8 PORTA_TLS=18883 PORTA_WS=19001 CA=$ca SENHA_A=$SENHA_A SENHA_B=$SENHA_B SENHA_VELHA=$SENHA_VELHA \
    "$bin/python" "$aqui/separacao.py" || fim=$?

echo "== cliente desativado e reativado, no servidor"
for acao in --desativar --reativar; do
    CONTEINER=$nome "$vps/novo-cliente.sh" sitio_b "$acao" >/dev/null
    sleep 2
    PYTHONIOENCODING=utf-8 PORTA_TLS=18883 PORTA_WS=19001 CA=$ca SENHA_A=$SENHA_A SENHA_B=$SENHA_B SENHA_VELHA=$SENHA_VELHA \
        "$bin/python" "$aqui/separacao.py" "$acao" || fim=$?
done

echo "== registro de uma senha errada (é o que o fail2ban lê)"
docker logs "$nome" 2>&1 | grep -i 'not authori' | head -2 || echo "FALHA nenhuma linha"
exit $fim
