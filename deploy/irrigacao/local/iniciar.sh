#!/usr/bin/env bash
# Sobe o Mosquitto de teste neste PC, com a mesma configuração, permissões e senhas do VPS.
#   ./iniciar.sh ENDERECO CLIENTE      ex.: ./iniciar.sh 192.168.0.10 sitio
# ENDERECO: IP (ou nome) deste PC na rede, o mesmo que vai no campo "servidor" da placa.
# Pode repetir à vontade: certificado e senha existentes são mantidos.
set -euo pipefail
aqui=$(cd "$(dirname "$0")" && pwd)
vps=$(dirname "$aqui")
endereco=${1:-}
cliente=${2:-}
[[ -n $endereco && -n $cliente ]] || { echo "uso: iniciar.sh ENDERECO CLIENTE" >&2; exit 1; }

export CONTEINER=${CONTEINER:-irrigacao-mqtt} IMAGEM=${IMAGEM:-eclipse-mosquitto:2.1.4-alpine}
DADOS=${DADOS:-$aqui/dados}
PORTA_TLS=${PORTA_TLS:-8883}        # aberta à rede local, para a placa
PORTA_WS=${PORTA_WS:-127.0.0.1:9001} # sem TLS: só para o navegador deste PC

docker version >/dev/null 2>&1 || { echo "erro: o Docker não responde; abra o Docker Desktop" >&2; exit 1; }
mkdir -p "$DADOS/mosquitto/certs" "$DADOS/certificado"

if [[ $(cat "$DADOS/endereco" 2>/dev/null) != "$endereco" ]]; then
    "$aqui/certificado.sh" "$endereco" "$DADOS/certificado"
    echo "$endereco" >"$DADOS/endereco"
fi
cp "$DADOS"/certificado/{fullchain,privkey}.pem "$DADOS/mosquitto/certs/"
cp "$vps/permissoes" "$DADOS/mosquitto/"
# Única diferença para o VPS: dentro do contêiner o WebSocket ouve em tudo, e quem o limita a 127.0.0.1 é o Docker.
sed 's/^listener 9001 127\.0\.0\.1$/listener 9001/' "$vps/mosquitto.conf" >"$DADOS/mosquitto/mosquitto.conf"

export SENHAS=$DADOS/mosquitto/senhas
if ! grep -q "^$cliente:" "$SENHAS" 2>/dev/null; then
    CONTEINER="" RECARREGAR=nao "$vps/novo-cliente.sh" "$cliente"
fi

docker rm -f "$CONTEINER" >/dev/null 2>&1 || true
origem=$DADOS/mosquitto
command -v cygpath >/dev/null && origem=$(cygpath -m "$origem")
# Copia para dentro a cada partida: numa pasta do Windows os arquivos apareceriam legíveis por todos.
MSYS_NO_PATHCONV=1 docker run -d --name "$CONTEINER" --restart unless-stopped \
    -p "$PORTA_TLS:8883" -p "$PORTA_WS:9001" -v "$origem:/origem:ro" "$IMAGEM" sh -c '
        mkdir -p /etc/mosquitto && cp -r /origem/. /etc/mosquitto/ &&
        chown -R mosquitto:mosquitto /etc/mosquitto && chmod -R u=rwX,go= /etc/mosquitto &&
        exec mosquitto -c /etc/mosquitto/mosquitto.conf' >/dev/null
sleep 2
if [[ $(docker inspect -f '{{.State.Running}}' "$CONTEINER") != true ]]; then
    docker logs "$CONTEINER" >&2
    exit 1
fi
cat <<FIM
Mosquitto no ar.
  placa (Mais > Acesso remoto): servidor $endereco, porta ${PORTA_TLS##*:}, usuário $cliente
  app neste PC: ws://localhost:${PORTA_WS##*:}/mqtt, usuário $cliente
  autoridade para gravar na placa: $DADOS/certificado/ca.pem
  outra senha: CONTEINER=$CONTEINER SENHAS=$SENHAS $vps/novo-cliente.sh $cliente --trocar
FIM
