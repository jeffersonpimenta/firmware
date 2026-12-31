# Deploy do acesso remoto

Esta pasta contém o servidor do acesso remoto da irrigação: Mosquitto, nginx, certificado e o aplicativo (PWA).

```
gateway --MQTT/TLS :8883--> Mosquitto <--WebSocket-- nginx <--HTTPS :443-- aplicativo
```

Cada gateway tem um usuário próprio e só acessa `fazenda/USUARIO/#`. O firmware das estações está em
[docs/irrigacao/guia-deploy.md](../../docs/irrigacao/guia-deploy.md).

| Arquivo | Função |
|---|---|
| `.env.example` | Modelo do `.env`, único lugar em que o endereço aparece |
| `gerar.sh` | Gera `pacote.tar.gz` com a configuração e o aplicativo |
| `novo-cliente.sh` | Cria, desativa e remove o login de um gateway, ou troca a senha |
| `mosquitto.conf`, `permissoes` | Servidor MQTT e separação entre fazendas |
| `limites.nft`, `mosquitto.service.conf` | Limite de conexões por endereço na porta 8883 |
| `nginx/`, `certificado/`, `fail2ban/` | Site, HTTPS e bloqueio de quem erra a senha |
| `local/`, `teste/` | Mosquitto neste PC e teste de separação |

## 1. Preparar o VPS (uma vez)

Requisitos: Debian ou Ubuntu, e um domínio.

1. No DNS, aponte `app.DOMINIO` e `mqtt.DOMINIO` para o IP do VPS.
2. No firewall, abra as portas 22, 80, 443 e 8883. No SSH, aceite só chave.
3. Instale `nginx`, `fail2ban`, `python3-systemd`, `nftables`, `openssl` e `curl`; o `certbot` pelo snap; e o `mosquitto`
   **2.1.4 ou mais novo**, do repositório do mosquitto.org. Confira com `mosquitto -h | head -1`. As versões 2.1.0 a 2.1.2
   têm uma falha no WebSocket que pode permitir executar código no servidor; com o 2.0, o fail2ban não bloqueia quem erra a
   senha na porta 8883.

## 2. Gerar o pacote (no PC)

Na pasta `deploy/irrigacao`, com Git Bash e Python 3:

```bash
cp .env.example .env      # ajuste DOMINIO e EMAIL
bash gerar.sh
scp pacote.tar.gz USUARIO@VPS:
```

O `.env` e o pacote ficam fora do git.

## 3. Instalar (no VPS, primeira vez)

```bash
sudo mkdir -p /var/www/certbot
sudo tar -xzf pacote.tar.gz -C /
sudo rm -f /etc/nginx/sites-enabled/default
sudo nginx -t && sudo systemctl reload nginx

sudo irrigacao-emitir.sh --dry-run      # ensaio; siga só se der certo
sudo irrigacao-emitir.sh
sudo /etc/letsencrypt/renewal-hooks/deploy/irrigacao.sh

# Cria o arquivo de senhas VAZIO. Nunca repita: apagaria todos os logins.
sudo install -o mosquitto -g mosquitto -m 600 /dev/null /etc/mosquitto/senhas
sudo chown mosquitto:mosquitto /etc/mosquitto/permissoes
sudo chmod 600 /etc/mosquitto/permissoes
sudo systemctl daemon-reload
sudo systemctl restart mosquitto

sudo mv /etc/nginx/conf.d/irrigacao-https.conf.depois /etc/nginx/conf.d/irrigacao-https.conf
sudo nginx -t && sudo systemctl reload nginx
sudo systemctl restart fail2ban
```

## 4. Conferir

```bash
sudo irrigacao-validade.sh && echo "certificado em ordem"
mosquitto -h | head -1                  # 2.1.4 ou mais novo
systemctl is-active mosquitto nginx fail2ban
sudo fail2ban-client status             # mosquitto-irrigacao, nginx-limit-req e sshd
sudo nft list table inet irrigacao      # limite de 20 conexões por endereço na 8883
sudo certbot renew --dry-run
```

`https://app.DOMINIO` deve abrir a tela de login do aplicativo.

## 5. Ligar um gateway

