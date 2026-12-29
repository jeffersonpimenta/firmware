#pragma once
// IrrigationGateway — Agregado das 6 tabelas/engines do lado gateway (Fase 4, Task 6).
// Decisão §1: este header é só um agregado; toda a lógica condicional vive em IrrigationModule.
// Os membros são públicos para que o módulo acesse diretamente sem getters desnecessários.

#include "modules/irrigation/CommandTracker.h"
#include "modules/irrigation/GatewayTables.h"
#include "modules/irrigation/HydraulicGroupEngine.h"
#include "modules/irrigation/HydraulicGroupTable.h"
#include "modules/irrigation/InterlockEngine.h"
#include "modules/irrigation/InterlockTable.h"
#include "modules/irrigation/LevelControlEngine.h"
#include "modules/irrigation/LevelControlTable.h"
#include "modules/irrigation/OpenGate.h"
#include "modules/irrigation/ProgramScheduler.h"
#include "modules/irrigation/RemoteButtonTable.h"
#include "modules/irrigation/SensorNameTable.h"
#include "modules/irrigation/StationMonitor.h"
#include "modules/irrigation/StationTelemetryCache.h"
#include "modules/irrigation/WeatherConfig.h"
#include "modules/irrigation/WeatherForecast.h"
#include "modules/irrigation/WeatherRuleTable.h"
#include "modules/irrigation/ZoneFeedback.h"
#include "modules/irrigation/ZoneUsage.h"

struct IrrigationGateway {
    ZoneTable zones;
    StationRegistry stations;
    ProgramScheduler scheduler;
    CommandTracker tracker;
    StationMonitor monitor;
    AlertCenter alerts;
    StationTelemetryCache telemetry;
    // Fase 6b: motor de intertravamentos e controle de abertura simultânea.
    InterlockTable interlocks;
    InterlockEngine interlockEngine;
    OpenGate openGate;
    CloseQueue closeQueue; // "fechar tudo" do painel
    ZoneTimers zoneTimers; // prazo de fechamento das zonas remotas
    // Fase 6b Task 18: nomes de sensores configurados pelo operador via painel.
    SensorNameTable sensorNames;
    ZoneUsage usage; // horas e partidas de cada zona
    // Fase 7a: grupos hidráulicos (bomba/válvula) — orquestração + config.
    HydraulicGroupTable groups;
    HydraulicGroupEngine groupEngine;
    // Controle de nível por boia (enchimento automático).
    LevelControlTable levels;
    LevelControlEngine levelEngine;
    // Supressão por previsão meteorológica (Open-Meteo).
    WeatherConfig weatherConfig;
    WeatherRuleTable weatherRules;
    WeatherCache weatherCache; // RAM; preenchido pelo WeatherClient
    // Modo Remoto: tabela de associações botoeira→saída (Task 6).
    RemoteButtonTable remoteButtons;
};
