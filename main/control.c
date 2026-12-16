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
extern int cert_state;
extern uint16_t last_conn_id;
extern int16_t pokemon_seen, pokemon_caught, pokestops;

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
    esp_err_t r = esp_ble_gatts_send_indicate(gatts_if, conn_id,
                                control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL],
                                len + 2, frame, true); // true = indication (needs confirm)
    ESP_LOGI(CONTROL_TAG, "resp op=0x%02x status=%d len=%d -> %s", opcode, status, len + 2, esp_err_to_name(r));
}

static void control_handle_command(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                   const uint8_t *data, uint16_t len) {
    if (len < 1) return;
    uint8_t opcode = data[0];
    ESP_LOGI(CONTROL_TAG, "cmd op=0x%02x len=%d", opcode, len);
    const uint8_t *payload = data + 1;
    uint16_t plen = len - 1;
    uint8_t resp[256];
    uint16_t rlen = 0;
    uint8_t status = CONTROL_STATUS_OK;

    switch (opcode) {
        case CONTROL_OP_HELP: {
            static const uint8_t ops[] = {
                0x01, 0x02, 0x03, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E,
                0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x18, 0x1D, 0x20, 0x21,
                0x22, 0x23, 0x24, 0x25, 0x26
            };
            memcpy(resp, ops, sizeof(ops));
            rlen = sizeof(ops);
            break;
        }
        case CONTROL_OP_GET_GLOBAL_SETTINGS: {
            memset(resp, 0, 7); // defaults: autospin off, catch mode off, led on, ...
            rlen = 7;
            break;
        }
        case CONTROL_OP_SAVE_SETTINGS:
            rlen = 0; // accepted, not persisted
            break;
        case CONTROL_OP_GET_LED_STATE: {
            resp[0] = 0; // no user LED on this board
            rlen = 1;
            break;
        }
        case CONTROL_OP_GET_RUNTIME_STATS: {
            uint32_t vbat = calculate_battery();
            uint32_t uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            resp[0] = uptime_s & 0xff; resp[1] = (uptime_s >> 8) & 0xff;
            resp[2] = (uptime_s >> 16) & 0xff; resp[3] = (uptime_s >> 24) & 0xff;
            resp[4] = vbat & 0xff; resp[5] = (vbat >> 8) & 0xff;
            resp[6] = battery_char_value[0];
            resp[7] = charging ? 1 : 0;
            rlen = 8;
            break;
        }
        case CONTROL_OP_GET_TASK_LIST:
            rlen = 0;
            break;
        case CONTROL_OP_ADVERTISE_START:
            esp_ble_gap_start_advertising(&adv_params);
            rlen = 0;
            break;
        case CONTROL_OP_ADVERTISE_STOP:
            esp_ble_gap_stop_advertising();
            rlen = 0;
            break;
        case CONTROL_OP_GET_CLIENT_STATES:
            rlen = 0;
            break;
        case CONTROL_OP_RESET_CLIENT_STATES:
            rlen = 0;
            break;
        case CONTROL_OP_GET_CLIENT_SUMMARY: {
            // one 11-byte record for slot 0:
            // conn_id u16, flags, autospin, catch_mode, caught u16, fled u16, spin u16
            uint16_t cid = (cert_state >= 3) ? last_conn_id : 0xffff;
            uint8_t flags = (cert_state >= 3) ? 0x02 | 0x04 : 0x00; // has_stats + handshake_done
            resp[0] = cid & 0xff; resp[1] = cid >> 8;
            resp[2] = flags; resp[3] = 0; resp[4] = 0;
            resp[5] = pokemon_caught & 0xff; resp[6] = (pokemon_caught >> 8) & 0xff;
            resp[7] = pokemon_seen & 0xff; resp[8] = (pokemon_seen >> 8) & 0xff;
            resp[9] = pokestops & 0xff; resp[10] = (pokestops >> 8) & 0xff;
            rlen = 11;
            break;
        }
        case CONTROL_OP_GET_DEVICE_INFO: {
            const char *ver = "Sulpog-ESP32S3";
            resp[0] = 0x0c; resp[1] = 0x04; resp[2] = 0x03; resp[3] = 0x05;
            memset(resp + 4, 0, 12);
            size_t vlen = strlen(ver);
            if (vlen > 200) vlen = 200;
            memcpy(resp + 16, ver, vlen);
            rlen = 16 + vlen;
            break;
        }
        case CONTROL_OP_GET_BATTERY: {
            if (plen != 0) { status = CONTROL_STATUS_ERR_MALFORMED; break; }
            uint32_t vbat = calculate_battery();
            resp[0] = 1;
            resp[1] = battery_char_value[0];
            resp[2] = vbat & 0xff; resp[3] = (vbat >> 8) & 0xff;
            rlen = 4;
            break;
        }
        case CONTROL_OP_SET_MAX_CONNECTIONS:
        case CONTROL_OP_TOGGLE_AUTOSPIN:
        case CONTROL_OP_TOGGLE_AUTOCATCH:
        case CONTROL_OP_SET_AUTOSPIN:
        case CONTROL_OP_SET_AUTOCATCH:
        case CONTROL_OP_SET_LOG_LEVEL:
        case CONTROL_OP_CYCLE_LOG_LEVEL:
        case CONTROL_OP_SET_CATCH_MODE:
        case CONTROL_OP_SET_LED_ENABLED:
        case CONTROL_OP_RENAME_KNOWN_DEVICE:
        case CONTROL_OP_FORGET_KNOWN_DEVICE:
        case CONTROL_OP_RESET_LIFETIME_STATS:
        case CONTROL_OP_CLEAR_CRASH_REPORT:
            // accept and echo the payload back (reference firmware behaviour)
            if (plen > sizeof(resp)) plen = sizeof(resp);
            memcpy(resp, payload, plen);
            rlen = plen;
            break;
        case CONTROL_OP_FORGET_PAIRINGS: {
            int n = esp_ble_get_bond_device_num();
            if (n > 0) {
                static esp_ble_bond_dev_t list[CONFIG_BT_SMP_MAX_BONDS];
                if (n > CONFIG_BT_SMP_MAX_BONDS) n = CONFIG_BT_SMP_MAX_BONDS;
                if (esp_ble_get_bond_device_list(&n, list) == ESP_OK) {
                    for (int i = 0; i < n; i++) esp_ble_remove_bond_device(list[i].bd_addr);
                }
            }
            rlen = 0;
            break;
        }
        case CONTROL_OP_LIST_KNOWN_DEVICES:
            resp[0] = 0; // count = 0 known devices
            rlen = 1;
            break;
        case CONTROL_OP_GET_CRASH_REPORT:
            resp[0] = 0; // no crash report
            rlen = 1;
            break;
        case CONTROL_OP_GET_LIFETIME_STATS:
            rlen = 0;
            break;
        case CONTROL_OP_PROVISION_SECRETS:
            status = 0x06; // ERR_NOT_PROVISIONING
            break;
        case CONTROL_OP_OTA_BEGIN: case CONTROL_OP_OTA_DATA:
        case CONTROL_OP_OTA_END: case CONTROL_OP_OTA_ABORT:
            status = 0x07; // ERR_OTA_NOT_ARMED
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
            ESP_LOGI(CONTROL_TAG, "control service started, cmd_val=%d resp_val=%d resp_cfg=%d evt_val=%d",
                control_handle_table[IDX_CHAR_CONTROL_COMMAND_VAL], control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL],
                control_handle_table[IDX_CHAR_CONTROL_RESPONSE_CFG], control_handle_table[IDX_CHAR_CONTROL_EVENT_VAL]);
            break;
        }
        case ESP_GATTS_WRITE_EVT: {
            uint16_t handle = param->write.handle;
            if (handle == control_handle_table[IDX_CHAR_CONTROL_COMMAND_VAL]) {
                control_handle_command(gatts_if, param->write.conn_id, param->write.value, param->write.len);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_RESPONSE_CFG]) {
                if (param->write.len == 2) control_cfg_value = param->write.value[0] | (param->write.value[1] << 8);
                ESP_LOGI(CONTROL_TAG, "response CCCD <- 0x%04x", control_cfg_value);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_EVENT_CFG]) {
                if (param->write.len == 2) control_event_cfg = param->write.value[0] | (param->write.value[1] << 8);
                ESP_LOGI(CONTROL_TAG, "event CCCD <- 0x%04x", control_event_cfg);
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
    esp_ble_gatts_send_indicate(control_gatts_if, last_conn_id,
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
