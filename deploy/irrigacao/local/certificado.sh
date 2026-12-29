#!/usr/bin/env bash
# Certificado próprio para teste: uma autoridade (ca.pem, vale 10 anos) e o certificado do servidor assinado por ela.
#   certificado.sh ENDERECO PASTA      ENDERECO = IPv4 ou nome do PC na rede
# Repetir com outro endereço troca só o certificado do servidor: quem já confia na ca.pem não precisa mudar nada.
set -euo pipefail
umask 077
endereco=${1:-}
pasta=${2:-}
octeto='(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])'
if [[ $endereco =~ ^($octeto\.){3}$octeto$ ]]; then
    san="IP:$endereco"
elif [[ $endereco =~ ^[A-Za-z0-9]([A-Za-z0-9.-]*[A-Za-z0-9])?$ && $endereco =~ [A-Za-z] && $endereco != *..* && ${#endereco} -le 63 ]]; then
    san="DNS:$endereco"
else
    echo "erro: endereço inválido: '$endereco' (IPv4 ou nome)" >&2
    exit 1
fi
[[ -n $pasta ]] || { echo "uso: certificado.sh ENDERECO PASTA" >&2; exit 1; }
mkdir -p "$pasta"
cd "$pasta"

# Tudo em arquivo de configuração: no Git Bash, "-subj /CN=..." viraria um caminho do Windows.
cat >openssl.cnf <<FIM
[req]
prompt = no
distinguished_name = nome
[nome]
CN = \${ENV::CN}
[autoridade]
basicConstraints = critical,CA:TRUE,pathlen:0
keyUsage = critical,keyCertSign,cRLSign
subjectKeyIdentifier = hash
[servidor]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
subjectAltName = $san,DNS:localhost,IP:127.0.0.1
FIM
export CN
if [[ ! -s ca.pem || ! -s ca-chave.pem ]]; then
    CN="Irrigacao teste local"
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -sha256 -days 3650 \
        -config openssl.cnf -extensions autoridade -keyout ca-chave.pem -out ca.pem 2>/dev/null
fi
CN=$endereco
openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -sha256 -config openssl.cnf \
    -keyout privkey.pem -out pedido.pem 2>/dev/null
openssl x509 -req -in pedido.pem -CA ca.pem -CAkey ca-chave.pem -CAcreateserial -days 825 -sha256 \
    -extfile openssl.cnf -extensions servidor -out servidor.pem 2>/dev/null
cat servidor.pem ca.pem >fullchain.pem
rm -f pedido.pem servidor.pem
openssl verify -CAfile ca.pem fullchain.pem >/dev/null
echo "certificado para $san"
