#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_bt_main.h"
#include "control.h"
#include "pgpemu.h"

#define CONTROL_TAG "CONTROL"
#define CONTROL_APP_ID 0x56

// 128-bit UUIDs, little-endian byte order (lead byte first), base shared with pgpemu.c
static const uint8_t uuid_base[15] = { 0x8e, 0x0d, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x09, 0x77, 0xe8, 0xbb };
static uint8_t GATTS_SERVICE_UUID_CONTROL[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_COMMAND[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_RESPONSE[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_EVENT[ESP_UUID_LEN_128];

static const uint16_t primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t character_client_config_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;

enum {
    IDX_CONTROL_SVC,
    IDX_CHAR_CONTROL_COMMAND,
    IDX_CHAR_CONTROL_COMMAND_VAL,
    IDX_CHAR_CONTROL_RESPONSE,
    IDX_CHAR_CONTROL_RESPONSE_VAL,
    IDX_CHAR_CONTROL_RESPONSE_CFG,
    IDX_CHAR_CONTROL_EVENT,
    IDX_CHAR_CONTROL_EVENT_VAL,
    IDX_CHAR_CONTROL_EVENT_CFG,
    IDX_CONTROL_LAST,
};

static uint16_t control_handle_table[IDX_CONTROL_LAST];
static esp_gatt_if_t control_gatts_if = ESP_GATT_IF_NONE;
static uint8_t event_seq = 0;
static uint8_t control_char_value[512];
static uint16_t control_cfg_value = 0;   // response CCCD
static uint16_t control_event_cfg = 0;    // event CCCD

extern uint32_t calculate_battery(void);   // from pgpemu.c, returns battery mV
extern uint8_t battery_char_value[1];
extern uint8_t charging;
extern int8_t device;
extern const esp_ble_adv_params_t adv_params;

static const esp_gatts_attr_db_t control_gatt_db[IDX_CONTROL_LAST] = {
    [IDX_CONTROL_SVC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&primary_service_uuid, ESP_GATT_PERM_READ,
          sizeof(GATTS_SERVICE_UUID_CONTROL), sizeof(GATTS_SERVICE_UUID_CONTROL), GATTS_SERVICE_UUID_CONTROL }
    },
    [IDX_CHAR_CONTROL_COMMAND] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t[]){ ESP_GATT_CHAR_PROP_BIT_WRITE } }
    },
    [IDX_CHAR_CONTROL_COMMAND_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_CONTROL_COMMAND, ESP_GATT_PERM_WRITE,
          sizeof(control_char_value), sizeof(control_char_value), control_char_value }
    },
    [IDX_CHAR_CONTROL_RESPONSE] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t[]){ ESP_GATT_CHAR_PROP_BIT_INDICATE } }
    },
    [IDX_CHAR_CONTROL_RESPONSE_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_CONTROL_RESPONSE, ESP_GATT_PERM_READ,
          sizeof(control_char_value), sizeof(control_char_value), control_char_value }
    },
    [IDX_CHAR_CONTROL_RESPONSE_CFG] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
          sizeof(uint16_t), sizeof(uint16_t), (uint8_t *)&control_cfg_value }
    },
    [IDX_CHAR_CONTROL_EVENT] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t[]){ ESP_GATT_CHAR_PROP_BIT_NOTIFY } }
    },
    [IDX_CHAR_CONTROL_EVENT_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, (uint8_t *)GATTS_CHAR_UUID_CONTROL_EVENT, ESP_GATT_PERM_READ,
          sizeof(control_char_value), sizeof(control_char_value), control_char_value }
    },
    [IDX_CHAR_CONTROL_EVENT_CFG] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
          sizeof(uint16_t), sizeof(uint16_t), (uint8_t *)&control_event_cfg }
    },
};

static void control_send_response(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                  uint8_t status, uint8_t opcode,
                                  const uint8_t *payload, uint16_t len) {
    uint8_t frame[514];
    if (len > 511) len = 511;
    frame[0] = status;
    frame[1] = opcode;
    if (len) memcpy(frame + 2, payload, len);
    esp_ble_gatts_send_indicate(gatts_if, conn_id,
                                control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL],
                                len + 2, frame, true); // true = indication (needs confirm)
}

