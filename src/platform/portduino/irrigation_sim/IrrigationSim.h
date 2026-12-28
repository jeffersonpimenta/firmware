#pragma once
// Bench hooks for the irrigation simulator (env native-irrigation-sim, test/irrigation_sim). Every node is one process
// whose clock, pins, radio and HTTP requests come from the bench over a socket. Compiled out everywhere else.
#ifdef IRRIGATION_SIM
#include "mesh/generated/meshtastic/mesh.pb.h"
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

namespace irrigationSim
{
void setup(); // from portduinoSetup()
void setInput(uint8_t pin, bool high);
void transmit(const uint8_t *frame, size_t len, uint32_t airtimeMs, float mhz);
uint16_t batteryCentiV(); // 0 = no battery reading
bool channelBusy();       // another node is on the air
bool startTimer(void (*cb)(void *), void *arg, uint64_t us);
} // namespace irrigationSim

// The part of esp_timer and the FreeRTOS critical sections that GpioValveDriver uses. A callback runs at its own
// simulated time, between two instructions of the main loop that wait, as the timer task does on the ESP32.
#define ESP_OK 0
typedef int gpio_num_t;
struct esp_timer_create_args_t {
    void (*callback)(void *);
    void *arg;
    const char *name;
};
typedef esp_timer_create_args_t *esp_timer_handle_t;
inline int esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    *out = new esp_timer_create_args_t(*args);
    return ESP_OK;
}
inline int esp_timer_start_once(esp_timer_handle_t t, uint64_t us)
{
    return irrigationSim::startTimer(t->callback, t->arg, us) ? ESP_OK : -1;
}
inline void gpio_set_level(gpio_num_t pin, uint32_t level)
{
    digitalWrite(pin, level ? HIGH : LOW);
}
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(mux) (void)(mux)
#define portEXIT_CRITICAL(mux) (void)(mux)
#endif
