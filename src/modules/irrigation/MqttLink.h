#pragma once
#include "configuration.h" // ARCH_ESP32 decide o que a classe contém
#include "modules/irrigation/MqttConfig.h"
#include <atomic>
#include <stddef.h>
#include <stdint.h>

// Conexão com o servidor MQTT. Tudo o que pode esperar pela rede corre em tasks próprias: a biblioteca segura uma trava
// durante a conexão e o envio, e quem a chamasse do loop deixaria as válvulas sem fail-safe por segundos.
// O loop só troca cópias por filas. Fora do ESP32 vira no-op.
class MqttLink
{
  public:
    enum class State : uint8_t {
        OFF,
        WAIT_WIFI,
        WAIT_CLOCK, // sem hora certa não dá para conferir o certificado
        CONNECTING,
        ONLINE,
        BAD_LOGIN,
        NO_SERVER,
        BAD_CERT,
        LOST,
        LOW_MEMORY
    };
    enum class Topic : uint8_t { SUMMARY, ANSWER };
    struct Message {
        char cid[17];
        char session[9];
        size_t len;
        char *data; // quem recebe devolve com freeMessage()
    };

    void configure(const MqttConfig &c, uint32_t nodeNum); // guarda a config e (re)conecta
    void tick(bool wifiUp, bool clockOk);                  // loop, ~1×/s
    bool receive(Message &out);
    static void freeMessage(Message &m);
    // Copia `data` para a fila. false = desconectado, fila cheia ou sem memória: a mensagem perde-se.
    bool send(Topic t, const char *cid, const char *data, size_t len);

    State state() const { return st.load(std::memory_order_relaxed); }
    uint32_t stateSinceS() const; // segundos no estado atual
    // Muda a cada conexão; "" enquanto não conectado.
    void session(char (&out)[9]) const;

  private:
    std::atomic<State> st{State::OFF};
    std::atomic<uint32_t> stSinceMs{0};
    std::atomic<uint32_t> sessionId{0}; // 0 = sem conexão
#if defined(ARCH_ESP32) && __has_include(<mqtt_client.h>)
    struct Impl;
    Impl *d = nullptr;
#endif
};