static void control_handle_command(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                   const uint8_t *data, uint16_t len) {
    if (len < 1) return;
    uint8_t opcode = data[0];
    const uint8_t *payload = data + 1;
    uint16_t plen = len - 1;
    uint8_t resp[256];
    uint16_t rlen = 0;
    uint8_t status = CONTROL_STATUS_OK;

    switch (opcode) {
        case CONTROL_OP_HELP: {
            // list supported opcodes
            static const uint8_t ops[] = {
                CONTROL_OP_HELP, CONTROL_OP_GET_GLOBAL_SETTINGS, CONTROL_OP_RESTART,
                CONTROL_OP_GET_LED_STATE, CONTROL_OP_GET_RUNTIME_STATS,
                CONTROL_OP_ADVERTISE_START, CONTROL_OP_ADVERTISE_STOP, CONTROL_OP_GET_DEVICE_INFO
            };
            memcpy(resp, ops, sizeof(ops));
            rlen = sizeof(ops);
            break;
        }
        case CONTROL_OP_GET_GLOBAL_SETTINGS: {
            // minimal settings blob (zeros = defaults)
            memset(resp, 0, 8);
            rlen = 8;
            break;
        }
        case CONTROL_OP_GET_LED_STATE: {
            resp[0] = 0; // led off (no user LED on this board)
            rlen = 1;
            break;
        }
        case CONTROL_OP_GET_RUNTIME_STATS: {
            uint32_t vbat = calculate_battery();
            uint32_t uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            // uptime s (LE u32), battery mV (LE u16), battery % (u8), charging (u8)
            resp[0] = uptime_s & 0xff; resp[1] = (uptime_s >> 8) & 0xff;
            resp[2] = (uptime_s >> 16) & 0xff; resp[3] = (uptime_s >> 24) & 0xff;
            resp[4] = vbat & 0xff; resp[5] = (vbat >> 8) & 0xff;
            resp[6] = battery_char_value[0];
            resp[7] = charging ? 1 : 0;
            rlen = 8;
            break;
        }
        case CONTROL_OP_GET_DEVICE_INFO: {
            // fixed prefix then version string, like the reference firmware
            const char *ver = "Sulpog-ESP32S3";
            resp[0] = 0x0c; resp[1] = 0x04; resp[2] = 0x03; resp[3] = 0x05;
            memset(resp + 4, 0, 12);
            size_t vlen = strlen(ver);
            if (vlen > 200) vlen = 200;
            memcpy(resp + 16, ver, vlen);
            rlen = 16 + vlen;
            break;
        }
        case CONTROL_OP_ADVERTISE_START:
            esp_ble_gap_start_advertising(&adv_params);
            break;
        case CONTROL_OP_ADVERTISE_STOP:
            esp_ble_gap_stop_advertising();
            break;
        case CONTROL_OP_RESTART:
            control_send_response(gatts_if, conn_id, status, opcode, NULL, 0);
            vTaskDelay(200 / portTICK_PERIOD_MS);
            esp_restart();
            return;
        default:
            status = CONTROL_STATUS_ERR_UNKNOWN_OPCODE;
            break;
    }
    control_send_response(gatts_if, conn_id, status, opcode, resp, rlen);
}

static void control_gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                                        esp_ble_gatts_cb_param_t *param) {
    switch (event) {
        case ESP_GATTS_REG_EVT:
            control_gatts_if = gatts_if;
            esp_ble_gatts_create_attr_tab(control_gatt_db, gatts_if, IDX_CONTROL_LAST, 0);
            break;
        case ESP_GATTS_CREAT_ATTR_TAB_EVT: {
            if (param->add_attr_tab.status != ESP_GATT_OK) {
                ESP_LOGE(CONTROL_TAG, "create attr table failed, status=%x", param->add_attr_tab.status);
                break;
            }
            memcpy(control_handle_table, param->add_attr_tab.handles, sizeof(control_handle_table));
            esp_ble_gatts_start_service(control_handle_table[IDX_CONTROL_SVC]);
            ESP_LOGI(CONTROL_TAG, "control service started");
            break;
        }
        case ESP_GATTS_WRITE_EVT: {
            uint16_t handle = param->write.handle;
            if (handle == control_handle_table[IDX_CHAR_CONTROL_COMMAND_VAL]) {
                control_handle_command(gatts_if, param->write.conn_id, param->write.value, param->write.len);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_RESPONSE_CFG]) {
                if (param->write.len == 2) control_cfg_value = param->write.value[0] | (param->write.value[1] << 8);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_EVENT_CFG]) {
                if (param->write.len == 2) control_event_cfg = param->write.value[0] | (param->write.value[1] << 8);
            }
            break;
        }
        default:
            break;
    }
}

void control_init(void) {
    GATTS_SERVICE_UUID_CONTROL[0] = 0x40;
    GATTS_CHAR_UUID_CONTROL_COMMAND[0] = 0x41;
    GATTS_CHAR_UUID_CONTROL_RESPONSE[0] = 0x42;
    GATTS_CHAR_UUID_CONTROL_EVENT[0] = 0x43;
    memcpy(GATTS_SERVICE_UUID_CONTROL + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_COMMAND + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_RESPONSE + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_EVENT + 1, uuid_base, 15);

    // NOTE: bluedroid has a single global GATTS callback (registered in pgpemu.c);
    // pgpemu.c routes our events to control_route_event().
    esp_ble_gatts_app_register(CONTROL_APP_ID);
}

void control_emit_event(uint8_t type) {
    if (control_gatts_if == ESP_GATT_IF_NONE || !(control_event_cfg & 0x01)) return;
    uint8_t frame[3] = { event_seq++, type, 0x00 };
    esp_ble_gatts_send_indicate(control_gatts_if, 0,
                                control_handle_table[IDX_CHAR_CONTROL_EVENT_VAL],
                                sizeof(frame), frame, false); // notification
}

// Route events belonging to the control profile from the main GATTS handler.
// Returns true if the event was handled here.
bool control_route_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                          esp_ble_gatts_cb_param_t *param) {
    if (event == ESP_GATTS_REG_EVT && param->reg.app_id == CONTROL_APP_ID) {
        control_gatts_event_handler(event, gatts_if, param);
        return true;
    }
    if (control_gatts_if != ESP_GATT_IF_NONE && gatts_if == control_gatts_if) {
        control_gatts_event_handler(event, gatts_if, param);
        return true;
    }
    return false;
}
