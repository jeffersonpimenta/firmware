#include "modules/irrigation/WeatherClient.h"
#include "configuration.h" // LOG_*, ARCH_ESP32
#include "modules/irrigation/TlsGate.h"
#include "modules/irrigation/WeatherParse.h"

#if defined(ARCH_ESP32)
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <string.h>
#if __has_include(<WiFiClientSecure.h>)
#include <WiFiClientSecure.h>
#define WEATHER_HAS_TLS 1
#endif

static const char *OM_HOST = "api.open-meteo.com";
static constexpr uint32_t TASK_STACK = 10240; // handshake TLS + parser
static constexpr int32_t CONNECT_TIMEOUT_MS = 6000;
static constexpr uint32_t HANDSHAKE_TIMEOUT_S = 10;
static constexpr uint32_t READ_TIMEOUT_MS = 8000;
static constexpr size_t BODY_MAX = 8192; // resposta real: ~2,7 KB
// O handshake precisa de ~45 KB; abaixo disto a falha de alocação atingiria o resto do firmware.
#if defined(CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC)
// O TLS aloca na PSRAM: da RAM interna saem a pilha da task (10 KB) e os sockets.
static constexpr size_t MIN_FREE_HEAP = 30000;
static constexpr size_t MIN_FREE_BLOCK = 12000;
#else
static constexpr size_t MIN_FREE_HEAP = 65000;
static constexpr size_t MIN_FREE_BLOCK = 18000;
#endif
#endif

#if defined(WEATHER_HAS_TLS)
// Raízes da Let's Encrypt (ISRG Root X1 até 2035-06, X2 até 2040-09), emissora do certificado da API.
static const char OM_ROOT_CA[] = R"PEM(
-----BEGIN CERTIFICATE-----
MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw
TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh
cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4
WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu
ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY
MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc
h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+
0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U
A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW
T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH
B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC
B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv
KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn
OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn
jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw
qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI
rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV
HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq
hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL
ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ
3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK
NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5
ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur
TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC
jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc
oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq
4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA
mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d
emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIICGzCCAaGgAwIBAgIQQdKd0XLq7qeAwSxs6S+HUjAKBggqhkjOPQQDAzBPMQsw
CQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJuZXQgU2VjdXJpdHkgUmVzZWFyY2gg
R3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBYMjAeFw0yMDA5MDQwMDAwMDBaFw00
MDA5MTcxNjAwMDBaME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBT
ZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgyMHYw
EAYHKoZIzj0CAQYFK4EEACIDYgAEzZvVn4CDCuwJSvMWSj5cz3es3mcFDR0HttwW
+1qLFNvicWDEukWVEYmO6gbf9yoWHKS5xcUy4APgHoIYOIvXRdgKam7mAHf7AlF9
ItgKbppbd9/w+kHsOdx1ymgHDB/qo0IwQDAOBgNVHQ8BAf8EBAMCAQYwDwYDVR0T
AQH/BAUwAwEB/zAdBgNVHQ4EFgQUfEKWrt5LSDv6kviejM9ti6lyN5UwCgYIKoZI
zj0EAwMDaAAwZQIwe3lORlCEwkSHRhtFcP9Ymd70/aTSVaYgLXTWNLxBo1BfASdW
tL4ndQavEi51mI38AjEAi/V3bNTIZargCyzuFJ0nN6T5U6VR5CmD1/iQMVtCnwr1
/q4AaOeMSQ+2b1tbFfLn
-----END CERTIFICATE-----
)PEM";

