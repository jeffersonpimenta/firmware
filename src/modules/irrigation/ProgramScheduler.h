#pragma once

#if defined(ARCH_ESP32)
#include <sdkconfig.h> // o modelo do chip, que decide a classe de memória abaixo
#endif
#include "memory/MemClass.h"

#include <stdint.h>
#include <stddef.h>

struct Program {
    uint8_t id = 0; // 0 = vazio
    bool enabled = true;
    uint8_t daysMask = 0;    // bit0 = domingo … bit6 = sábado
    uint16_t startMinute = 0; // minuto do dia local (0..1439)
    uint8_t stepCount = 0;
    struct Step {
        uint8_t zoneId = 0;
        uint16_t durationMin = 0;
    } steps[8];
};

struct SchedAction {
    enum class Type : uint8_t { NONE, OPEN, CLOSE } type = Type::NONE;
    uint8_t zoneId = 0;
    uint16_t durationS = 0;
};

class ProgramScheduler {
  public:
#if MESHTASTIC_MEM_CLASS >= MEM_CLASS_LARGE
    static constexpr size_t MAX_PROGRAMS = 16;
#else
    static constexpr size_t MAX_PROGRAMS = 8; // o backup inteiro tem de caber nos 8 KB do ScratchBuffer
#endif
    static constexpr size_t SERIALIZED_MAX = 6 + MAX_PROGRAMS * 30;
    static constexpr uint32_t MAGIC = 0x49505231; // "IPR1"
    static constexpr uint32_t CATCHUP_MIN = 5;    // atraso do loop ainda coberto
    static constexpr uint32_t BOOT_CATCHUP_MIN = 2; // idem no 1º tick: cobre um reboot no minuto de início
    static constexpr uint32_t MAX_WAIT_MIN = 240;   // espera máxima na fila; além disso o programa é pulado

    bool upsert(const Program &p);
    bool removeById(uint8_t id);
    size_t count() const;
    const Program *programAt(size_t index) const; // index-ésimo programa ocupado; nullptr se >= count()
    // Chamar 1×/s com hora local válida (epochLocalSecs != 0). Devolve UMA ação
    // por chamada; chamar de novo no mesmo segundo até NONE.
    SchedAction tick(uint32_t epochLocalSecs);
    bool running() const { return activeProgram != 0; }
    uint8_t runningProgramId() const { return activeProgram; } // id do programa em execução (0 = nenhum)
    // Id de um programa que venceu na fila sem rodar (0 = nenhum). Consome.
    uint8_t takeSkipped();
    void abort(); // glue fecha a zona corrente antes (usa currentZone())
    void dropQueued(); // desiste dos programas à espera na fila; saem por takeSkipped()
    uint8_t currentZone() const { return running() ? curZone : 0; }
    // Zona a fechar ao interromper este programa; 0 = não está em execução ou a etapa corrente já fechou.
    uint8_t openZoneOf(uint8_t programId) const { return (activeProgram == programId && !pendingOpenNext) ? curZone : 0; }
    uint32_t remainingS(uint32_t epochLocalSecs) const; // resto da etapa corrente; 0 = nada em execução ou sem relógio
    size_t serialize(uint8_t *buf, size_t cap) const;
    bool deserialize(const uint8_t *buf, size_t n);

  private:
    Program programs[MAX_PROGRAMS] = {};
    uint8_t activeProgram = 0;
    uint8_t curStep = 0;
    uint8_t curZone = 0;
    uint32_t stepEndSecs = 0;
    uint32_t lastMinute = 0; // último minuto avaliado; 0 = nenhum tick ainda
    struct Queued {
        uint8_t id = 0;
        uint32_t dueMinute = 0;
    } queue[MAX_PROGRAMS];
    uint8_t queueLen = 0;
    uint8_t skipped[MAX_PROGRAMS] = {0};
    uint8_t skippedLen = 0;
    void enqueueDue(uint32_t minuteKey);
    void dequeueAt(uint8_t i);
    void evaluateMinutes(uint32_t nowMinute);
    bool pendingOpenNext = false;
};
