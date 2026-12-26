// Placa hardware/Irrigacao_mesh: ESP32-WROOM-32 (4 MB) + Heltec HT-RA62 (SX1262).
#pragma once

// GPIO2, 12 e 15 são pinos de strapping: não acrescentar pull-up externo ao GPIO12 (muda a tensão da flash).
#define HAS_GPS 0

#define I2C_SDA 21
#define I2C_SCL 22
#define PCF8563_RTC 0x51 // módulo opcional no conector de RTC

#define USE_SX1262
#define LORA_SCK 5
#define LORA_MISO 19
#define LORA_MOSI 27
#define SX126X_CS 18
#define SX126X_RESET 23
#define SX126X_BUSY 14
#define SX126X_DIO1 26
#define SX126X_DIO2_AS_RF_SWITCH
#define SX126X_DIO3_TCXO_VOLTAGE 1.8
#define SX126X_TXEN RADIOLIB_NC
#define SX126X_RXEN RADIOLIB_NC
#define SX126X_MAX_POWER 22
#define LORA_CS SX126X_CS
#define LORA_DIO1 SX126X_DIO1

#define BATTERY_PIN 34 // ADC1: continua legível com o WiFi ligado
#define ADC_CHANNEL ADC_CHANNEL_6
#define ADC_MULTIPLIER 5.10 // divisor 160k / 39k

#define IRRIGATION_NUM_VALVES 2
#define IRRIGATION_PIN_VALVE0_A 16
#define IRRIGATION_PIN_VALVE0_B 17
#define IRRIGATION_PIN_VALVE1_A 4
#define IRRIGATION_PIN_VALVE1_B 13
#define IRRIGATION_PIN_DIN0 35 // optoacopladores com pull-up externo
#define IRRIGATION_PIN_DIN1 36
#define IRRIGATION_PIN_DIN2 39
#define IRRIGATION_PIN_DIN3 15
#define IRRIGATION_DIN_ACTIVE_LOW 0x0F
#define IRRIGATION_PIN_GPO0 2
#define IRRIGATION_PIN_GPO1 12
#define IRRIGATION_PIN_SENSOR0 32
#define IRRIGATION_PIN_SENSOR1 33
#define IRRIGATION_PIN_BTN 0
#define IRRIGATION_PIN_LED 25
