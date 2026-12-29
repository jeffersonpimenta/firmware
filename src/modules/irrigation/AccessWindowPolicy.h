#pragma once
#include "modules/irrigation/IrrigationSettings.h"
#include <stdint.h>
#include <string.h>
#include <strings.h>

// Política pura da janela de acesso (Portal AP + BLE) nos nós de campo.
// Concentra a decisão SEM dependências de Arduino/WiFi/BLE, para permitir teste
// nativo. Ver spec docs/superpowers/specs/2026-08-11-irrigacao-janela-acesso-ble-portal-design.md.
namespace AccessWindowPolicy
{

// Papel elegível ao regime de janela: estação/repetidor provisionados.
// Nó de fábrica / não provisionado mantém BLE + portal vivos (sem teardown).
inline bool eligible(IrrigationRole role, bool provisioned)
{
    return provisioned && (role == IrrigationRole::ESTACAO || role == IrrigationRole::REPETIDOR);
}

// Transição OPEN->CLOSED numa etapa: precisa derrubar o BLE agora?
// Só na borda de fechamento, num nó elegível, e uma única vez por boot.
inline bool shouldTearDownBle(bool eligible, bool windowOpenNow, bool windowWasOpen, bool bleAlreadyReleased)
{
    return eligible && windowWasOpen && !windowOpenNow && !bleAlreadyReleased;
}

enum class ButtonAction : uint8_t { NONE, REOPEN_LIVE, REBOOT_TO_REOPEN };

// SHORT press num nó elegível:
//  - não elegível   -> NONE
//  - BLE ainda vivo -> REOPEN_LIVE (requestOpen, sem reboot)
//  - BLE já liberado -> REBOOT_TO_REOPEN (boot novo = janela nova)
inline ButtonAction buttonShortAction(bool eligible, bool bleReleased)
{
    if (!eligible)
        return ButtonAction::NONE;
    return bleReleased ? ButtonAction::REBOOT_TO_REOPEN : ButtonAction::REOPEN_LIVE;
}

} // namespace AccessWindowPolicy

// Política pura do servidor web do painel, que não tem senha: que arquivos da raiz do LittleFS saem e que pedidos entram.
namespace WebRequestPolicy
{

// Na raiz também vivem /prefs (senha do Wi-Fi, chaves) e /clientes: só a pasta do painel é pública.
// O caminho é o cru do pedido, sem decodificar %XX; o LittleFS resolve "..".
inline bool rootFileAllowed(const char *path)
{
    return strncmp(path, "irrigacao/", 10) == 0 && !strstr(path, "..") && !strstr(path, "//") && !strpbrk(path, "\\%");
}

// A tela que abre em "/": o assistente de 1º boot e os papéis que não são gateway usam a do nó.
inline const char *homePage(bool provisioned, bool gateway)
{
    return provisioned && gateway ? "irrigacao/gateway/index.html" : "irrigacao/node/index.html";
}

struct HostPort {
    const char *name = nullptr;
    size_t nameLen = 0;
    uint32_t port = 0; // 0 = sem porta
};

// Separa "nome[:porta]" e tira o ponto final do nome. Recusa o que não é um Host simples (userinfo, caminho, IPv6).
inline bool splitHost(const char *s, HostPort &out)
{
    out = HostPort();
    out.name = s;
    out.nameLen = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_");
    const char *p = s + out.nameLen;
    if (*p == ':') {
        const size_t digits = strspn(++p, "0123456789");
        if (digits == 0 || digits > 5)
            return false;
        for (size_t i = 0; i < digits; i++)
            out.port = out.port * 10 + (uint32_t)(p[i] - '0');
        if (out.port == 0 || out.port > 65535)
            return false;
        p += digits;
    }
    if (*p != '\0')
        return false;
    if (out.nameLen && s[out.nameLen - 1] == '.')
        out.nameLen--;
    return out.nameLen > 0;
}

// O navegador manda Origin em todo POST e em toda leitura entre sites: tem de ser o próprio endereço do pedido.
inline bool originMatchesHost(const char *origin, const char *host)
{
    uint32_t defaultPort;
    if (strncasecmp(origin, "http://", 7) == 0) {
        origin += 7;
        defaultPort = 80;
    } else if (strncasecmp(origin, "https://", 8) == 0) {
        origin += 8;
        defaultPort = 443;
    } else {
        return false; // inclui "null"
    }
    HostPort o, h;
    if (!splitHost(origin, o) || !splitHost(host, h))
        return false;
    return o.nameLen == h.nameLen && strncasecmp(o.name, h.name, o.nameLen) == 0 &&
           (o.port ? o.port : defaultPort) == (h.port ? h.port : defaultPort);
}

// Rotas que só respondem a um Host conhecido (DNS rebinding). O resto fica livre para o portal cativo.
inline bool needsKnownHost(const char *path)
{
    return strncmp(path, "/api/gateway/", 13) == 0 || strncmp(path, "/api/node/", 10) == 0;
}

// `known` aceita nullptr e "" (interface sem IP). Host vazio ou ausente é recusado.
inline bool hostAllowed(const char *host, const char *const *known, size_t count)
{
    HostPort h;
    if (!splitHost(host, h))
        return false;
    for (size_t i = 0; i < count; i++)
        if (known[i] && strlen(known[i]) == h.nameLen && strncasecmp(known[i], h.name, h.nameLen) == 0)
            return true;
    return false;
}

// irrigacao.local ou irrigacao-N.local: o mDNS acrescenta -2, -3... quando há mais de um device na rede.
inline bool isPanelMdnsHost(const char *host)
{
    HostPort h;
    if (!splitHost(host, h) || h.nameLen < 15 || strncasecmp(h.name, "irrigacao", 9) != 0)
        return false;
    const char *p = h.name + 9;
    if (*p == '-') {
        const size_t digits = strspn(++p, "0123456789");
        if (digits == 0)
            return false;
        p += digits;
    }
    return (size_t)(h.name + h.nameLen - p) == 6 && strncasecmp(p, ".local", 6) == 0;
}

} // namespace WebRequestPolicy
