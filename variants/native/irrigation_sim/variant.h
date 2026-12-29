// Pin map and factory config of the simulated irrigation node. Pins follow hardware/Irrigacao_mesh
// (variants/esp32/custom_irrigation/board_mesh_wroom.h); the network key is a test key.
#define HAS_SCREEN 0
#define HAS_GPS 0
#define HAS_TRAFFIC_MANAGEMENT 0
#define HAS_VARIABLE_HOPS 0
#define MAX_RX_TOPHONE 2 // 8 on the board: with no phone the queue stays full, and here it must fill before the soak measures
#define MAX_NUM_NODES 120

#define IRRIGATION_NUM_VALVES 2
#define IRRIGATION_PIN_VALVE0_A 16
#define IRRIGATION_PIN_VALVE0_B 17
#define IRRIGATION_PIN_VALVE1_A 4
#define IRRIGATION_PIN_VALVE1_B 13
#define IRRIGATION_PIN_DIN0 35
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
