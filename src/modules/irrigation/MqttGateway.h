#pragma once
#include "concurrency/OSThread.h"
#include "modules/irrigation/MqttLink.h"
#include "modules/irrigation/MqttPolicy.h"
#include "modules/irrigation/MqttSummary.h"

class IrrigationModule;

// Acesso remoto do gateway, no loop principal: tira pedidos da fila da rede, passa-os pela política, executa um por vez
// com os mesmos handlers do painel e publica o resumo.
class MqttGateway : public concurrency::OSThread
{
  public:
    explicit MqttGateway(IrrigationModule *m) : OSThread("IrrigMqtt"), module(m) {}
    void configure(const MqttConfig &c);
    const MqttLink &connection() const { return link; }

  protected:
    int32_t runOnce() override;

  private:
    struct Waiting {
        MqttLink::Message message{};
        MqttPolicy::Request request;
    };
    IrrigationModule *module;
    MqttLink link;
    MqttPolicy::Gate gate;
    MqttSummarySchedule schedule;
    MqttSummary summary;
    Waiting queue[MqttPolicy::Gate::QUEUE];
    uint8_t head = 0, count = 0;
    char session[9] = {0};
    char *block = nullptr; // resposta; alocado no primeiro uso, na PSRAM
    uint32_t published = 0, lastLinkTickMs = 0, lastSummaryMs = 0;
    bool active = false, lowMemorySeen = false;

    void newSession();
    void accept(MqttLink::Message &m);
    void execute(Waiting &w);
    void answerStatus(const char *cid, const char *id, int status, bool duplicate);
    void publishSummary();
};
