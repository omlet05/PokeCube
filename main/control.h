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
#define CONTROL_OP_GET_RUNTIME_STATS  0x09
#define CONTROL_OP_ADVERTISE_START     0x0B
#define CONTROL_OP_ADVERTISE_STOP      0x0C
#define CONTROL_OP_RESTART             0x06
#define CONTROL_OP_GET_LED_STATE       0x07
#define CONTROL_OP_GET_DEVICE_INFO     0x13

#define CONTROL_STATUS_OK               0x00
#define CONTROL_STATUS_ERR_UNKNOWN_OPCODE 0x01
#define CONTROL_STATUS_ERR_MALFORMED  0x02
#define CONTROL_STATUS_ERR_INTERNAL     0x05

#define CONTROL_EVENT_GAME_CONNECTED    0x01
#define CONTROL_EVENT_GAME_DISCONNECTED 0x02

// register the control GATT profile (call once after esp_bluedroid_enable)
void control_init(void);

// send a game event notification on the event characteristic (no-op if nobody subscribed)
void control_emit_event(uint8_t type);

// route control-profile events from the main GATTS handler; returns true if handled
bool control_route_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                         esp_ble_gatts_cb_param_t *param);

#endif
