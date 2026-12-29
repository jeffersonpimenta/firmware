#include "modules/irrigation/MqttLink.h"
#include "configuration.h"
#include "modules/irrigation/MqttPolicy.h"
#include "modules/irrigation/TlsGate.h"
#include <stdio.h>
#include <string.h>

void MqttLink::session(char (&out)[9]) const
{
    const uint32_t s = sessionId.load(std::memory_order_acquire);
    if (s)
        snprintf(out, sizeof(out), "%08x", (unsigned)s);
    else
        out[0] = '\0';
}

uint32_t MqttLink::stateSinceS() const
{
    return (uint32_t)(millis() - stSinceMs.load(std::memory_order_relaxed)) / 1000;
}

#if defined(ARCH_ESP32) && __has_include(<mqtt_client.h>)
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_tls.h> // TEMP
#include <esp_tls_errors.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509.h>
#include <mqtt_client.h>
#include <new>

namespace
{
constexpr uint32_t INTERNAL = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr size_t MIN_INTERNAL = 40000; // abaixo disto o acesso remoto cede a RAM à irrigação
constexpr uint32_t LOW_MEMORY_WAIT_MS = 10 * 60000;
constexpr uint32_t RETRY_FIRST_MS = 5000, RETRY_MAX_MS = 300000;
constexpr uint32_t STABLE_MS = 60000; // conexão que durou isto zera a espera entre tentativas
constexpr uint32_t CONNECT_LIMIT_MS = 45000;
#ifndef IRRIGATION_MEMORY_LOG_MS
#define IRRIGATION_MEMORY_LOG_MS 3600000u
#endif
constexpr int OUTBOX_LIMIT = 96 * 1024;
constexpr uint8_t IN_SLOTS = 12, OUT_SLOTS = 12;

size_t freeInternal()
{
    return heap_caps_get_free_size(INTERNAL);
}

// O esp-tls só preenche os bits de conferência depois de um aperto de mão completo: o código do mbedtls é que diz.
bool certRefused(const esp_mqtt_error_codes_t &x)
{
    return x.esp_tls_cert_verify_flags || x.esp_tls_stack_err == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
           x.esp_tls_stack_err == -MBEDTLS_ERR_X509_FATAL_ERROR || x.esp_tls_stack_err == -MBEDTLS_ERR_SSL_CA_CHAIN_REQUIRED;
}

void *bigAlloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

#ifdef IRRIGATION_MQTT_PROBE // TEMP
void probeTask(void *arg)
{
    for (int i = 0; i < 2; i++) {
        const char *host = i ? IRRIGATION_MQTT_PROBE : "letsencrypt.org";
        esp_tls_cfg_t c = {};
        c.crt_bundle_attach = esp_crt_bundle_attach;
        c.timeout_ms = 15000;
        esp_tls_t *t = esp_tls_init();
        const uint32_t t0 = millis();
        const int r = esp_tls_conn_new_sync(host, strlen(host), i ? 8883 : 443, &c, t);
        const uint32_t took = millis() - t0;
        esp_tls_error_handle_t h = nullptr;
        esp_tls_get_error_handle(t, &h);
        int code = 0, flags = 0;
        const esp_err_t e = h ? esp_tls_get_and_clear_last_error(h, &code, &flags) : 0;
        LOG_INFO("MQTT PROBE bundle %s: result=%d ms=%u esp=0x%x tls=0x%x cert=0x%x internal=%u stack=%u", host, r, (unsigned)took,
                 (unsigned)e, (unsigned)code, (unsigned)flags, (unsigned)heap_caps_get_free_size(INTERNAL),
                 (unsigned)uxTaskGetStackHighWaterMark(nullptr));
        esp_tls_conn_destroy(t);
    }
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(nullptr);
}
#endif

struct Outgoing {
    MqttLink::Topic topic;
    char cid[17];
    uint32_t session;
    size_t len;
    char *data;
};
} // namespace

struct MqttLink::Impl {
    MqttLink *o;
    QueueHandle_t in = nullptr, out = nullptr;
    SemaphoreHandle_t lock = nullptr; // protege `wanted`; nunca retido durante rede
    MqttConfig wanted;
    std::atomic<uint32_t> generation{0};
    std::atomic<bool> wifi{false}, clock{false};
    std::atomic<bool> closed{false};       // a biblioteca avisou que a conexão acabou
    std::atomic<State> why{State::LOST};   // motivo, do evento de erro
    uint32_t node = 0;

