#pragma once
#include <stddef.h>
#include <stdint.h>

// Acesso remoto do gateway (/prefs/irrigation-mqtt.dat). A senha nunca sai daqui para a tela, o registro ou o backup.
struct MqttConfig {
    static constexpr uint32_t MAGIC = 0x3151514D; // "MQQ1"
    static constexpr uint8_t VERSION = 1;

    bool enabled = false;
    uint16_t port = 8883;
    char host[64] = {0};
    char user[33] = {0}; // vira parte do tópico: só a-z, 0-9 e _
    char pass[65] = {0};

    static constexpr size_t SERIALIZED = 4 + 1 + 1 + 2 + 64 + 33 + 65 + 4;
    size_t serialize(uint8_t *buf, size_t cap) const;
    bool deserialize(const uint8_t *buf, size_t n); // false = mantém os valores atuais

    static bool validUser(const char *u);
    static bool validHost(const char *h); // nome ou IPv4; IPv6 não
    // Aplica o JSON do painel {ativo,servidor,porta,usuario,senha}. Sem "senha" mantém a atual, menos quando servidor,
    // porta ou usuário mudam: senão qualquer um na rede local mandaria a senha guardada para um servidor seu.
    // Devolve nullptr ou o motivo da recusa; na recusa nada muda.
    const char *applyJson(const char *json, size_t len);
    // Identificador da conexão. O servidor derruba quem já usa o mesmo, seja de que fazenda for: não pode ser adivinhado.
    // Fixo para o mesmo login e placa, senão o "offline" da conexão velha chegaria depois do "online" da nova.
    void clientId(uint32_t node, char (&out)[20]) const;
};
