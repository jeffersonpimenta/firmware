// Bench build for a Seeed XIAO ESP32-S3 + Wio-SX1262 with nothing wired to its pins: the irrigation gateway and its web
// panel run for hours while test/irrigation_sim/board_soak.py loads them. Not for a farm: the key below is the simulator's.
#pragma once

#define HAS_GPS 0
#define LED_POWER 48
#define LED_STATE_ON 1
#define BUTTON_PIN 21
#define BUTTON_NEED_PULLUP

#define USE_SX1262
#define LORA_MISO 8
#define LORA_SCK 7
#define LORA_MOSI 9
#define LORA_CS 41
#define LORA_RESET 42
#define LORA_DIO1 39
#define SX126X_CS LORA_CS
#define SX126X_DIO1 LORA_DIO1
#define SX126X_BUSY 40
#define SX126X_RESET LORA_RESET
#define SX126X_DIO2_AS_RF_SWITCH
#define SX126X_RXEN 38
#define SX126X_TXEN RADIOLIB_NC
#define SX126X_DIO3_TCXO_VOLTAGE 1.8

#define IRRIGATION_NUM_VALVES 2
#define IRRIGATION_PIN_VALVE0_A 1
#define IRRIGATION_PIN_VALVE0_B 2
#define IRRIGATION_PIN_VALVE1_A 3
#define IRRIGATION_PIN_VALVE1_B 4
#define IRRIGATION_PIN_GPO0 5
#define IRRIGATION_PIN_GPO1 6
#define IRRIGATION_PIN_LED 48

#define IRRIGATION_MEMORY_LOG_MS 60000

// The farm board is an ESP32-S3-WROOM-1-N16R2: leave the firmware its 2 MB of PSRAM, and its node limit of a 16 MB flash.
#ifndef IRRIGATION_BENCH_NO_PSRAM
#define IRRIGATION_BENCH_PSRAM_KB 2048
#ifndef MAX_NUM_NODES
#define MAX_NUM_NODES 250
#endif
#endif

// Authority of the test MQTT server on the PC, never in git. Without it only public authorities are trusted.
#if __has_include("bench_mqtt_ca.h")
#include "bench_mqtt_ca.h"
#endif

#define USERPREFS_CONFIG_LORA_REGION meshtastic_Config_LoRaConfig_RegionCode_ANZ
#define USERPREFS_LORACONFIG_USE_PRESET true
#define USERPREFS_LORACONFIG_MODEM_PRESET meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST
#define USERPREFS_LORACONFIG_TX_POWER 30
#define USERPREFS_LORACONFIG_CHANNEL_NUM 20
#define USERPREFS_CONFIG_LORA_HOP_LIMIT 4
#define USERPREFS_CONFIG_DEVICE_ROLE meshtastic_Config_DeviceConfig_Role_CLIENT
#define USERPREFS_CONFIG_DEVICE_REBROADCAST_MODE meshtastic_Config_DeviceConfig_RebroadcastMode_ALL
#define USERPREFS_CHANNELS_TO_WRITE 1
#define USERPREFS_CHANNEL_0_NAME "irriga"
#define USERPREFS_CHANNEL_0_PRECISION 0
#define USERPREFS_CHANNEL_0_IS_MUTED false
#define USERPREFS_CHANNEL_0_UPLINK_ENABLED false
#define USERPREFS_CHANNEL_0_DOWNLINK_ENABLED false
#define USERPREFS_CHANNEL_0_PSK                                                                                                  \
    {                                                                                                                            \
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32    \
    }