    // Só da task de controle (e das callbacks enquanto o cliente vive).
    esp_mqtt_client_handle_t client = nullptr;
    MqttConfig cfg;
    bool gate = false;
    char uri[80], clientId[16], will[64], filter[64];

    void set(State s)
    {
        if (o->st.load() != s) {
            o->stSinceMs = millis();
            o->st = s;
        }
    }

    void leaveGate()
    {
        if (gate) {
            gate = false;
            TlsGate::leave();
        }
    }

    bool connect()
    {
        snprintf(uri, sizeof(uri), "mqtts://%s", cfg.host);
        snprintf(clientId, sizeof(clientId), "gw-%08x", (unsigned)node);
        snprintf(will, sizeof(will), "fazenda/%s/gw/estado", cfg.user);
        snprintf(filter, sizeof(filter), "fazenda/%s/app/+/pedido", cfg.user);
        static const char OFFLINE[] = "{\"v\":1,\"online\":false}";
        esp_mqtt_client_config_t c = {};
        c.broker.address.uri = uri;
        c.broker.address.port = cfg.port;
#if defined(IRRIGATION_MQTT_TEST_CA) // só bancada: servidor de teste com autoridade própria
        c.broker.verification.certificate = IRRIGATION_MQTT_TEST_CA;
#else
        c.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
#endif
        c.credentials.username = cfg.user;
        c.credentials.client_id = clientId;
        c.credentials.authentication.password = cfg.pass;
        c.session.last_will.topic = will;
        c.session.last_will.msg = OFFLINE;
        c.session.last_will.qos = 1;
        c.session.last_will.retain = 1;
        c.session.keepalive = 60;
        c.network.disable_auto_reconnect = true;
        c.network.timeout_ms = 10000;
        c.task.priority = 1;
        c.task.stack_size = 8192;
        c.buffer.size = 6144; // um pedido inteiro com o tópico; acima de 4 KB vai para a PSRAM
        c.buffer.out_size = 4608;
        c.outbox.limit = OUTBOX_LIMIT;
        closed = false;
        why = State::LOST;
        client = esp_mqtt_client_init(&c);
        if (!client)
            return false;
        esp_mqtt_client_register_event(client, MQTT_EVENT_ANY, onEvent, this);
        if (esp_mqtt_client_start(client) == ESP_OK)
            return true;
        esp_mqtt_client_destroy(client);
        client = nullptr;
        return false;
    }

    void disconnect(bool farewell)
    {
        if (!client)
            return;
        // Saída limpa não dispara a última vontade: avisa o app por conta própria.
        if (farewell && o->sessionId.load())
            esp_mqtt_client_publish(client, will, "{\"v\":1,\"online\":false}", 0, 0, 1);
        o->sessionId = 0;
        esp_mqtt_client_destroy(client); // para a task dela antes de libertar
        client = nullptr;
        leaveGate();
        Outgoing m;
        while (xQueueReceive(out, &m, 0) == pdTRUE)
            free(m.data);
    }

