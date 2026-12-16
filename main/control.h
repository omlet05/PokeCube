#ifndef CONTROL_H
#define CONTROL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_gatts_api.h"

// Companion app control service (compatible with shortcuts/pgpemu companion app)
// Service bbe87709-5b89-4433-ab7f-8b8eef0d8e40
//   command  ...41 (write)    request  = [opcode][payload]
//   response ...42 (indicate) response = [status][opcode][payload]
//   event    ...43 (notify)   event    = [seq][type][slot]

#define CONTROL_OP_HELP                 0x01
#define CONTROL_OP_GET_GLOBAL_SETTINGS  0x02
#define CONTROL_OP_SAVE_SETTINGS       0x03
#define CONTROL_OP_RESTART             0x06
#define CONTROL_OP_GET_LED_STATE       0x07
#define CONTROL_OP_CYCLE_LOG_LEVEL     0x08
#define CONTROL_OP_GET_RUNTIME_STATS   0x09
#define CONTROL_OP_GET_TASK_LIST       0x0A
#define CONTROL_OP_ADVERTISE_START     0x0B
#define CONTROL_OP_ADVERTISE_STOP      0x0C
#define CONTROL_OP_GET_CLIENT_STATES   0x0D
#define CONTROL_OP_RESET_CLIENT_STATES 0x0E
#define CONTROL_OP_SET_MAX_CONNECTIONS 0x0F
#define CONTROL_OP_TOGGLE_AUTOSPIN     0x10
#define CONTROL_OP_TOGGLE_AUTOCATCH    0x11
#define CONTROL_OP_GET_CLIENT_SUMMARY  0x12
#define CONTROL_OP_GET_DEVICE_INFO     0x13
#define CONTROL_OP_SET_AUTOSPIN        0x14
#define CONTROL_OP_SET_AUTOCATCH       0x15
#define CONTROL_OP_SET_LOG_LEVEL       0x16
#define CONTROL_OP_FORGET_PAIRINGS    0x18
#define CONTROL_OP_LIST_KNOWN_DEVICES  0x1D
#define CONTROL_OP_RENAME_KNOWN_DEVICE 0x1E
#define CONTROL_OP_FORGET_KNOWN_DEVICE 0x1F
#define CONTROL_OP_GET_LIFETIME_STATS  0x20
#define CONTROL_OP_RESET_LIFETIME_STATS 0x21
#define CONTROL_OP_GET_CRASH_REPORT   0x22
#define CONTROL_OP_CLEAR_CRASH_REPORT  0x23
#define CONTROL_OP_SET_CATCH_MODE     0x24
#define CONTROL_OP_SET_LED_ENABLED    0x25
#define CONTROL_OP_GET_BATTERY        0x26
#define CONTROL_OP_PROVISION_SECRETS  0x17
#define CONTROL_OP_OTA_BEGIN          0x19
#define CONTROL_OP_OTA_DATA           0x1A
#define CONTROL_OP_OTA_END            0x1B
#define CONTROL_OP_OTA_ABORT          0x1C

#define CONTROL_STATUS_OK               0x00
#define CONTROL_STATUS_ERR_UNKNOWN_OPCODE 0x01
#define CONTROL_STATUS_ERR_MALFORMED  0x02
#define CONTROL_STATUS_ERR_INTERNAL     0x05

#define CONTROL_EVENT_GAME_CONNECTED    0x01
#define CONTROL_EVENT_GAME_DISCONNECTED 0x02

// persisted companion settings (NVS namespace "ctrl", blob "settings")
typedef struct {
    uint8_t log_level;
    uint8_t adv_enabled;
    uint8_t max_connections;
    uint8_t led_enabled;
    uint8_t autospin;
    uint8_t catch_mode;
} control_settings_t;

const control_settings_t *control_get_settings(void);

// replace persisted settings (clamped) and apply side effects (advertising on/off)
void control_set_settings(const control_settings_t *s);

// implemented in pgpemu.c — show the on-device settings overlay for a few seconds
void ui_show_settings_overlay(void);

// register the control GATT profile (call once after esp_bluedroid_enable)
void control_init(void);

// send a game event notification on the event characteristic (no-op if nobody subscribed)
void control_emit_event(uint8_t type);

// route control-profile events from the main GATTS handler; returns true if handled
bool control_route_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                         esp_ble_gatts_cb_param_t *param);

#endif
