#!/usr/bin/env bash
# Cria o login de uma fazenda ou muda um que já existe.
#   sudo novo-cliente.sh NOME                cria
#   sudo novo-cliente.sh NOME --trocar       sorteia outra senha
#   sudo novo-cliente.sh NOME --desativar    bloqueia e guarda a senha
#   sudo novo-cliente.sh NOME --reativar     volta a aceitar a mesma senha
#   sudo novo-cliente.sh NOME --remover      apaga o login
# Ao criar ou trocar, acrescente --senha para digitar a sua em vez de sortear.
# A senha sorteada aparece uma vez na tela. Nenhuma passa por argumento de programa nem pelo histórico.
set -euo pipefail
umask 077
export LC_ALL=C # sem isto [a-z] aceita letras com acento em alguns idiomas

SENHAS=${SENHAS:-/etc/mosquitto/senhas}
CONTEINER=${CONTEINER:-} # teste local: nome do contêiner do Mosquitto
IMAGEM=${IMAGEM:-eclipse-mosquitto:2.1.4-alpine}

erro() {
    echo "erro: $*" >&2
    exit 1
}

nome=${1:-}
acao=${2:-}
propria=${3:-}
[[ $acao != --senha ]] || { acao="" propria=--senha$propria; }
[[ $# -le 3 && $acao$propria =~ ^((--trocar)?(--senha)?|--desativar|--reativar|--remover)$ ]] ||
    erro "uso: novo-cliente.sh NOME [--senha | --trocar [--senha] | --desativar | --reativar | --remover]"
# O nome vira parte do tópico: + # / dariam acesso a outra fazenda.
[[ $nome =~ ^[a-z0-9_]{3,32}$ ]] || erro "nome inválido: 3 a 32 caracteres, só a-z, 0-9 e _"
pasta=$(dirname "$SENHAS")
[[ -d $pasta ]] || erro "pasta $pasta não existe"
[[ -e $SENHAS ]] || : >"$SENHAS"
inativo="#desativado:$nome:" # o Mosquitto ignora linhas que começam com #
if grep -q "^$nome:" "$SENHAS"; then
    [[ -n $acao ]] || erro "o cliente $nome já existe (use --trocar para sortear outra senha)"
    [[ $acao != --reativar ]] || erro "o cliente $nome já está ativo"
elif grep -q "^$inativo" "$SENHAS"; then
    [[ $acao == --reativar || $acao == --remover ]] || erro "o cliente $nome está desativado (use --reativar ou --remover)"
elif [[ -n $acao ]]; then
    erro "o cliente $nome não existe"
fi

novo=$(mktemp "$pasta/.senhas.XXXXXX")
claro=$(mktemp)
trap 'rm -f -- "$novo" "$claro"' EXIT

# Troca o arquivo de uma vez pelo que está em $novo e avisa o Mosquitto.
gravar() {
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
        systemctl reload mosquitto # derruba na hora quem perdeu o acesso, e só ele
    fi
}

case $acao in
--desativar) sed "s/^$nome:/$inativo/" "$SENHAS" >"$novo" ;;
--reativar) sed "s/^$inativo/$nome:/" "$SENHAS" >"$novo" ;;
--remover) sed -e "/^$nome:/d" -e "/^$inativo/d" "$SENHAS" >"$novo" ;;
esac
if [[ -n $acao && $acao != --trocar ]]; then
    gravar
    case $acao in
    --desativar) echo "$nome desativado" ;;
    --reativar) echo "$nome reativado, com a mesma senha" ;;
    --remover) echo "$nome removido" ;;
    esac
    exit 0
fi

if [[ -n $propria ]]; then
    [[ ! -t 0 ]] || echo "12 a 64 caracteres, sem espaço, acento, aspas duplas, dois-pontos ou barra invertida." >&2
    IFS= read -rsp "Senha: " senha || true
    if [[ -t 0 ]]; then
        IFS= read -rsp $'\nRepita: ' outra || true
        echo >&2
        [[ $senha == "$outra" ]] || erro "as duas senhas não são iguais"
    fi
    # Dois-pontos separa os campos do arquivo de senhas; aspas e barra são escapes no JSON do painel.
    [[ ${#senha} -ge 12 && ${#senha} -le 64 && $senha != *[!\!-~]* && $senha != *[\":\\]* ]] ||
        erro "senha inválida: 12 a 64 caracteres, sem espaço, acento, aspas duplas, dois-pontos ou barra invertida"
    [[ $senha != *"$nome"* ]] || erro "a senha não pode conter o nome do cliente"
else
    senha=$(openssl rand -base64 18)
    [[ ${#senha} -ge 20 ]] || erro "não consegui sortear a senha"
fi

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
gravar

echo "usuario: $nome"
[[ -n $propria ]] || echo "senha: $senha"
echo "Guarde a senha agora: ela não pode ser lida de novo." >&2