    static void onEvent(void *arg, esp_event_base_t, int32_t id, void *data)
    {
        Impl *d = static_cast<Impl *>(arg);
        auto *e = static_cast<esp_mqtt_event_handle_t>(data);
        switch (id) {
        case MQTT_EVENT_CONNECTED: {
            uint32_t s;
            do
                s = esp_random();
            while (!s);
            esp_mqtt_client_subscribe(e->client, d->filter, 1);
            char on[96];
            snprintf(on, sizeof(on), "{\"v\":1,\"online\":true,\"sessao\":\"%08x\",\"fw\":\"%s\"}", (unsigned)s,
                     optstr(APP_VERSION));
            esp_mqtt_client_publish(e->client, d->will, on, 0, 1, 1);
            d->o->sessionId.store(s, std::memory_order_release);
            break;
        }
        case MQTT_EVENT_DATA:
            d->incoming(e);
            break;
        case MQTT_EVENT_ERROR: {
            const esp_mqtt_error_codes_t *x = e->error_handle;
            if (x->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
                d->why = (x->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
                          x->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED)
                             ? State::BAD_LOGIN
                             : State::NO_SERVER;
            else if (x->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
                d->why = certRefused(*x)          ? State::BAD_CERT
                         : d->o->sessionId.load()     ? State::LOST
                                                      : State::NO_SERVER;
            LOG_WARN("MQTT: error type=%d esp=0x%x tls=0x%x cert=0x%x refused=%d", (int)x->error_type,
                     (unsigned)x->esp_tls_last_esp_err, (unsigned)x->esp_tls_stack_err, (unsigned)x->esp_tls_cert_verify_flags,
                     (int)x->connect_return_code);
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            d->o->sessionId = 0;
            d->closed = true;
            break;
        default:
            break;
        }
    }

    void incoming(esp_mqtt_event_handle_t e)
    {
        Message m;
        // Retida = pedido velho guardado no servidor; em pedaços = maior que qualquer pedido válido.
        if (e->retain || e->data_len <= 0 || e->data_len != e->total_data_len || (size_t)e->data_len > MqttPolicy::MESSAGE_MAX ||
            !MqttPolicy::clientOfTopic(e->topic, (size_t)e->topic_len, cfg.user, m.cid))
            return;
        o->session(m.session);
        m.len = (size_t)e->data_len;
        m.data = (char *)bigAlloc(m.len);
        if (!m.data)
            return;
        memcpy(m.data, e->data, m.len);
        if (xQueueSend(in, &m, 0) != pdTRUE)
            free(m.data);
    }

    void logMemory()
    {
        const TaskHandle_t net = client ? xTaskGetHandle("mqtt_task") : nullptr;
        LOG_INFO("MQTT memory: stack min free ctl=%u net=%u, internal=%u bytes", (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                 net ? (unsigned)uxTaskGetStackHighWaterMark(net) : 0u, (unsigned)freeInternal());
        LOG_INFO("MQTT memory: PSRAM free=%u min=%u largest=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }

    static void taskMain(void *arg) { static_cast<Impl *>(arg)->run(); }

    void run()
    {
        uint32_t seen = 0, waitMs = 0, waitFrom = 0, retry = RETRY_FIRST_MS, startedMs = 0, loggedMs = 0;
        size_t before = 0;
        for (;;) {
            Outgoing m;
            if (xQueueReceive(out, &m, pdMS_TO_TICKS(100)) == pdTRUE) {
                if (client && m.session && m.session == o->sessionId.load()) {
                    char topic[72];
                    if (m.topic == Topic::ANSWER)
                        snprintf(topic, sizeof(topic), "fazenda/%s/gw/resposta/%s", cfg.user, m.cid);
                    else
                        snprintf(topic, sizeof(topic), "fazenda/%s/gw/resumo", cfg.user);
                    const bool answer = m.topic == Topic::ANSWER;
                    if (esp_mqtt_client_publish(client, topic, m.data, (int)m.len, answer ? 1 : 0, answer ? 0 : 1) < 0)
                        LOG_WARN("MQTT: %u bytes not sent", (unsigned)m.len);
                }
                free(m.data);
            }
            const uint32_t now = millis();
            if (generation.load() != seen) {
                disconnect(true); // ainda com o usuário antigo
                xSemaphoreTake(lock, portMAX_DELAY);
                cfg = wanted;
                seen = generation.load();
                xSemaphoreGive(lock);
                waitMs = 0;
                retry = RETRY_FIRST_MS;
            }
            if (!cfg.enabled) {
                set(State::OFF);
                continue;
            }
            if (waitMs && now - waitFrom >= waitMs)
                waitMs = 0;
            if (freeInternal() < MIN_INTERNAL && !waitMs) {
                LOG_WARN("MQTT: stopped, %u bytes of internal RAM free", (unsigned)freeInternal());
                disconnect(true);
                set(State::LOW_MEMORY);
                waitMs = LOW_MEMORY_WAIT_MS;
                waitFrom = millis();
                continue;
            }
            if (client) {
                if (o->sessionId.load() && !closed) {
                    if (gate) {
                        leaveGate();
                        LOG_INFO("MQTT: connected in %u ms, internal RAM %u -> %u", (unsigned)(now - startedMs), (unsigned)before,
                                 (unsigned)freeInternal());
                        loggedMs = now - IRRIGATION_MEMORY_LOG_MS;
                    }
                    set(State::ONLINE);
                    if (now - startedMs > STABLE_MS)
                        retry = RETRY_FIRST_MS;
                    if (now - loggedMs >= IRRIGATION_MEMORY_LOG_MS) {
                        loggedMs = now;
                        logMemory();
                    }
                    continue;
                }
                if (!closed && now - startedMs < CONNECT_LIMIT_MS)
                    continue;
                const State reason = why;
                disconnect(false);
                set(reason);
                waitMs = retry / 4 * 3 + esp_random() % (retry / 2); // ±25%: a frota não volta toda junta
                waitFrom = millis(); // disconnect() pode ter esperado segundos
                retry = retry * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry * 2;
                continue;
            }
            if (waitMs)
                continue;
            if (!wifi) {
                set(State::WAIT_WIFI);
                continue;
            }
            if (!clock) {
                set(State::WAIT_CLOCK);
                continue;
            }
            if (!TlsGate::tryEnter())
                continue;
            gate = true;
            set(State::CONNECTING);
#ifdef IRRIGATION_MQTT_PROBE // TEMP
            static bool probed = false;
            if (!probed) {
                probed = true;
                xTaskCreatePinnedToCore(probeTask, "probe", 10240, xTaskGetCurrentTaskHandle(), 1, nullptr, 0);
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            }
#endif
            startedMs = now;
            before = freeInternal();
            if (!connect()) {
                leaveGate();
                set(State::LOW_MEMORY);
                waitMs = LOW_MEMORY_WAIT_MS;
                waitFrom = now;
            }
        }
    }
};

void MqttLink::configure(const MqttConfig &c, uint32_t nodeNum)
{
    if (!d) {
        if (!c.enabled)
            return; // nunca ligado: não gasta RAM
        Impl *n = new (std::nothrow) Impl();
        if (!n)
            return;
        n->o = this;
        n->node = nodeNum;
        n->in = xQueueCreate(IN_SLOTS, sizeof(Message));
        n->out = xQueueCreate(OUT_SLOTS, sizeof(Outgoing));
        n->lock = xSemaphoreCreateMutex();
        if (!n->in || !n->out || !n->lock || xTaskCreatePinnedToCore(Impl::taskMain, "mqttctl", 4096, n, 1, nullptr, 0) != pdPASS) {
            if (n->in)
                vQueueDelete(n->in);
            if (n->out)
                vQueueDelete(n->out);
            if (n->lock)
                vSemaphoreDelete(n->lock);
            delete n;
            LOG_WARN("MQTT: could not start");
            st = State::LOW_MEMORY;
            return;
        }
        d = n;
    }
    xSemaphoreTake(d->lock, portMAX_DELAY);
    d->wanted = c;
    d->generation++;
    xSemaphoreGive(d->lock);
}

void MqttLink::tick(bool wifiUp, bool clockOk)
{
    if (!d)
        return;
    d->wifi = wifiUp;
    d->clock = clockOk;
}

bool MqttLink::receive(Message &out)
{
    return d && xQueueReceive(d->in, &out, 0) == pdTRUE;
}

void MqttLink::freeMessage(Message &m)
{
    free(m.data);
    m.data = nullptr;
}

bool MqttLink::send(Topic t, const char *cid, const char *data, size_t len)
{
    const uint32_t s = sessionId.load();
    if (!d || !s)
        return false;
    Outgoing m{};
    m.topic = t;
    m.session = s;
    m.len = len;
    snprintf(m.cid, sizeof(m.cid), "%s", cid);
    m.data = (char *)bigAlloc(len);
    if (!m.data)
        return false;
    memcpy(m.data, data, len);
    if (xQueueSend(d->out, &m, 0) == pdTRUE)
        return true;
    free(m.data);
    return false;
}
#else
void MqttLink::configure(const MqttConfig &, uint32_t) {}
void MqttLink::tick(bool, bool) {}
bool MqttLink::receive(Message &)
{
    return false;
}
void MqttLink::freeMessage(Message &) {}
bool MqttLink::send(Topic, const char *, const char *, size_t)
{
    return false;
}
#endif
