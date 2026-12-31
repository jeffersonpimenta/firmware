#!/usr/bin/env bash
# Lê o .env, monta em saida/ a árvore de arquivos do VPS com o aplicativo dentro e empacota em pacote.tar.gz.
# Roda neste repositório, no PC (Git Bash no Windows). Precisa de Python 3.
set -euo pipefail
cd "$(dirname "$0")"
[[ -f .env ]] || { echo "erro: copie .env.example para .env e ajuste" >&2; exit 1; }
# shellcheck source=/dev/null
. ./.env
D=${DOMINIO:-}
octeto='(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])'
if [[ $D =~ ^($octeto\.){3}$octeto$ ]]; then
    nomes=$D # um IP não tem subdomínios: o app e o /mqtt ficam no mesmo endereço
    mqtt=$D
    recusa="" app=" default_server" # num IP o navegador não manda nome: a recusa por nome barraria todos
elif [[ $D =~ ^([a-z0-9]([a-z0-9-]*[a-z0-9])?\.)+[a-z][a-z0-9-]*[a-z0-9]$ ]]; then
    nomes="app.$D mqtt.$D"
    mqtt=mqtt.$D
    recusa=" default_server" app=""
else
    echo "erro: DOMINIO inválido: '$D' (domínio em minúsculas ou IPv4, sem https://)" >&2
    exit 1
fi

rm -rf saida
mkdir -p saida/etc/{mosquitto,nginx/conf.d,fail2ban/filter.d,fail2ban/jail.d,letsencrypt/renewal-hooks/deploy,cron.d,systemd/system/mosquitto.service.d} \
    saida/usr/local/sbin saida/var/www
modelo() { sed -e "s/@NOMES@/$nomes/g" -e "s/@PADRAO_RECUSA@/$recusa/g" -e "s/@PADRAO_APP@/$app/g" "$1"; }
modelo nginx/http.conf.modelo >saida/etc/nginx/conf.d/irrigacao-http.conf
# Só entra depois de emitido o certificado: sem ele o nginx não sobe.
modelo nginx/https.conf.modelo >saida/etc/nginx/conf.d/irrigacao-https.conf.depois
cp mosquitto.conf permissoes saida/etc/mosquitto/
cp limites.nft saida/etc/irrigacao-limites.nft
cp mosquitto.service.conf saida/etc/systemd/system/mosquitto.service.d/irrigacao.conf
cp fail2ban/filtro.conf saida/etc/fail2ban/filter.d/mosquitto-irrigacao.conf
cp fail2ban/regras.conf saida/etc/fail2ban/jail.d/irrigacao.conf
cp certificado/recarregar.sh saida/etc/letsencrypt/renewal-hooks/deploy/irrigacao.sh
cp novo-cliente.sh saida/usr/local/sbin/novo-cliente.sh
cp certificado/emitir.sh saida/usr/local/sbin/irrigacao-emitir.sh
cp certificado/validade.sh saida/usr/local/sbin/irrigacao-validade.sh
cp certificado/cron saida/etc/cron.d/irrigacao
printf 'DOMINIO=%q\nEMAIL=%q\nALERTA_URL=%q\n' "$D" "${EMAIL:-}" "${ALERTA_URL:-}" >saida/etc/irrigacao.env

py=python3
"$py" -c '' 2>/dev/null || py=python # no Windows, python3 pode ser só o atalho da loja
# O ambiente vale mais que o data/irrigacao/app/.env, que pode estar em modo de teste local.
# MSYS2_ENV_CONV_EXCL: sem ele o Git Bash troca /mqtt por um caminho do Windows.
MSYS2_ENV_CONV_EXCL='IRRIG_MQTT_CAMINHO' PYTHONIOENCODING=utf-8 IRRIG_MQTT_SERVIDOR=$mqtt IRRIG_MQTT_PORTA=443 IRRIG_MQTT_CAMINHO=/mqtt IRRIG_MQTT_TLS=sim \
    "$py" ../../bin/build_irrigation_app.py --saida saida/var/www/irrigacao

# Dono e permissões vão no pacote, porque o Windows não os guarda. Só arquivos: uma pasta no pacote mudaria a do VPS.
cd saida
rm -f ../pacote.tar ../pacote.tar.gz
juntar() { tar --owner=0 --group=0 --numeric-owner --mode="$1" -rf ../pacote.tar --null -T -; }
find . -type f ! -name '*.sh' ! -name irrigacao.env -print0 | juntar 644
find . -type f -name '*.sh' -print0 | juntar 755
find . -type f -name irrigacao.env -print0 | juntar 600
gzip -9 ../pacote.tar
echo "pronto: pacote.tar.gz para $nomes"
