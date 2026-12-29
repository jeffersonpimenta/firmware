#pragma once
#if !MESHTASTIC_EXCLUDE_WEBSERVER
#include <HTTPServer.hpp>

// Registra as rotas /api/gateway/* no HTTPServer do Meshtastic (chamado uma vez
// por servidor em ContentHandler::registerHandlers). Guardado por MESHTASTIC_EXCLUDE_WEBSERVER
// para que o build nativo (que exclui o webserver) veja uma TU vazia.
void registerIrrigationHandlers(httpsserver::HTTPServer *server);

class ApiExchange;
// A mesma API sem servidor web (acesso remoto). `route` sem o prefixo /api/gateway/. false = rota inexistente.
bool irrigationApiCall(const char *route, bool post, ApiExchange &x);
#endif
