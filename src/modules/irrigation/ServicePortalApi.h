#pragma once
#include "modules/irrigation/IServiceLogReader.h"
#include "modules/irrigation/IrrigationSettings.h"
#include "modules/irrigation/IrrigationWebApi.h" // JsonWriter/JsonReader/ParseResult (reuso)
#include "modules/irrigation/ServiceBackup.h"     // IrrigationService::LightProfile + scanner estrutural
#include "modules/irrigation/ServiceController.h" // ScanResults/ScanEntry
#include <cstddef>
#include <cstdint>

// Camada PURA do portal do device SERVICO (Fase 8c, §11.8). Sem I/O, sem rádio: recebe dados
// como parâmetro. Espelha PortalApi/IrrigationWebApi. Nativo-testada em test_service_portal.
namespace IrrigationWeb
{

// ── Aba Clientes ─────────────────────────────────────────────────────────────
// [{id,nome,canal,preset,gateway,estacoes,active}] sob {"clients":[…]}.
size_t buildClientList(const IrrigationService::LightProfile *clients, size_t n, const char *activeId, char *buf,
                       size_t cap);
// Mesmo JSON direto do cofre, com um só LightProfile em memória. 0 = não coube ou faltou RAM.
size_t buildClientList(ServiceVault &vault, const char *activeId, char *buf, size_t cap);
// {"id":"<clientId>"} → idOut. Falha se ausente/vazio.
ParseResult parseSelect(const char *json, size_t len, char *idOut, size_t idCap);

// ── Aba Rede — varredura ─────────────────────────────────────────────────────
// {"nodes":[{node,role,epoch,vbat,fw,lat,lon,snr}]}.
size_t buildScanResults(const ScanResults &scan, char *buf, size_t cap);

// ── Aba Rede — editor de config (settings v5 inteiro) ────────────────────────
// Serializa o blob v5. version/role/configEpoch/boundGateway saem como informativos
// (read-only no editor); parseStationConfig os preserva do `out` de entrada.
size_t buildStationConfig(const IrrigationSettings &s, char *buf, size_t cap);
// Reconstrói os campos editáveis do blob a partir do JSON do editor. PRESERVA
// magic/version/role/boundGateway/configEpoch do `out` (o chamador semeia com o blob lido).
// Tolerante: campo ausente mantém o valor de `out`. Falha só com JSON vazio.
ParseResult parseStationConfig(const char *json, size_t len, IrrigationSettings &out);

// ── Aba Rede — escrita de config (2 rotas §11.6) ─────────────────────────────
enum class SvcRoute : uint8_t { VIA_GATEWAY, DIRECT };
struct NodeConfigReq {
    uint32_t node = 0;
    SvcRoute route = SvcRoute::VIA_GATEWAY;
    IrrigationSettings config; // chamador semeia com o blob lido; parse reescreve os editáveis
};
// {node:"!hex", route:"gateway"|"direct", config:{…}}.
ParseResult parseNodeConfigReq(const char *json, size_t len, NodeConfigReq &out);

// ── Aba Rede — ações por nó ──────────────────────────────────────────────────
enum class SvcAction : uint8_t { NONE, PULSE, ZONE, APPROVE_PAIR, RESYNC };
struct NodeAction {
    uint32_t node = 0;
    SvcAction action = SvcAction::NONE;
    uint8_t valveOrZoneId = 0; // PULSE: valveId 0..7; ZONE: zoneId 1..255
    uint16_t durationS = 0;
    bool open = false; // ZONE: abrir(1)/fechar(0)
};
// {node:"!hex", action:"pulse"|"zone"|"approve_pair"|"resync", …}. "open" como 0/1.
ParseResult parseNodeAction(const char *json, size_t len, NodeAction &out);

// ── Aba Log ──────────────────────────────────────────────────────────────────
// {"log":[ <linha>, <linha>, … ]} — cada linha é um objeto JSON já pronto (raw).
size_t buildServiceLog(IServiceLogReader &reader, size_t maxLines, char *buf, size_t cap);

// Leitura da config de um nó pelo device SERVICO. O portal consulta em laço até a resposta chegar: só a primeira
// consulta (ou uma sem resposta há RETRY_MS) transmite, senão cada uma recomeçaria a remontagem dos fragmentos.
class ConfigReadState
{
  public:
    static constexpr uint32_t RETRY_MS = 15000;
    static constexpr uint32_t FRESH_MS = 20000; // depois disto, um novo "Ler" consulta o nó de novo

    bool ready(uint32_t n) const { return have && n == node; }
    bool fresh(uint32_t n, uint32_t nowMs) const { return ready(n) && (uint32_t)(nowMs - atMs) < FRESH_MS; }
    bool sendDue(uint32_t n, uint32_t nowMs) const { return !(pending && n == node && (uint32_t)(nowMs - atMs) < RETRY_MS); }
    // Pedido transmitido. true = leitura nova (descartar fragmentos); false = repetição da mesma.
    bool sent(uint32_t n, uint32_t nowMs)
    {
        const bool isNew = !pending || n != node;
        node = n;
        atMs = nowMs;
        pending = true;
        have = false;
        return isNew;
    }
    bool expects(uint32_t from) const { return pending && from == node; }
    void received(uint32_t nowMs)
    {
        atMs = nowMs;
        pending = false;
        have = true;
    }
    void invalidate() { have = pending = false; } // a config lida deixou de ser a do nó

  private:
    uint32_t node = 0;
    uint32_t atMs = 0; // envio, se pending; chegada, se have
    bool pending = false;
    bool have = false;
};

} // namespace IrrigationWeb
