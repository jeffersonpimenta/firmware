#pragma once
#include "modules/irrigation/WeatherForecast.h"

// Interpreta a resposta JSON da Open-Meteo (terminada em zero). false = resposta incompleta; `out` intacto.
bool parseWeather(const char *body, WeatherCache &out);
