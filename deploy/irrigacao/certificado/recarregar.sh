#!/usr/bin/env bash
# Gancho do certbot (renewal-hooks/deploy): entrega o certificado novo ao Mosquitto, que não lê /etc/letsencrypt.
set -euo pipefail
origem=/etc/letsencrypt/live/irrigacao
[[ ${RENEWED_LINEAGE:-$origem} == "$origem" ]] || exit 0
destino=/etc/mosquitto/certs
install -d -o mosquitto -g mosquitto -m 700 "$destino"
# Grava ao lado e troca pelo nome: o Mosquitto nunca lê um arquivo pela metade.
for f in fullchain privkey; do
    install -o mosquitto -g mosquitto -m 600 "$origem/$f.pem" "$destino/$f.novo"
done
for f in fullchain privkey; do
    mv -f "$destino/$f.novo" "$destino/$f.pem"
done
if systemctl is-active --quiet mosquitto; then systemctl reload mosquitto; fi
if systemctl is-active --quiet nginx; then systemctl reload nginx; fi
