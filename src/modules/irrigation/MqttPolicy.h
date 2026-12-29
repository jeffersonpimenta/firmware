#pragma once
#include <stddef.h>
#include <stdint.h>

// Regras do acesso remoto que não dependem de rede nem de hardware: o que é um pedido válido, o que pode ser pedido à
// distância e quando recusar.
namespace MqttPolicy
{
static constexpr size_t BODY_MAX = 4096;
static constexpr size_t MESSAGE_MAX = BODY_MAX + 512;
static constexpr uint32_t CLOCK_TOLERANCE_S = 30;

struct Request {
    int version = 0;
    char id[9] = {0};      // 8 hexadecimais
    char session[9] = {0}; // `sessao` que o app conhece
    bool post = false;
    bool hasTime = false;
    uint32_t t = 0;
    char route[64] = {0}; // sem o que vem depois de '?'
    char query[48] = {0};
    const char *body = ""; // dentro da mensagem original, sem NUL no fim
    size_t bodyLen = 0;
};

// Só o nível de cima do JSON conta. false = descartar sem responder.
bool parse(const char *json, size_t len, Request &out);
// fazenda/USUARIO/app/CID/pedido -> CID (16 hexadecimais). false = tópico estranho.
bool clientOfTopic(const char *topic, size_t len, const char *user, char (&cid)[17]);
// Lista fechada: rota nova nasce bloqueada.
bool allowed(const Request &r);

struct Verdict {
    int status = 0; // 0 = executar
    bool duplicate = false;
    bool silent = false; // repetido de um pedido que ainda espera a vez: a resposta dele basta
};

// Um por gateway, usado só no loop.
class Gate
{
  public:
    static constexpr uint8_t QUEUE = 8;
    static constexpr uint8_t PER_SECOND = 5;
    static constexpr uint8_t REMEMBERED = 32;

    // `waiting` = pedidos já aceitos à espera de execução. nowEpoch 0 = gateway sem hora certa.
    Verdict admit(const Request &r, const char *cid, const char *session, uint32_t nowEpoch, uint32_t nowMs, uint8_t waiting);
    void finished(const Request &r, const char *cid, int status); // guarda o código para o caso de repetição

  private:
    struct Seen {
        char cid[17] = {0};
        char id[9] = {0};
        int16_t status = 0; // 0 = ainda por executar
    };
    Seen seen[REMEMBERED];
    uint8_t next = 0;
    uint32_t stamps[PER_SECOND] = {0};
    uint8_t stampCount = 0, stampNext = 0;
    Seen *find(const char *cid, const char *id);
};

// Cabeçalho e fim da resposta. O corpo JSON vai entre os dois: head + body + "}".
size_t writeHead(char *buf, size_t cap, const char *id, int status, bool duplicate, bool withBody);
} // namespace MqttPolicy
