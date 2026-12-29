#!/usr/bin/env bash
# Primeira emissão do certificado. Depois disto o certbot renova sozinho e chama o gancho que recarrega o Mosquitto.
#   sudo irrigacao-emitir.sh [--dry-run]
set -euo pipefail
# shellcheck source=/dev/null
. /etc/irrigacao.env
if [[ $DOMINIO =~ ^[0-9.]+$ ]]; then
    alvo=(--preferred-profile shortlived --ip-address "$DOMINIO") # precisa do certbot 5.4 ou mais novo
else
    alvo=(-d "app.$DOMINIO" -d "mqtt.$DOMINIO")
fi
certbot certonly --cert-name irrigacao --webroot -w /var/www/certbot --non-interactive --agree-tos -m "$EMAIL" "$@" "${alvo[@]}"
