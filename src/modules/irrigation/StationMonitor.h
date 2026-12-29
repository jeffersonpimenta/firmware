#pragma once

#include <cstdint>
#include <cstddef>

enum class AlertType : uint8_t {
    NONE = 0,
    BATT_AVISO,
    BATT_CRITICO,
    BATT_HIBERNACAO,
    BATT_RECUPEROU,
    SILENT,
    BACK_ONLINE,
    REBOOT_ANOMALY,
    CMD_FAIL,
    CONFIG_ADOPTED,
    NIVEL_BOIA_MUDA, // = 10 — boia muda além do timeout (fail-safe desligou a bomba)
    GRUPO,           // = 11 — problema num grupo hidráulico; node = 0, arg = HydraulicGroupEngine::alertArg
    GRAVACAO         // = 12 — algo não foi salvo na flash e some se a placa reiniciar; node = 0
};

struct Alert {
    AlertType type = AlertType::NONE;
    uint32_t node = 0;
    uint32_t arg = 0;
    uint32_t atMs = 0;
    bool acked = false; // reconhecido individualmente pelo painel (ack por-alerta)
};

// arg de CMD_FAIL: zona, e o motivo da recusa (0 = ninguém respondeu).
inline uint32_t cmdFailArg(uint8_t zoneId, uint8_t reason)
{
    return zoneId | (uint32_t)reason << 8;
}

class AlertCenter {
  public:
    static constexpr size_t MAX = 32;

    void push(const Alert &a);
    // Condição que se repete: não empurra se já houver um igual (type, node, arg) por reconhecer. true = empurrou.
    bool pushUnique(const Alert &a);
    size_t count() const;
    const Alert &at(size_t i) const;

    // Marca acked=true no(s) alerta(s) cujo (node,type,arg,atMs) casa; retorna true se algum casou.
    // Identidade = os 4 campos serializados por buildAlerts, ecoados pelo botão "Reconhecer".
    bool ackMatch(uint32_t node, AlertType type, uint32_t arg, uint32_t atMs);

    // Reconhece tudo que está no anel agora. Marca por alerta, e não por horário, para não
    // esconder alertas novos quando o millis() dá a volta.
    void ackAll();

    // Alertas pendentes = mesmo filtro de buildAlerts (exclui NONE e acked).
    // Alimenta o badge "Alertas" do overview para bater com o tamanho da lista.
    size_t unackedCount() const;

  private:
    Alert ring[MAX] = {};
    size_t writeIdx = 0;
    size_t numAlerts = 0;
};

class StationMonitor {
  public:
    static constexpr size_t MAX = 16;
    static constexpr uint16_t HYST_CV = 20;       // 0,2 V
    static constexpr uint16_t AVISO_CV = 1220;
    static constexpr uint16_t CRITICO_CV = 1180;
    static constexpr uint16_t HIBER_CV = 1150;
    static constexpr uint16_t REBOOT_LIMIT_24H = 5;

    // Returns number of alerts written to out (0-3)
    // até 3 alertas: volta de silêncio + nível de bateria + reboot
    // registered = nó no StationRegistry; com a tabela cheia, um nó avulso nunca desaloja um registrado.
    // avisoCv/criticoCv = limites da estação; 0 = não configurado (vale a constante).
    int onHeartbeat(uint32_t node, uint16_t vbatCentiV, uint16_t rebootCount, uint32_t nowMs, Alert out[3],
                    bool registered = true, uint16_t avisoCv = 0, uint16_t criticoCv = 0);

    // Libera o slot de uma estação removida.
    void remove(uint32_t node);

    // Checks for silence; returns true if SILENT alert was generated
    bool checkSilence(uint32_t node, uint32_t silencioMs, uint32_t nowMs, Alert &out);

    // Returns time of last heartbeat for node, 0 if never heard
    uint32_t lastHeardMs(uint32_t node) const;

  private:
    struct StationState {
        uint32_t node = 0;
        uint32_t lastHeardMs = 0;
        uint8_t level = 0;               // 0=normal, 1=aviso, 2=critico, 3=hibernacao
        bool silentFired = false;
        uint16_t rebootBase = 0;
        uint32_t rebootWindowStartMs = 0;
        bool rebootInitialized = false;
        bool anomalyFired = false;
        bool everHeard = false;
        bool registered = false;
    };

    StationState stations[MAX] = {};

    StationState *findOrCreate(uint32_t node, uint32_t nowMs, bool registered);
    const StationState *find(uint32_t node) const;
    StationState *findMutable(uint32_t node);
    static uint8_t calculateLevel(uint16_t vbatCentiV, uint16_t avisoCv, uint16_t criticoCv);
};
