#!/usr/bin/env bash
# Cria o login de uma fazenda ou, com --trocar, sorteia outra senha para ela.
#   sudo novo-cliente.sh NOME [--trocar]
# A senha é sorteada aqui e aparece uma vez na tela: não passa por argumento de programa nem pelo histórico.
set -euo pipefail
umask 077
export LC_ALL=C # sem isto [a-z] aceita letras com acento em alguns idiomas

SENHAS=${SENHAS:-/etc/mosquitto/senhas}
CONTEINER=${CONTEINER:-} # teste local: nome do contêiner do Mosquitto
IMAGEM=${IMAGEM:-eclipse-mosquitto:2}

erro() {
    echo "erro: $*" >&2
    exit 1
}

nome=${1:-}
trocar=${2:-}
[[ $# -le 2 && ( -z $trocar || $trocar == --trocar ) ]] || erro "uso: novo-cliente.sh NOME [--trocar]"
# O nome vira parte do tópico: + # / dariam acesso a outra fazenda.
[[ $nome =~ ^[a-z0-9_]{3,32}$ ]] || erro "nome inválido: 3 a 32 caracteres, só a-z, 0-9 e _"
pasta=$(dirname "$SENHAS")
[[ -d $pasta ]] || erro "pasta $pasta não existe"
[[ -e $SENHAS ]] || : >"$SENHAS"
if grep -q "^$nome:" "$SENHAS"; then
    [[ $trocar == --trocar ]] || erro "o cliente $nome já existe (use --trocar para sortear outra senha)"
elif [[ $trocar == --trocar ]]; then
    erro "o cliente $nome não existe"
fi

novo=$(mktemp "$pasta/.senhas.XXXXXX")
claro=$(mktemp)
trap 'rm -f -- "$novo" "$claro"' EXIT

senha=$(openssl rand -base64 18)
[[ ${#senha} -ge 20 ]] || erro "não consegui sortear a senha"

# printf é interno do bash e o -U lê do arquivo: nada aparece em `ps`.
if command -v mosquitto_passwd >/dev/null; then
    printf '%s:%s\n' "$nome" "$senha" >"$claro"
    mosquitto_passwd -U "$claro" >/dev/null
    linha=$(<"$claro")
else
    # shellcheck disable=SC2016
    linha=$(printf '%s:%s\n' "$nome" "$senha" | MSYS_NO_PATHCONV=1 docker run --rm -i --entrypoint sh "$IMAGEM" -c \
        'umask 077; cat >/tmp/p && mosquitto_passwd -U /tmp/p >/dev/null && cat /tmp/p')
fi
[[ $linha == "$nome:\$"* && $linha != *"$senha"* && $linha != *$'\n'* ]] || erro "mosquitto_passwd não cifrou a senha"

{
    grep -v "^$nome:" "$SENHAS" || true
    printf '%s\n' "$linha"
} >"$novo"
if [[ $(id -u) == 0 ]] && id mosquitto >/dev/null 2>&1; then
    chown mosquitto:mosquitto "$novo"
fi
mv -f -- "$novo" "$SENHAS"

if [[ ${RECARREGAR:-} == nao ]]; then
    :
elif [[ -n $CONTEINER ]]; then
    if docker container inspect "$CONTEINER" >/dev/null 2>&1; then
        docker restart "$CONTEINER" >/dev/null
    fi
else
    systemctl reload mosquitto # derruba na hora quem está com a senha antiga, e só ele
fi

echo "usuario: $nome"
echo "senha: $senha"
echo "Anote agora: ela não pode ser lida de novo." >&2
