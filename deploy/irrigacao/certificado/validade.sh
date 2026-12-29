#!/usr/bin/env bash
# Avisa quando o certificado em uso está perto de vencer. Olha o que o Mosquitto e o nginx servem, não o arquivo:
# assim uma recarga que falhou também aparece. Roda todo dia pelo cron. Sai com 1 se houver alerta.
set -uo pipefail
# shellcheck source=/dev/null
[[ -f /etc/irrigacao.env ]] && . /etc/irrigacao.env
DIAS=${ALERTA_DIAS:-15}
PORTAS=${PORTAS:-8883 443}
nome=${DOMINIO:-localhost}
[[ $nome =~ ^[0-9.]+$ || $nome == localhost ]] || nome=mqtt.$nome

alerta() {
    echo "ALERTA: $1" >&2
    command -v logger >/dev/null && logger -t irrigacao-certificado -p daemon.err -- "$1"
    [[ -z ${ALERTA_URL:-} ]] || curl -fsS -m 20 --data-raw "$1" "$ALERTA_URL" >/dev/null || echo "não consegui enviar o alerta" >&2
}

falhas=0
for porta in $PORTAS; do
    cert=$(timeout 20 openssl s_client -connect "127.0.0.1:$porta" -servername "$nome" </dev/null 2>/dev/null | openssl x509 2>/dev/null)
    if [[ -z $cert ]]; then
        alerta "porta $porta de $nome não responde com certificado"
        falhas=1
        continue
    fi
    fim=$(date -d "$(openssl x509 -noout -enddate <<<"$cert" | cut -d= -f2)" +%s)
    inicio=$(date -d "$(openssl x509 -noout -startdate <<<"$cert" | cut -d= -f2)" +%s)
    resta=$((fim - $(date +%s)))
    limite=$((DIAS * 86400))
    # Certificado curto (IP: 6 dias; 45 dias): 15 dias seria alerta permanente. Vale um quarto da vida dele.
    ((fim - inicio < 60 * 86400 && limite > (fim - inicio) / 4)) && limite=$(((fim - inicio) / 4))
    if ((resta < limite)); then
        alerta "certificado da porta $porta de $nome vence em $((resta / 86400)) dias e não foi renovado"
        falhas=1
    fi
done
exit $falhas