1. No VPS, `sudo novo-cliente.sh NOME`. A senha aparece uma única vez; para escolher a sua, acrescente `--senha`. Use um nome diferente para cada gateway.
2. No painel local do gateway, em **Mais > Acesso remoto**: servidor `mqtt.DOMINIO`, porta `8883`, usuário e senha.
   O estado deve passar a **Conectado**.
3. Em `https://app.DOMINIO`, entre com o mesmo usuário e senha. Outros gateways: **Mais > Acesso remoto >
   Adicionar controlador**.

A senha é uma só por cliente: vale para o gateway, para os aparelhos do cliente e para o seu, quando precisar dar suporte.
Guarde-a num gerenciador de senhas ao criar, porque o servidor não a mostra de novo. Para dar suporte, adicione o
controlador do cliente no seu aplicativo; todos podem ficar conectados ao mesmo tempo. Trocar a senha tira o acesso de
todos até digitarem a nova.

## Atualizar

Gere e envie o pacote de novo (passo 2). No VPS, com o Mosquitto 2.1.4 ou mais novo e os pacotes do passo 1:

```bash
sudo tar -xzf pacote.tar.gz -C /
sudo mv /etc/nginx/conf.d/irrigacao-https.conf.depois /etc/nginx/conf.d/irrigacao-https.conf
sudo chown mosquitto:mosquitto /etc/mosquitto/permissoes
sudo chmod 600 /etc/mosquitto/permissoes
sudo nginx -t && sudo systemctl reload nginx
sudo systemctl daemon-reload
sudo systemctl restart mosquitto fail2ban
```

Os logins em `/etc/mosquitto/senhas` são mantidos. Reiniciar o Mosquitto derruba as conexões por alguns segundos; a
irrigação não para.

## Operação

| Para | Comando no VPS |
|---|---|
| Trocar a senha | `sudo novo-cliente.sh NOME --trocar` (com `--senha`, você digita a nova); digite a nova no gateway e depois nos aparelhos |
| Bloquear um cliente e guardar a senha | `sudo novo-cliente.sh NOME --desativar` (derruba na hora) |
| Desbloquear, com a mesma senha | `sudo novo-cliente.sh NOME --reativar` |
| Apagar um cliente | `sudo novo-cliente.sh NOME --remover` |
| Ver o Mosquitto | `journalctl -u mosquitto -f` |
| Ver alertas do certificado | `journalctl -t irrigacao-certificado` |
| Ver bloqueios | `sudo fail2ban-client status mosquitto-irrigacao` |
| Cópia de segurança, fora do VPS | `/etc/mosquitto/senhas` |

O último estado de um cliente removido fica na memória do Mosquitto até ele reiniciar. Antes de dar o mesmo nome a outra
fazenda, rode `sudo systemctl restart mosquitto`.

## IP fixo em vez de domínio

`DOMINIO` aceita o IPv4 do VPS. Aplicativo e MQTT ficam no mesmo endereço. A Let's Encrypt só emite certificado de cerca
de 6 dias para IP, e o certbot tem de ser 5.4 ou mais novo: se a renovação falhar, o acesso remoto cai em poucos dias.

O TLS não pode ser desligado fora da rede local: sem ele a senha passaria em texto claro pela internet. O gateway só conecta
com TLS, e o aplicativo publicado recusa `ws://`. Para não depender do certificado de 6 dias, use um domínio, mesmo que seja
um subdomínio gratuito apontado para o IP do VPS.

## Testar neste PC (Windows com Docker Desktop)

| Para | Comando em `deploy/irrigacao` |
|---|---|
| Subir o Mosquitto | `local\iniciar.cmd IP-DESTE-PC NOME` (mostra a senha uma vez) |
| Abrir o aplicativo | `python ..\..\bin\build_irrigation_app.py --servir`, em `http://localhost:8080` |
| Testar login e separação | `bash teste/rodar.sh` |
| Parar o Mosquitto | `docker rm -f irrigacao-mqtt` |

A placa só aceita o certificado de teste se o firmware for compilado com `local/dados/certificado/ca.pem` em
`IRRIGATION_MQTT_TEST_CA`. O firmware normal responde **Certificado inválido**.