// HTTP/1.0: o servidor responde sem chunked e fecha a ligação no fim do corpo.
static const char *httpsGet(const char *path, char *body, size_t cap)
{
    WiFiClientSecure client;
    client.setCACert(OM_ROOT_CA);
    client.setHandshakeTimeout(HANDSHAKE_TIMEOUT_S);
    if (!client.connect(OM_HOST, 443, CONNECT_TIMEOUT_MS))
        return "TLS connect failed";
    client.printf("GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, OM_HOST);

    size_t n = 0;
    const uint32_t t0 = millis();
    while ((client.connected() || client.available()) && n < cap - 1) {
        int r = client.available() ? client.read((uint8_t *)body + n, cap - 1 - n) : 0;
        if (r > 0)
            n += (size_t)r;
        else if (millis() - t0 > READ_TIMEOUT_MS)
            return "read timeout";
        else
            vTaskDelay(pdMS_TO_TICKS(20));
    }
    client.stop();
    body[n] = '\0';
    if (n >= cap - 1)
        return "response too large";
    if (strncmp(body, "HTTP/1.", 7) != 0 || strncmp(body + 8, " 200", 4) != 0)
        return "HTTP status not 200";
    const char *data = strstr(body, "\r\n\r\n");
    if (!data)
        return "truncated headers";
    memmove(body, data + 4, strlen(data + 4) + 1);
    return nullptr;
}
#endif // WEATHER_HAS_TLS

#if defined(ARCH_ESP32)
void WeatherClient::fetch()
{
#if defined(WEATHER_HAS_TLS)
    char *body = (char *)malloc(BODY_MAX);
    if (!body) {
        error = "no memory for response";
        return;
    }
    error = httpsGet(path, body, BODY_MAX);
    result = WeatherCache{};
    if (!error && !parseWeather(body, result))
        error = "unexpected response";
    free(body);
#else
    error = "TLS not available in this build";
#endif
}
#endif // ARCH_ESP32

void WeatherClient::taskMain(void *self)
{
#if defined(ARCH_ESP32)
    WeatherClient *c = static_cast<WeatherClient *>(self);
    c->fetch(); // objetos locais destruídos antes do vTaskDelete, que não retorna
    TlsGate::leave();
    c->state.store(State::DONE, std::memory_order_release);
    vTaskDelete(nullptr);
#else
    (void)self;
#endif
}

bool WeatherClient::startPoll(const WeatherConfig &cfg)
{
#if defined(ARCH_ESP32)
    if (state.load(std::memory_order_acquire) != State::IDLE)
        return true; // já em curso
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < MIN_FREE_HEAP || heap_caps_get_largest_free_block(caps) < MIN_FREE_BLOCK) {
        LOG_WARN("Weather: poll skipped, low heap (free=%u largest=%u)", (unsigned)heap_caps_get_free_size(caps),
                 (unsigned)heap_caps_get_largest_free_block(caps));
        return false;
    }
    if (!TlsGate::tryEnter()) { // o acesso remoto está a conectar: fica para um próximo tick
        schedule.request();
        return true;
    }
    snprintf(path, sizeof(path),
             "/v1/forecast?latitude=%.5f&longitude=%.5f"
             "&current=temperature_2m,relative_humidity_2m,precipitation,wind_gusts_10m"
             "&hourly=precipitation,precipitation_probability,soil_moisture_0_to_1cm"
             "&daily=temperature_2m_max,temperature_2m_min,wind_gusts_10m_max,et0_fao_evapotranspiration"
             "&past_hours=24&forecast_hours=13&timezone=auto",
             (double)cfg.latE7 / 1e7, (double)cfg.lonE7 / 1e7);
    state.store(State::RUNNING, std::memory_order_release);
    if (xTaskCreatePinnedToCore(taskMain, "weather", TASK_STACK, this, 1, nullptr, 0) != pdPASS) {
        state.store(State::IDLE, std::memory_order_release);
        TlsGate::leave();
        LOG_WARN("Weather: could not start poll task");
        return false;
    }
    return true;
#else
    (void)cfg;
    return false;
#endif
}

void WeatherClient::requestPoll(bool newPlace)
{
    schedule.request();
    if (newPlace && state.load(std::memory_order_acquire) != State::IDLE)
        discard = true;
}

bool WeatherClient::tick(const WeatherConfig &cfg, uint32_t nowLocalSecs, bool staUp, WeatherCache &out)
{
#if defined(ARCH_ESP32)
    if (state.load(std::memory_order_acquire) == State::DONE) {
        if (discard) { // a agenda segue pendente: o próximo tick consulta o local novo
            discard = false;
            state.store(State::IDLE, std::memory_order_release);
            return false;
        }
        const bool ok = (error == nullptr);
        if (ok) {
            out = result;
            out.valid = true;
            out.isMock = false;
            out.fetchEpoch = nowLocalSecs;
        } else {
            LOG_WARN("Weather: %s", error);
            out.isMock = true;
        }
        schedule.onResult(ok, millis());
        state.store(State::IDLE, std::memory_order_release);
        return ok;
    }
    if (!cfg.enabled || !staUp || nowLocalSecs == 0)
        return false;
    if (state.load(std::memory_order_acquire) == State::IDLE &&
        schedule.due(nowLocalSecs, millis(), cfg.pollHourA, cfg.pollHourB) && !startPoll(cfg))
        schedule.onResult(false, millis());
#else
    (void)cfg;
    (void)nowLocalSecs;
    (void)staUp;
    (void)out;
#endif
    return false;
}
