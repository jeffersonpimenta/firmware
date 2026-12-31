#pragma once

#include "PhoneAPI.h"
#include "concurrency/OSThread.h"
#include <Arduino.h>
#include <functional>

#if !MESHTASTIC_EXCLUDE_WEBSERVER

void initWebServer();
void createSSLCert();

// Setado pelo portal AP de irrigação: mantém o web server ativo mesmo com WiFi Meshtastic desligado.
extern volatile bool webServerPortalMode;

class WebServerThread : private concurrency::OSThread
{
  private:
    uint32_t lastActivityTime = 0;

  public:
    WebServerThread();
    uint32_t requestRestart = 0;
    void markActivity();
    // Força habilitar a thread (usado pelo portal AP, que roda o web server sem WiFi Meshtastic).
    void enable();

    /// Run on the next loop pass instead of waiting out the idle interval.
    void wake() { setIntervalFromNow(0); }

  protected:
    virtual int32_t runOnce() override;
    int32_t getAdaptiveInterval();
};

extern WebServerThread *webServerThread;

#else
// Stub implementations when web server is excluded
inline void initWebServer() {}
inline void createSSLCert() {}

class WebServerThread
{
  public:
    WebServerThread() {}
    uint32_t requestRestart = 0;
    void markActivity() {}
    void wake() {}
};

inline WebServerThread *webServerThread = nullptr;

#endif
