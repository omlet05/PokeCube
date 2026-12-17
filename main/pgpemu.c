#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_sleep.h"
#include "aes/esp_aes.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"

#include "esp_system.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "pgpemu.h"
#include "control.h"

static void set_backlight(uint8_t on);
void backlight_init(void);
void ui_show_settings_overlay(void);
void ui_hide_settings_overlay(void);
void draw_settings_overlay(void);
uint32_t calculate_battery(void);
#include "pgp-cert.h"
#include "secrets.h"
#include "touch.h"
#include "esp_gatt_common_api.h"

#include "tftspi.h"
#include "tft.h"
//#include "spiffs_vfs.h" //not needed
#include <time.h>
#include <unistd.h>

#include "nvs_flash.h"
#include "nvs.h"

int8_t font_color = 0;

uint8_t color_size = 9;
color_t colors[] = {
    { 255 - 66, 255 - 135, 255 - 245}, //blue 
    { 255 - 245, 255 - 245, 255 - 66}, //yellow
    { 255 - 245, 255 - 20, 255 - 20}, //red
    { 255 - 81, 255 - 245, 255 - 66}, //green
    { 255 - 65, 255 - 242, 255 - 222}, //aqua
    { 255 - 250, 255 - 160, 255 - 229}, //pink
    { 255 - 177, 255 - 44, 255 - 230}, //purple
    { 0, 0, 0}, //white
    { 255 - 64, 255 - 64, 255 - 64} //gray
};

int16_t pokemon_seen = 0;
int16_t pokemon_caught = 0;
int16_t pokestops = 0;
int16_t pokemon_changed = 0;
int8_t device = 0;

uint8_t screensaver = 0;
uint8_t screensaver_time = 30;

uint8_t waiting_time = 60;
uint8_t current_time = 60;

uint8_t charging = 0;
uint8_t screen_on = 1;
uint8_t backlight_level = 3; // 0=off (screen still on), 1..3 = PWM duty levels
static uint8_t settings_overlay_on = 0;
static int64_t settings_overlay_until = 0; // esp_timer_get_time() deadline, microseconds
// on-screen settings menu state (functions are defined further below, before auto_button_task)
static uint8_t menu_on = 0;
static int8_t  menu_index = 0;
static uint8_t menu_edit = 0;
static int     menu_edit_value = 0;
static uint8_t menu_refresh = 1;
// touch panel (CST816 on the Waveshare ESP32-S3-Touch-LCD-1.54); probed at
// boot - when absent (plain LCD-1.54 board) everything keeps working with
// the physical buttons only.
static uint8_t touch_available = 0;
static uint8_t touch_prev_down = 0;
static int64_t touch_last_us = 0;
static int     menu_first_row = 0; // first visible row, set by draw_menu (touch hit-testing)

// menu row geometry (shared by draw_menu and touch hit-testing)
#define MENU_Y0      28
#define MENU_ROWH    19
#define MENU_VISIBLE 10

// Battery protection thresholds (LiPo): warn below 3.50V, cut the load below
// 3.25V sustained — deep discharge is what damages/swells the cell.
// (CC/CV charging + trickle pre-charge for very low cells is handled by the
// onboard charger chip in hardware.)
#define BATTERY_WARN_MV   3500
#define BATTERY_CUTOFF_MV 3250
static uint8_t low_batt_count = 0;
uint8_t display_state = 0;
uint8_t display_state_old = 0;
uint8_t display_state_ready = 0;

uint8_t refresh_screen = 1;

int8_t minute = 60;
int8_t second = 0;
int8_t charging_prev = 0;
int16_t battery_number = 0;

uint8_t nvs_lock = 0;

static QueueHandle_t button_queue;
static QueueHandle_t uart0_queue;

static QueueHandle_t gpio_evt_queue = NULL;

TaskHandle_t xHandleMainTask = NULL;

static const char *TAG = "uart_events";

static uint8_t adv_config_done = 0;

uint16_t battery_handle_table[BATTERY_LAST_IDX];
uint16_t led_button_handle_table[LED_BUTTON_LAST_IDX];
uint16_t certificate_handle_table[CERT_LAST_IDX];

uint16_t last_conn_id = 0;
esp_gatt_if_t last_if = 0;

//in ESP32, bt_mac is base_mac + 2
uint8_t mac[6];
uint8_t bt_mac[6];

//uint8_t mac[] = {0x98, 0xB6, 0xE9, 0x13, 0xB5, 0x91};
//uint8_t bt_mac[] = {0x98, 0xB6, 0xE9, 0x13, 0xB5, 0x93};


uint8_t session_key[16];
int cert_state = 0;

static uint8_t raw_adv_data[] = {
    /* flags */
    0x02, 0x01, 0x06,
    /* device name */
    0x10, 0x09, 'P', 'o', 'k', 'e', 'm', 'o', 'n', ' ', 'G', 'O', ' ', 'P', 'l', 'u', 's',
    //0x0c, 0x09, 'P', 'o', 'k', 'e', 'm', 'o', 'n', ' ', 'P', 'B', 'P',
    0x06, 0x20, 0x62, 0x04, 0xC5, 0x21, 0x00
};
static uint8_t raw_scan_rsp_data[] = {
    /* flags */
    0x02, 0x01, 0x06,
    /* tx power */
    0x02, 0x0a, 0xeb,
    /* service uuid */
    0x03, 0x03, 0xFF, 0x00,
    /* complete list of 128-bit service UUIDs: companion control service
       bbe87709-5b89-4433-ab7f-8b8eef0d8e40 (little-endian) */
    0x11, 0x07, 0x40, 0x8e, 0x0d, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x09, 0x77, 0xe8, 0xbb
};


esp_ble_adv_params_t adv_params = {
    .adv_int_min = 0x20,
    .adv_int_max = 0x40,
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

struct gatts_profile_inst {
    esp_gatts_cb_t gatts_cb;
    uint16_t gatts_if;
    uint16_t app_id;
    uint16_t conn_id;
    uint16_t service_handle;
    esp_gatt_srvc_id_t service_id;
    uint16_t char_handle;
    esp_bt_uuid_t char_uuid;
    esp_gatt_perm_t perm;
    esp_gatt_char_prop_t property;
    uint16_t descr_handle;
    esp_bt_uuid_t descr_uuid;
};

static void gatts_profile_event_handler(esp_gatts_cb_event_t event,
        esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param);

/* One gatt-based profile one app_id and one gatts_if, this array will store the gatts_if returned by ESP_GATTS_REG_EVT */
static struct gatts_profile_inst pgp_profile_tab[PROFILE_NUM] = {
    [PROFILE_APP_IDX] =
    {
        .gatts_cb = gatts_profile_event_handler,
        .gatts_if = ESP_GATT_IF_NONE, /* Not get the gatt_if, so initial is ESP_GATT_IF_NONE */
    },
};

/* Service */
static const uint16_t primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t character_client_config_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t char_prop_read = ESP_GATT_CHAR_PROP_BIT_READ;
static const uint8_t char_prop_write = ESP_GATT_CHAR_PROP_BIT_WRITE;

static const uint8_t char_prop_read_notify = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t char_prop_notify = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t dummy_value[2] = {0x00, 0x00};
static uint8_t cert_buffer[378];


static const uint16_t GATTS_SERVICE_UUID_BATTERY = 0x180f;
static const uint16_t GATTS_CHAR_UUID_BATTERY_LEVEL = 0x2a19;
uint8_t battery_char_value[1] = {0x60};


static uint8_t reconnect_challenge[32];
static int has_reconnect_key = 0;

static const esp_gatts_attr_db_t gatt_db_battery[BATTERY_LAST_IDX] = {

    // Service Declaration
    [IDX_BATTERY_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            sizeof (uint16_t), sizeof (GATTS_SERVICE_UUID_BATTERY), (uint8_t *) & GATTS_SERVICE_UUID_BATTERY}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_BATTERY_LEVEL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read_notify}
    },
    /* Characteristic Value */
    [IDX_CHAR_BATTERY_LEVEL_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & GATTS_CHAR_UUID_BATTERY_LEVEL, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (battery_char_value), (uint8_t *) battery_char_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_BATTERY_LEVEL_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },
};



//uuid in reversed order
uint8_t GATTS_SERVICE_UUID_LED_BUTTON[ESP_UUID_LEN_128] = {0xeb, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_LED[ESP_UUID_LEN_128] = {0xec, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_BUTTON[ESP_UUID_LEN_128] = {0xed, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_UNKNOWN[ESP_UUID_LEN_128] = {0xee, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_UPDATE_REQUEST[ESP_UUID_LEN_128] = {0xef, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_FW_VERSION[ESP_UUID_LEN_128] = {0xf0, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};

static const uint8_t led_char_value[100];

static const uint8_t button_value[2];

uint8_t GATTS_SERVICE_UUID_CERTIFICATE[ESP_UUID_LEN_128] = {0x37, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_CENTRAL_TO_SFIDA[ESP_UUID_LEN_128] = {0x38, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_SFIDA_COMMANDS[ESP_UUID_LEN_128] = {0x39, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_SFIDA_TO_CENTRAL[ESP_UUID_LEN_128] = {0x3a, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
/*
  {ESP_GATT_AUTO_RSP/ESP_GATT_RSP_BY_APP},
  {uuid_length, uuid_val, attribute permission, max length of element, current length of element, element value array}
 */

static const esp_gatts_attr_db_t gatt_db_led_button[LED_BUTTON_LAST_IDX] = {
    // Service Declaration
    [IDX_LED_BUTTON_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            ESP_UUID_LEN_128, ESP_UUID_LEN_128, (uint8_t *) & GATTS_SERVICE_UUID_LED_BUTTON}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_LED] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_LED_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_LED, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },


    [IDX_CHAR_BUTTON] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_notify}
    },
    [IDX_CHAR_BUTTON_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_BUTTON, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (button_value), (uint8_t *) button_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_BUTTON_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_UNKNOWN] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_UNKNOWN_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_UNKNOWN, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_UPDATE_REQUEST] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_UPDATE_REQUEST_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_UPDATE_REQUEST, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_FW_VERSION] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read}
    },
    [IDX_CHAR_FW_VERSION_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_FW_VERSION, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

};


static const esp_gatts_attr_db_t gatt_db_certificate[CERT_LAST_IDX] = {
    // Service Declaration
    [IDX_CERT_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            ESP_UUID_LEN_128, ESP_UUID_LEN_128, (uint8_t *) & GATTS_SERVICE_UUID_CERTIFICATE}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_CENTRAL_TO_SFIDA] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_CENTRAL_TO_SFIDA_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_CENTRAL_TO_SFIDA, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },


    [IDX_CHAR_SFIDA_COMMANDS] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_notify}
    },
    [IDX_CHAR_SFIDA_COMMANDS_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_SFIDA_COMMANDS, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_SFIDA_COMMANDS_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_SFIDA_TO_CENTRAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read}
    },
    [IDX_CHAR_SFIDA_TO_CENTRAL_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_SFIDA_TO_CENTRAL, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (cert_buffer), (uint8_t *) cert_buffer}
    },
};

const char *battery_char_names[] = {
    "BATTERY_SVC",
    "CHAR_BATTERY_LEVEL",
    "CHAR_BATTERY_LEVEL_VAL",
    "CHAR_BATTERY_LEVEL_CFG",
};

const char *led_button_char_names[] = {
    "LED_BUTTON_SVC",
    "CHAR_LED",
    "CHAR_LED_VAL",
    "CHAR_BUTTON",
    "CHAR_BUTTON_VAL",
    "CHAR_BUTTON_CFG,   "
    "CHAR_UNKNOWN",
    "CHAR_UNKNOWN_VAL",
    "CHAR_UPDATE_REQUEST",
    "CHAR_UPDATE_REQUEST_VAL",
    "CHAR_FW_VERSION",
    "CHAR_FW_VERSION_VAL"
};

const char *cert_char_names[] = {
    "CERT_SVC",
    "CHAR_CENTRAL_TO_SFIDA",
    "CHAR_CENTRAL_TO_SFIDA_VAL",
    "CHAR_SFIDA_COMMANDS",
    "CHAR_SFIDA_COMMANDS_VAL",
    "CHAR_SFIDA_COMMANDS_CFG",
    "CHAR_SFIDA_TO_CENTRAL",
    "CHAR_SFIDA_TO_CENTRAL_VAL"
};

const char *UNKNOWN_HANDLE_NAME = "<UNKNOWN HANDLE NAME>";

static int find_handle_index(uint16_t handle, uint16_t *handle_table, int count) {
    for (int i = 0; i < count; i++) {
        if (handle_table[i] == handle)
            return i;
    }
    return -1;
}

//for debugging

static const char *char_name_from_handle(uint16_t handle) {
    int idx;
    idx = find_handle_index(handle, battery_handle_table, BATTERY_LAST_IDX);
    if (idx >= 0)
        return battery_char_names[idx];
    idx = find_handle_index(handle, led_button_handle_table, LED_BUTTON_LAST_IDX);
    if (idx >= 0)
        return led_button_char_names[idx];

    idx = find_handle_index(handle, certificate_handle_table, CERT_LAST_IDX);
    if (idx >= 0)
        return cert_char_names[idx];

    return UNKNOWN_HANDLE_NAME;
}

static void generate_first_challenge() {
    //fill in cert_buffer
    uint8_t the_challenge[16];
    memset(the_challenge, 0x41, 16);
    uint8_t main_nonce[16];
    memset(main_nonce, 0x42, 16);

    //use fixed key for easier debugging
    memset(session_key, 0x43, 16);
    uint8_t outer_nonce[16];
    memset(outer_nonce, 0x44, 16);
    generate_chal_0(bt_mac, the_challenge, main_nonce, session_key, outer_nonce,
            (struct challenge_data *) cert_buffer);
}


static bool ble_is_bonded(const esp_bd_addr_t bda) {
    int dev_num = esp_ble_get_bond_device_num();
    if (dev_num <= 0) return false;
    if (dev_num > CONFIG_BT_SMP_MAX_BONDS) dev_num = CONFIG_BT_SMP_MAX_BONDS;
    static esp_ble_bond_dev_t dev_list[CONFIG_BT_SMP_MAX_BONDS];
    if (esp_ble_get_bond_device_list(&dev_num, dev_list) != ESP_OK) return false;
    for (int i = 0; i < dev_num; i++) {
        if (memcmp(dev_list[i].bd_addr, bda, ESP_BD_ADDR_LEN) == 0) return true;
    }
    return false;
}

static void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
    switch (event) {
        case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
            adv_config_done &= (~ADV_CONFIG_FLAG);
            if (adv_config_done == 0) {
                esp_ble_gap_start_advertising(&adv_params);
            }
            break;
        case ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT:
            adv_config_done &= (~SCAN_RSP_CONFIG_FLAG);
            if (adv_config_done == 0) {
                esp_ble_gap_start_advertising(&adv_params);
            }
            break;
        case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
            /* advertising start complete event to indicate advertising start successfully or failed */
            if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                ESP_LOGE(GATTS_TABLE_TAG, "advertising start failed");
            } else {
                ESP_LOGI(GATTS_TABLE_TAG, "advertising start successfully");
                TFT_setFont(MAIN_FONT, NULL);
                // TODO: connected
                screensaver = screensaver_time;
            }
            break;
        case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
            if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                ESP_LOGE(GATTS_TABLE_TAG, "Advertising stop failed");
            } else {
                ESP_LOGI(GATTS_TABLE_TAG, "Stop adv successfully\n");
            }
            break;
        case ESP_GAP_BLE_SEC_REQ_EVT:
            // Le telephone initie le pairing : accepter la demande de securite (Just Works).
            ESP_LOGI(GATTS_TABLE_TAG, "security request received, accepting");
            esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
            break;
        case ESP_GAP_BLE_AUTH_CMPL_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "auth completed: success=%d", param->ble_security.auth_cmpl.success);
            if (!param->ble_security.auth_cmpl.success) {
                // Bond probablement desynchronise (ex: NVS effacee) : on le supprime pour
                // que le prochain appairage reparte a zero des deux cotes.
                esp_ble_remove_bond_device(param->ble_security.auth_cmpl.bd_addr);
            }
            break;
        case ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "update connection params status = %d, min_int = %d, max_int = %d,conn_int = %d,latency = %d, timeout = %d",
                    param->update_conn_params.status,
                    param->update_conn_params.min_int,
                    param->update_conn_params.max_int,
                    param->update_conn_params.conn_int,
                    param->update_conn_params.latency,
                    param->update_conn_params.timeout);
            break;
        default:
            break;
    }
}

void pgp_prepare_write_event_env(esp_gatt_if_t gatts_if, prepare_type_env_t *prepare_write_env, esp_ble_gatts_cb_param_t *param) {
    ESP_LOGI(GATTS_TABLE_TAG, "prepare write, handle = %d, value len = %d", param->write.handle, param->write.len);
    esp_gatt_status_t status = ESP_GATT_OK;
    if (prepare_write_env->prepare_buf == NULL) {
        prepare_write_env->handle = param->write.handle;
        prepare_write_env->prepare_buf = (uint8_t *) malloc(PREPARE_BUF_MAX_SIZE * sizeof (uint8_t));
        prepare_write_env->prepare_len = 0;
        if (prepare_write_env->prepare_buf == NULL) {
            ESP_LOGE(GATTS_TABLE_TAG, "%s, Gatt_server prep no mem", __func__);
            status = ESP_GATT_NO_RESOURCES;
        }
    } else {
        if (param->write.offset > PREPARE_BUF_MAX_SIZE) {
            status = ESP_GATT_INVALID_OFFSET;
        } else if ((param->write.offset + param->write.len) > PREPARE_BUF_MAX_SIZE) {
            status = ESP_GATT_INVALID_ATTR_LEN;
        }
    }
    /*send response when param->write.need_rsp is true */
    if (param->write.need_rsp) {
        esp_gatt_rsp_t *gatt_rsp = (esp_gatt_rsp_t *) malloc(sizeof (esp_gatt_rsp_t));
        if (gatt_rsp != NULL) {

            /*
        gatt_rsp->attr_value.len = param->write.len;
        gatt_rsp->attr_value.handle = param->write.handle;
        gatt_rsp->attr_value.offset = param->write.offset;
        gatt_rsp->attr_value.auth_req = ESP_GATT_AUTH_REQ_NONE;
        memcpy(gatt_rsp->attr_value.value, param->write.value, param->write.len);
        esp_err_t response_err = esp_ble_gatts_send_response(gatts_if, param->write.conn_id, param->write.trans_id, status, gatt_rsp);
        if (response_err != ESP_OK){
           ESP_LOGE(GATTS_TABLE_TAG, "Send response error");
        }
        free(gatt_rsp);
             */


        } else {
            ESP_LOGE(GATTS_TABLE_TAG, "%s, malloc failed", __func__);
        }
    }
    if (status != ESP_GATT_OK) {
        return;
    }
    memcpy(prepare_write_env->prepare_buf + param->write.offset,
            param->write.value,
            param->write.len);
    prepare_write_env->prepare_len += param->write.len;

}

//prepare_write_env->prepare_buf
//param->write.len
//param->write.conn_id

void handle_protocol(esp_gatt_if_t gatts_if, const uint8_t *prepare_buf, int datalen, int conn_id) {
    switch (cert_state) {

        case 0:
        {
            if (datalen == 20) { //just assume server responds correctly
                uint8_t notify_data[4];
                memset(notify_data, 0, 4);
                notify_data[0] = 0x01;

                uint8_t nonce[16];

                memset(nonce, 0x42, 16);

                uint8_t temp[52];

                struct next_challenge* chal = (struct next_challenge*) temp;
                memset(temp, 0, sizeof (temp));
                generate_next_chal(0, session_key, nonce, chal);
                temp[0] = 0x01;

                memcpy(cert_buffer, temp, 52);

                //esp_log_buffer_hex(GATTS_TABLE_TAG, temp, sizeof(temp));

                esp_ble_gatts_set_attr_value(certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL], 52, cert_buffer);

                //esp_log_buffer_hex(GATTS_TABLE_TAG, cert_buffer, 52);

                cert_state = 1;
                esp_ble_gatts_send_indicate(gatts_if, conn_id, certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL], sizeof (notify_data), notify_data, false);
            } else {
                ESP_LOGE(GATTS_TABLE_TAG, "App sends incorrect len=%d", datalen);
            }
            break;
        }
        case 1:
        {
            //we need to decrypt and send challenge data from APP
            ESP_LOGI(GATTS_TABLE_TAG, "Received: %d", datalen);
            uint8_t temp[20];
            memset(temp, 0, sizeof (temp));
            decrypt_next(prepare_buf, session_key, temp + 4);
            temp[0] = 0x02;
            uint8_t notify_data[4];
            memset(notify_data, 0, 4);
            notify_data[0] = 0x02;

            ESP_LOGI(GATTS_TABLE_TAG, "Sending response");
            esp_log_buffer_hex(GATTS_TABLE_TAG, temp, sizeof (temp));

            memcpy(cert_buffer, temp, 20);
            esp_ble_gatts_set_attr_value(certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL], 20, cert_buffer);
            cert_state = 2;
            esp_ble_gatts_send_indicate(gatts_if, conn_id, certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL], sizeof (notify_data), notify_data, false);
            break;
        }
        case 2:
        {
            //TODO: what do we use the data for?
            ESP_LOGI(GATTS_TABLE_TAG, "Cert state==2 Received: %d", datalen);
            uint8_t temp[20];
            memset(temp, 0, sizeof (temp));
            decrypt_next(prepare_buf, session_key, temp + 4);
            ESP_LOGI(GATTS_TABLE_TAG, "DEBUG:");
            esp_log_buffer_hex(GATTS_TABLE_TAG, temp, sizeof (temp));

            has_reconnect_key = 1;
            //should be random, but this is easier for debugging
            memset(reconnect_challenge, 0x46, 32);

            uint8_t notify_data[4] = {0x04, 0x00, 0x23, 0x00};
            cert_state = 6;
            esp_ble_gatts_send_indicate(gatts_if,
                    conn_id,
                    certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL],
                    sizeof (notify_data), notify_data, false);
            display_state = 3;
            if (!menu_on) display_clean_stats();
            pokemon_caught = pokemon_seen = pokestops = 0;
            pokemon_changed = 2000;
            minute = 60;
            second = 0;
            break;
        }
        case 3:
        {
            if (datalen == 20) { //just assume server responds correctly
                esp_log_buffer_hex(GATTS_TABLE_TAG, prepare_buf,
                        datalen);
                uint8_t notify_data[4] = {0x04, 0x00, 0x01, 0x00};
                esp_ble_gatts_send_indicate(gatts_if,
                        conn_id,
                        certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL],
                        sizeof (notify_data), notify_data, false);
                cert_state = 4;
            }
            break;
        }
        case 4:
        {
            memset(cert_buffer, 0, 4);
            generate_reconnect_response(session_key, prepare_buf + 4, cert_buffer + 4);
            cert_buffer[0] = 5;

            esp_log_buffer_hex(GATTS_TABLE_TAG, cert_buffer, 20);

            uint8_t notify_data[4];
            memset(notify_data, 0, 4);
            notify_data[0] = 0x05;

            esp_ble_gatts_set_attr_value(certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL], 20, cert_buffer);
            esp_ble_gatts_send_indicate(gatts_if, conn_id, certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL], sizeof (notify_data), notify_data, false);
            cert_state = 5;
            break;
        }
        case 5:
        {
            if (datalen == 5) { //just assume server responsds correctly
                uint8_t notify_data[4] = {0x04, 0x00, 0x02, 0x00};
                esp_ble_gatts_send_indicate(gatts_if,
                        conn_id,
                        certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL],
                        sizeof (notify_data), notify_data, false);
                cert_state = 6;
                display_state = 3;
                if (!menu_on) display_clean_stats();
                pokemon_caught = pokemon_seen = pokestops = 0;
                pokemon_changed = 2000;
                minute = 60;
                second = 0;
            }
            break;
        }
        default:
            ESP_LOGE(GATTS_TABLE_TAG, "Unhandled state: %d", cert_state);
            break;
    }
}

void handle_led_notify_from_app(const uint8_t *buffer) {
    int number_of_patterns = buffer[3] & 0x1f;
    int priority = (buffer[3] >> 5) & 0x7;
    uint8_t pattern_id = 0;

    ESP_LOGI(GATTS_TABLE_TAG, "LED: Pattern Count=%d priority: %d", number_of_patterns, priority);
    //1 pattern = 3 bytes
    for (int i = 0; i < number_of_patterns; i++) {
        int p = 4 + 3 * i;
        const uint8_t *pat = &buffer[p];
        uint8_t duration = pat[0];
        uint8_t red = pat[1] & 0xf;
        uint8_t green = (pat[1] >> 4) & 0xf;
        uint8_t blue = pat[2] & 0xf;
        ESP_LOGI(GATTS_TABLE_TAG, "*(%d) #%02x%02x%02x", duration, red, green, blue);
        pattern_id += (red + green + blue);
    }

    ESP_LOGI(GATTS_TABLE_TAG, "Pattern ID: %u", pattern_id);
    switch (pattern_id) {
        case PATTERN_STOP_SUCCES:
        case PATTERN_STOP_SUCCES2:
        case PATTERN_GYM_SUCCES:
            pokestops++;
            ESP_LOGI(GATTS_TABLE_TAG, "Pokestops: %u", pokestops);
            break;
        case PATTERN_CATCH_START:
            pokemon_seen++;
            ESP_LOGI(GATTS_TABLE_TAG, "Seen: %u", pokestops);
            break;
        case PATTERN_CATCH_SUCCES:
            pokemon_caught++;
            ESP_LOGI(GATTS_TABLE_TAG, "Caught: %u", pokestops);
            break;
        default:
            ESP_LOGI(GATTS_TABLE_TAG, "Other pattern: %u", pattern_id);
    }
    ESP_LOGI(GATTS_TABLE_TAG, "Sending push button");
    xQueueSend(button_queue, &number_of_patterns, portMAX_DELAY);

}

void pgp_exec_write_event_env(esp_gatt_if_t gatts_if, prepare_type_env_t *prepare_write_env, esp_ble_gatts_cb_param_t *param) {
    if (param->exec_write.exec_write_flag == ESP_GATT_PREP_WRITE_EXEC && prepare_write_env->prepare_buf) {
        esp_log_buffer_hex(GATTS_TABLE_TAG, prepare_write_env->prepare_buf, prepare_write_env->prepare_len);

        //it seems that this will be called only by Android version of the Pokemon Go App
        ESP_LOGI(GATTS_TABLE_TAG, "WRITE EVT");

        if (certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == prepare_write_env->handle) {

            handle_protocol(gatts_if,
                    prepare_write_env->prepare_buf,
                    prepare_write_env->prepare_len,
                    param->write.conn_id);


        } else if (led_button_handle_table[IDX_CHAR_LED_VAL] == prepare_write_env->handle) {
            handle_led_notify_from_app(prepare_write_env->prepare_buf);

        }

    } else {
        ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATT_PREP_WRITE_CANCEL");
    }
    if (prepare_write_env->prepare_buf) {
        free(prepare_write_env->prepare_buf);
        prepare_write_env->prepare_buf = NULL;
    }
    prepare_write_env->prepare_len = 0;
}

static void gatts_profile_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
    switch (event) {
        case ESP_GATTS_REG_EVT:
        {
            esp_err_t set_dev_name_ret = esp_ble_gap_set_device_name(PGP_DEVICE_NAME);
            if (set_dev_name_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "set device name failed, error code = %x", set_dev_name_ret);
            }
            esp_err_t raw_adv_ret = esp_ble_gap_config_adv_data_raw(raw_adv_data, sizeof (raw_adv_data));
            if (raw_adv_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "config raw adv data failed, error code = %x ", raw_adv_ret);
            }
            adv_config_done |= ADV_CONFIG_FLAG;

            esp_err_t raw_scan_ret = esp_ble_gap_config_scan_rsp_data_raw(raw_scan_rsp_data, sizeof (raw_scan_rsp_data));
            if (raw_scan_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "config raw scan rsp data failed, error code = %x", raw_scan_ret);
            }
            adv_config_done |= SCAN_RSP_CONFIG_FLAG;
            /* esp_err_t create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db, gatts_if, HRS_IDX_NB, SVC_INST_ID); */
            /* if (create_attr_ret){ */
            /*     ESP_LOGE(GATTS_TABLE_TAG, "create attr table failed, error code = %x", create_attr_ret); */
            /* } */
            esp_err_t create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_battery, gatts_if, BATTERY_LAST_IDX, BATTERY_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for battery failed, error code = %x", create_attr_ret);
            }

            create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_led_button, gatts_if, LED_BUTTON_LAST_IDX, LED_BUTTON_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for led button failed, error code = %x", create_attr_ret);
            }

            create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_certificate, gatts_if, CERT_LAST_IDX, CERT_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for cert  failed, error code = %x", create_attr_ret);
            }
        }
            break;
        case ESP_GATTS_READ_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_READ_EVT state=%d %s", cert_state,
                    char_name_from_handle(param->read.handle));
            if (cert_state == 1) {
                ESP_LOGI(GATTS_TABLE_TAG, "DATA SENT TO APP");
                esp_log_buffer_hex(GATTS_TABLE_TAG, cert_buffer, 52);
            }
            break;
        case ESP_GATTS_WRITE_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_WRITE_EVT: %s", char_name_from_handle(param->write.handle));
            if (!param->write.is_prep) {
                // the data length of gattc write  must be less than MAX_VALUE_LENGTH.
                ESP_LOGI(GATTS_TABLE_TAG, "GATT_WRITE_EVT (state=%d), handle = %d, value len = %d, value :", cert_state, param->write.handle, param->write.len);
                ESP_LOGI(GATTS_TABLE_TAG, "DATA FROM APP");
                esp_log_buffer_hex(GATTS_TABLE_TAG, param->write.value, param->write.len);

                if (certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_CFG] == param->write.handle) {

                    uint16_t descr_value = param->write.value[1] << 8 | param->write.value[0];
                    if (descr_value == 0x0001) {

                        uint8_t notify_data[4];
                        memset(notify_data, 0, 4);

                        if (has_reconnect_key) {
                            memset(cert_buffer, 0, 36);
                            cert_buffer[0] = 3;
                            notify_data[0] = 3;

                            memcpy(cert_buffer + 4, reconnect_challenge, 32);
                            esp_ble_gatts_set_attr_value(certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL], 36, cert_buffer);
                            cert_state = 3;

                        } else {
                            generate_first_challenge();
                            esp_ble_gatts_set_attr_value(certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL], 378, cert_buffer);
                        }

                        ESP_LOGI(GATTS_TABLE_TAG, "start CERT PAIRING len = %d", param->write.len);
                        ESP_LOGI(GATTS_TABLE_TAG, "notify enable");
                        //the size of notify_data[] need less than MTU size
                        esp_ble_gatts_send_indicate(gatts_if, param->write.conn_id, certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL],
                                sizeof (notify_data), notify_data, false);


                    } else if (descr_value == 0x000) {
                        ESP_LOGI(GATTS_TABLE_TAG, "notify disable");
                    }
                } else if (certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == param->write.handle) {
                    ESP_LOGI(GATTS_TABLE_TAG, "Write CENTRAL TO SFIDA: state=%d len=%d", cert_state, param->write.len);

                    handle_protocol(gatts_if,
                            param->write.value,
                            param->write.len,
                            param->write.conn_id);
                } else if (led_button_handle_table[IDX_CHAR_LED_VAL] == param->write.handle) {
                    handle_led_notify_from_app(param->write.value);
                    return;
                } else {
                    ESP_LOGE(GATTS_TABLE_TAG, "unhandled data: handle: %d", param->write.handle);
                    for (int i = 0; i < CERT_LAST_IDX; i++) {
                        ESP_LOGE(GATTS_TABLE_TAG, "handle: %d=%s",
                                certificate_handle_table[i],
                                char_name_from_handle(certificate_handle_table[i]));
                    }
                }

                /* send response when param->write.need_rsp is true*/
                if (param->write.need_rsp) {
                    esp_ble_gatts_send_response(gatts_if, param->write.conn_id, param->write.trans_id, ESP_GATT_OK, NULL);
                }

            } else {
                /* handle prepare write */
                pgp_prepare_write_event_env(gatts_if, &prepare_write_env, param);
            }
            break;
        case ESP_GATTS_EXEC_WRITE_EVT:
            // the length of gattc prapare write data must be less than MAX_VALUE_LENGTH.
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_EXEC_WRITE_EVT");
            pgp_exec_write_event_env(gatts_if, &prepare_write_env, param);
            break;
        case ESP_GATTS_MTU_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_MTU_EVT, MTU %d", param->mtu.mtu);
            break;
        case ESP_GATTS_CONF_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_CONF_EVT, status = %d", param->conf.status);
            break;
        case ESP_GATTS_START_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "SERVICE_START_EVT, status %d, service_handle %d", param->start.status, param->start.service_handle);
            break;
        case ESP_GATTS_CONNECT_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_CONNECT_EVT, conn_id = %d", param->connect.conn_id);
            control_emit_event(CONTROL_EVENT_GAME_CONNECTED);
            esp_log_buffer_hex(GATTS_TABLE_TAG, param->connect.remote_bda, 6);
            esp_ble_conn_update_params_t conn_params = {0};
            memcpy(conn_params.bda, param->connect.remote_bda, sizeof (esp_bd_addr_t));
            /* For the IOS system, please reference the apple official documents about the ble connection parameters restrictions. */
            conn_params.latency = 0;
            conn_params.max_int = 0x20; // max_int = 0x20*1.25ms = 40ms
            conn_params.min_int = 0x10; // min_int = 0x10*1.25ms = 20ms
            conn_params.timeout = 400; // timeout = 400*10ms = 4000ms
            //start sent the update connection parameters to the peer device.
            esp_ble_gap_update_conn_params(&conn_params);
            last_conn_id = param->write.conn_id;
            last_if = gatts_if;

            // Demande le chiffrement a la connexion seulement si aucun bond LTK n'existe :
            // sinon Android envoie Start Encryption en meme temps et bluedroid bloque ("busy").
            if (!ble_is_bonded(param->connect.remote_bda)) {
                esp_ble_set_encryption(param->connect.remote_bda, ESP_BLE_SEC_ENCRYPT_MITM);
            }
            TFT_setFont(MAIN_FONT, NULL);
            display_state = 2;
            break;
        case ESP_GATTS_DISCONNECT_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_DISCONNECT_EVT, reason = %d", param->disconnect.reason);
            control_emit_event(CONTROL_EVENT_GAME_DISCONNECTED);
            // TODO: disconnected
            display_state = 1;
            refresh_screen = 1;
            screensaver = screensaver_time;
            screen_on = 1;
            current_time = waiting_time;
            set_backlight(1);
            #if GPIO_OUTPUT_IO >= 0
            gpio_set_level(GPIO_OUTPUT_IO, screen_on);
#endif
            cert_state = 0;
            nvs_write();

            esp_ble_gap_start_advertising(&adv_params);
            break;
        case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        {
            if (param->add_attr_tab.status != ESP_GATT_OK) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attribute table failed, error code=0x%x", param->add_attr_tab.status);
            }
            int found = 0;
            if (param->add_attr_tab.svc_uuid.len == ESP_UUID_LEN_16) {

                if (param->add_attr_tab.svc_uuid.uuid.uuid16 == GATTS_SERVICE_UUID_BATTERY) {
                    memcpy(battery_handle_table, param->add_attr_tab.handles, sizeof (battery_handle_table));
                    esp_ble_gatts_start_service(battery_handle_table[IDX_BATTERY_SVC]);
                    ESP_LOGI(GATTS_TABLE_TAG, "create  battery attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
            }

            if (param->add_attr_tab.svc_uuid.len == ESP_UUID_LEN_128) {
                if (memcmp(param->add_attr_tab.svc_uuid.uuid.uuid128, GATTS_SERVICE_UUID_LED_BUTTON, ESP_UUID_LEN_128) == 0) {
                    memcpy(led_button_handle_table, param->add_attr_tab.handles, sizeof (led_button_handle_table));
                    esp_err_t response_err = esp_ble_gatts_start_service(led_button_handle_table[IDX_LED_BUTTON_SVC]);
                    if (response_err != ESP_OK) {
                        ESP_LOGE(GATTS_TABLE_TAG, "failed starting service: %d", response_err);
                    }
                    ESP_LOGI(GATTS_TABLE_TAG, "create  led button attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
                if (memcmp(param->add_attr_tab.svc_uuid.uuid.uuid128, GATTS_SERVICE_UUID_CERTIFICATE, ESP_UUID_LEN_128) == 0) {
                    memcpy(certificate_handle_table, param->add_attr_tab.handles, sizeof (certificate_handle_table));
                    esp_err_t response_err = esp_ble_gatts_start_service(certificate_handle_table[IDX_CERT_SVC]);
                    if (response_err != ESP_OK) {
                        ESP_LOGE(GATTS_TABLE_TAG, "failed starting service: %d", response_err);
                    }
                    ESP_LOGI(GATTS_TABLE_TAG, "create  cert attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
            }

            if (!found) {
                ESP_LOGE(GATTS_TABLE_TAG, "service not found");
            }
            break;
        }
        case ESP_GATTS_STOP_EVT:
        case ESP_GATTS_OPEN_EVT:
        case ESP_GATTS_CANCEL_OPEN_EVT:
        case ESP_GATTS_CLOSE_EVT:
        case ESP_GATTS_LISTEN_EVT:
        case ESP_GATTS_CONGEST_EVT:
        case ESP_GATTS_UNREG_EVT:
        case ESP_GATTS_DELETE_EVT:
        default:
            ESP_LOGE(GATTS_TABLE_TAG, "unhandled event");
            break;
    }
}

static void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
    if (control_route_event(event, gatts_if, param)) return;


    /* If event is register event, store the gatts_if for each profile */
    if (event == ESP_GATTS_REG_EVT) {
        if (param->reg.status == ESP_GATT_OK) {
            pgp_profile_tab[PROFILE_APP_IDX].gatts_if = gatts_if;
        } else {
            ESP_LOGE(GATTS_TABLE_TAG, "reg app failed, app_id %04x, status %d",
                    param->reg.app_id,
                    param->reg.status);
            return;
        }
    }
    do {
        int idx;
        for (idx = 0; idx < PROFILE_NUM; idx++) {
            /* ESP_GATT_IF_NONE, not specify a certain gatt_if, need to call every profile cb function */
            if (gatts_if == ESP_GATT_IF_NONE || gatts_if == pgp_profile_tab[idx].gatts_if) {
                if (pgp_profile_tab[idx].gatts_cb) {
                    pgp_profile_tab[idx].gatts_cb(event, gatts_if, param);
                }
            }
        }
    } while (0);
}

// =============================================================================
//                                TASKS
// =============================================================================

static void uart_event_task(void *pvParameters) {
    uart_event_t event;

    uint8_t* dtmp = (uint8_t*) malloc(RD_BUF_SIZE);
    for (;;) {
        //Waiting for UART event.
        if (xQueueReceive(uart0_queue, (void *) &event, (TickType_t) portMAX_DELAY)) {
            bzero(dtmp, RD_BUF_SIZE);
            ESP_LOGI(TAG, "uart[%d] event:", EX_UART_NUM);
            switch (event.type) {
                    //Event of UART receving data
                    /*We'd better handler data event fast, there would be much more data events than
                    other types of events. If we take too much time on data event, the queue might
                    be full.*/
                case UART_DATA:
                    ESP_LOGI(TAG, "[UART DATA]: %d", event.size);
                    uart_read_bytes(EX_UART_NUM, dtmp, event.size, portMAX_DELAY);
                    ESP_LOGI(TAG, "[DATA EVT]:");
                    uart_write_bytes(EX_UART_NUM, (const char*) dtmp, event.size);
                    if (dtmp[0] == 'q') {
                        ESP_LOGI(TAG, "[push button]");
                        uint8_t notify_data[2];
                        notify_data[0] = 0x03;
                        notify_data[1] = 0xff;

                        esp_ble_gatts_send_indicate(last_if, last_conn_id, led_button_handle_table[IDX_CHAR_BUTTON_VAL],
                                sizeof (notify_data), notify_data, false);
                    }

                    if (dtmp[0] == 'w') {
                        ESP_LOGI(TAG, "[unpush button]");
                        uint8_t notify_data[2];
                        notify_data[0] = 0x00;
                        notify_data[1] = 0x00;

                        esp_ble_gatts_send_indicate(last_if, last_conn_id, led_button_handle_table[IDX_CHAR_BUTTON_VAL],
                                sizeof (notify_data), notify_data, false);
                    }

                    break;
                    //Event of HW FIFO overflow detected
                case UART_FIFO_OVF:
                    ESP_LOGI(TAG, "hw fifo overflow");
                    // If fifo overflow happened, you should consider adding flow control for your application.
                    // The ISR has already reset the rx FIFO,
                    // As an example, we directly flush the rx buffer here in order to read more data.
                    uart_flush_input(EX_UART_NUM);
                    xQueueReset(uart0_queue);
                    break;
                    //Event of UART ring buffer full
                case UART_BUFFER_FULL:
                    ESP_LOGI(TAG, "ring buffer full");
                    // If buffer full happened, you should consider encreasing your buffer size
                    // As an example, we directly flush the rx buffer here in order to read more data.
                    uart_flush_input(EX_UART_NUM);
                    xQueueReset(uart0_queue);
                    break;
                    //Event of UART RX break detected
                case UART_BREAK:
                    ESP_LOGI(TAG, "uart rx break");
                    break;
                    //Event of UART parity check error
                case UART_PARITY_ERR:
                    ESP_LOGI(TAG, "uart parity error");
                    break;
                    //Event of UART frame error
                case UART_FRAME_ERR:
                    ESP_LOGI(TAG, "uart frame error");
                    break;
                    //Others
                default:
                    ESP_LOGI(TAG, "uart event type: %d", event.type);
                    break;
            }
        }
    }
    free(dtmp);
    dtmp = NULL;
    vTaskDelete(NULL);
}


// =============================================================================
//                          ON-SCREEN SETTINGS MENU
//  PLUS short  = open menu / next row / value+
//  PLUS long   = activate row (enter edit / execute) / confirm edit
//  PWR  short  = previous row / value-
//  PWR  long   = back (cancel edit) / exit menu   (>=4s = power off, always)
// =============================================================================
enum {
    M_BACKLIGHT, M_MAXCONN, M_LED, M_AUTOSPIN, M_AUTOCATCH, M_LOGLVL, M_ADV,
    M_PROFILE, M_COLOR, M_SCREENSAVER, M_POWEROFF, M_RESTART, M_EXIT, M_COUNT
};
static const char *menu_labels[M_COUNT] = {
    "Backlight", "Max conn", "LED", "Autospin", "Autocatch", "Log level", "Advertise",
    "PGP profile", "GUI color", "Screensaver", "Power off", "Restart", "Exit"
};
static const uint8_t ss_opts[5] = {0, 10, 30, 60, 120}; // seconds

static int menu_maxval(int row) {
    switch (row) {
        case M_BACKLIGHT: return 3;
        case M_MAXCONN:   return 6;
        case M_LED: case M_AUTOSPIN: case M_AUTOCATCH: case M_ADV: return 1;
        case M_LOGLVL:    return 7;
        case M_PROFILE:   return 5;
        case M_COLOR:     return color_size - 1;
        case M_SCREENSAVER: return 4;
    }
    return 0;
}

static int menu_value(int row) {
    const control_settings_t *cs = control_get_settings();
    switch (row) {
        case M_BACKLIGHT: return backlight_level;
        case M_MAXCONN:   return cs->max_connections;
        case M_LED:       return cs->led_enabled;
        case M_AUTOSPIN:  return cs->autospin;
        case M_AUTOCATCH: return cs->catch_mode;
        case M_LOGLVL:    return cs->log_level;
        case M_ADV:       return cs->adv_enabled;
        case M_PROFILE:   return device;
        case M_COLOR:     return font_color;
        case M_SCREENSAVER:
            for (int i = 0; i < 5; i++) if (ss_opts[i] == screensaver_time) return i;
            return 2;
    }
    return 0;
}

static void menu_value_str(int row, int v, char *buf, size_t n) {
    switch (row) {
        case M_BACKLIGHT: snprintf(buf, n, "%d%s", v, v == 0 ? " off" : ""); break;
        case M_LED: case M_AUTOSPIN: case M_AUTOCATCH: case M_ADV:
            snprintf(buf, n, "%s", v ? "on" : "off"); break;
        case M_SCREENSAVER:
            if (v == 0) snprintf(buf, n, "off");
            else if (v == 4) snprintf(buf, n, "2min");
            else snprintf(buf, n, "%ds", ss_opts[v]);
            break;
        default: snprintf(buf, n, "%d", v); break;
    }
}

static void menu_apply(int row, int v) {
    control_settings_t cs;
    switch (row) {
        case M_BACKLIGHT:
            backlight_level = v;
            set_backlight(screen_on);
            nvs_write();
            break;
        case M_MAXCONN:
            cs = *control_get_settings(); cs.max_connections = v; control_set_settings(&cs); break;
        case M_LED:
            cs = *control_get_settings(); cs.led_enabled = v ? 1 : 0; control_set_settings(&cs); break;
        case M_AUTOSPIN:
            cs = *control_get_settings(); cs.autospin = v ? 1 : 0; control_set_settings(&cs); break;
        case M_AUTOCATCH:
            cs = *control_get_settings(); cs.catch_mode = v ? 1 : 0; control_set_settings(&cs); break;
        case M_LOGLVL:
            cs = *control_get_settings(); cs.log_level = v & 0x07; control_set_settings(&cs); break;
        case M_ADV:
            cs = *control_get_settings(); cs.adv_enabled = v ? 1 : 0; control_set_settings(&cs); break;
        case M_PROFILE:
            if (v != device) {
                device = (int8_t)v;
                set_device((uint8_t)device);
                nvs_write();
                fflush(stdout);
                menu_on = 0;
                esp_restart(); // MAC/keys change requires reboot
            }
            break;
        case M_COLOR:
            font_color = (int8_t)v;
            _fg = colors[font_color];
            pokemon_changed = 2000;
            refresh_screen = 1;
            nvs_write();
            break;
        case M_SCREENSAVER:
            screensaver_time = ss_opts[v];
            screensaver = screensaver_time;
            nvs_write();
            break;
    }
}

static void menu_power_off(void) {
    ESP_LOGI("GPIO", "menu: power off");
    screensaver = 0;
    screen_on = 0;
    settings_overlay_on = 0;
    menu_on = 0;
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
    gpio_hold_dis(POWER_LATCH_GPIO);
    gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
    set_backlight(0);
    nvs_write();
    fflush(stdout);
    vTaskDelay(1500 / portTICK_PERIOD_MS);
    esp_deep_sleep_start(); // fallback if still powered (USB)
}

static void menu_open(void) {
    menu_on = 1;
    menu_index = 0;
    menu_edit = 0;
    menu_refresh = 1;
    settings_overlay_on = 0;
    refresh_screen = 0;
}

static void menu_next(void) {
    if (menu_edit) {
        int v = menu_edit_value + 1;
        if (v > menu_maxval(menu_index)) v = 0;
        menu_edit_value = v;
    } else {
        menu_index = (menu_index + 1) % M_COUNT;
    }
    menu_refresh = 1;
}

static void menu_prev(void) {
    if (menu_edit) {
        int v = menu_edit_value - 1;
        if (v < 0) v = menu_maxval(menu_index);
        menu_edit_value = v;
    } else {
        menu_index = (menu_index - 1 + M_COUNT) % M_COUNT;
    }
    menu_refresh = 1;
}

static void menu_activate(void) {
    if (menu_index == M_POWEROFF) { menu_power_off(); return; }
    if (menu_index == M_RESTART) {
        nvs_write(); fflush(stdout);
        esp_restart();
        return;
    }
    if (menu_index == M_EXIT) {
        menu_on = 0;
        refresh_screen = 1;
        return;
    }
    if (menu_edit) {
        menu_apply(menu_index, menu_edit_value);
        menu_edit = 0;
    } else {
        menu_edit = 1;
        menu_edit_value = menu_value(menu_index);
    }
    menu_refresh = 1;
}

static void menu_back(void) {
    if (menu_edit) {
        menu_edit = 0;
    } else {
        menu_on = 0;
        refresh_screen = 1;
    }
    menu_refresh = 1;
}

static void draw_menu(void) {
    color_t col = colors[font_color];
    color_t white = {255, 255, 255};
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    TFT_drawRect(2, 2, _width - 4, _height - 4, col);

    TFT_setFont(DETAIL_FONT, NULL);
    char title[] = "MENU";
    _fg = col;
    TFT_print(title, (_width - TFT_getStringWidth(title)) / 2, 6);
    TFT_drawFastHLine(4, 24, _width - 8, col);

    int first = menu_index - MENU_VISIBLE / 2;
    if (first < 0) first = 0;
    if (first > M_COUNT - MENU_VISIBLE) first = M_COUNT - MENU_VISIBLE;
    menu_first_row = first;

    char buf[32];
    int y = MENU_Y0;
    for (int i = 0; i < MENU_VISIBLE && (first + i) < M_COUNT; i++) {
        int row = first + i;
        int sel = (row == menu_index);
        if (sel) {
            TFT_fillRect(4, y, _width - 8, MENU_ROWH - 1, col);
            _fg = white;
            _bg = col;
        } else {
            _fg = col;
            _bg = TFT_WHITE;
        }
        TFT_print((char*)menu_labels[row], 8, y + 5);
        if (row >= M_POWEROFF) {
            buf[0] = 0;
        } else if (sel && menu_edit) {
            int v = menu_edit_value;
            char vs[24];
            menu_value_str(row, v, vs, sizeof(vs));
            snprintf(buf, sizeof(buf), "<%s>", vs);
        } else {
            menu_value_str(row, menu_value(row), buf, sizeof(buf));
        }
        int vx = _width - 8 - TFT_getStringWidth(buf);
        if (vx < 8 + TFT_getStringWidth((char*)menu_labels[row]) + 6) vx = 8 + TFT_getStringWidth((char*)menu_labels[row]) + 6;
        TFT_print(buf, vx, y + 5);
        y += MENU_ROWH;
    }
    // scroll indicator (top-right only; bottom is the hint bar)
    if (M_COUNT > MENU_VISIBLE && first > 0) {
        _fg = col;
        TFT_print((char*)"^", _width - 12, 6);
    }
    // navigation hint bar: buttons are on the right side of the board
    int hy = _height - 13;
    TFT_drawFastHLine(4, hy - 3, _width - 8, col);
    _fg = col;
    if (!menu_edit) {
        TFT_fillTriangle(8, hy + 7, 18, hy + 7, 13, hy, col);                              // up arrow
        TFT_print((char*)"PWR", 22, hy);
        TFT_fillTriangle(_width / 2, hy, _width / 2 + 10, hy, _width / 2 + 5, hy + 7, col); // down arrow
        TFT_print((char*)"PLUS", _width / 2 + 14, hy);
        TFT_fillCircle(_width - 46, hy + 4, 4, col);
        TFT_print((char*)"OK", _width - 38, hy);
    } else {
        TFT_fillTriangle(8, hy + 3, 16, hy, 16, hy + 6, col);                                // left arrow
        TFT_fillTriangle(22, hy, 22, hy + 6, 30, hy + 3, col);                               // right arrow
        TFT_print((char*)"PWR/PLUS", 34, hy);
        TFT_fillCircle(_width - 62, hy + 4, 4, col);
        TFT_print((char*)"OK=save", _width - 54, hy);
    }
    _bg = TFT_WHITE;
}

// =============================================================================
// TOUCH PANEL (CST816, Waveshare ESP32-S3-Touch-LCD-1.54)
//  menu closed : any tap opens the settings menu (like PLUS short press)
//  menu open   : tap a row = select it; tap the selected row = activate
//                (enter edit / execute action); while editing, tap the left
//                third = value-1, right third = value+1, middle = confirm.
//                Tap the title area or the bottom hint bar = back / exit.
//  The three physical buttons keep working exactly as before, in parallel.
// =============================================================================
static void touch_handle(int x, int y)
{
    if (!menu_on) {
        menu_open();
        return;
    }
    // title area or bottom hint bar -> back / exit menu
    if (y < MENU_Y0 || y >= _height - 16) {
        menu_back();
        return;
    }
    int idx = (y - MENU_Y0) / MENU_ROWH;
    if (idx < 0 || idx >= MENU_VISIBLE) return;
    int row = menu_first_row + idx;
    if (row < 0 || row >= M_COUNT) return;

    if (row != menu_index) {
        if (menu_edit) menu_edit = 0; // switching row cancels the current edit
        menu_index = (int8_t)row;
        menu_refresh = 1;
        return;
    }
    // tap on the already-selected row
    if (!menu_edit) {
        menu_activate(); // enter edit mode / execute action row
        return;
    }
    // editing: left third = value-1, right third = value+1, middle = confirm
    if (x < _width / 3) {
        menu_prev();
    } else if (x > (2 * _width) / 3) {
        menu_next();
    } else {
        menu_activate(); // confirm & save the edited value
    }
}

static void touch_task(void *arg)
{
    int x = 0, y = 0;
    ESP_LOGI("TOUCH", "[touch task start] available=%d", touch_available);
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(40));
        if (!touch_available || screen_on != 1) {
            touch_prev_down = 0;
            continue;
        }
        int down = touch_poll(&x, &y) ? 1 : 0;
        if (down && !touch_prev_down) {
            // press edge, with a small debounce so one tap = one action
            int64_t now = esp_timer_get_time();
            if (now - touch_last_us > 250000) {
                touch_last_us = now;
                ESP_LOGI("TOUCH", "tap at %d,%d (menu_on=%d)", x, y, menu_on);
                touch_handle(x, y);
            }
        }
        touch_prev_down = (uint8_t)down;
    }
}

static void auto_button_task(void *pvParameters) {
    ESP_LOGI("BUTTON", "[button task start]");
    while (1) {
        int element;
        if (xQueueReceive(button_queue, &element, portMAX_DELAY)) {
            ESP_LOGI("BUTTON", "[auto push button]");
            uint8_t notify_data[2];
            notify_data[0] = 0x03;
            notify_data[1] = 0xff;

            esp_ble_gatts_send_indicate(last_if,
                    last_conn_id,
                    led_button_handle_table[IDX_CHAR_BUTTON_VAL],
                    sizeof (notify_data), notify_data, false);
        }
    }
}

static void main_task(void *pvParameters) {
    int16_t task_time = 0;
    charging_prev = charging;
    current_time = waiting_time;
    while (1) {
        // expire the settings overlay back to the normal screen
        if (screen_on == 1 && settings_overlay_on && esp_timer_get_time() >= settings_overlay_until) {
            settings_overlay_on = 0;
            refresh_screen = 1;
        }
        if (display_state == 3) {
            // Connected
            sleep(1); //wait for one second
            task_time++;
            second--;
            if (second == -1) {
                second = 59;
                minute--;
            }
            if (minute == -1) {
                minute = 0;
                second = 0;
                ESP_LOGI("CLOCK", "Time is up, restarting now..");
                nvs_write();
                fflush(stdout);
                esp_restart();
            }
            if (charging_prev != charging) {
                charging_prev = charging;
                if (charging == 0) {
                    screensaver = screensaver_time;
                }
            }
            if (screensaver > 0 && charging == 0) {
                screensaver--;
                if (screensaver == 0) {
                    #if GPIO_OUTPUT_IO >= 0
                    gpio_set_level(GPIO_OUTPUT_IO, 0);
#endif
                    screen_on = 0;
                    settings_overlay_on = 0;
                    menu_on = 0;
                    set_backlight(0);
                }
            }
            
            if (refresh_screen == 1 && !settings_overlay_on && !menu_on) {
                draw_screen();
            }

            if (screen_on == 1 && !settings_overlay_on && !menu_on) {
                draw_stats();
                if (task_time % 5 == 0 || refresh_screen == 1) {
                    draw_battery();
                }
                if (task_time % 10 == 0) {
                    nvs_write();
                }
            }
        } else {
            // Ready
            if (display_state == 1) current_time--;
            sleep(1);
            task_time++;
            if (screen_on == 1 && !settings_overlay_on) {
                draw_status();
                draw_stats();
                if (task_time % 5 == 0 || refresh_screen == 1) {
                    draw_battery();
                }
            }

            if (refresh_screen == 1 && !settings_overlay_on) {
                draw_screen();
            }
            
            if (charging == 1 || OPTION_USE_SLEEP == 0) {
                current_time = waiting_time + 2;
            } else {
                if (current_time == 0) {
                    // deep sleep
                    nvs_write();
                    fflush(stdout);
                    esp_bluedroid_disable();
                    esp_bt_controller_disable();
#if !CONFIG_IDF_TARGET_ESP32S3
                    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_OFF);
                    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_FAST_MEM, ESP_PD_OPTION_OFF);
#endif
                    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_OFF);
                    esp_sleep_pd_config(ESP_PD_DOMAIN_XTAL, ESP_PD_OPTION_OFF);
                    set_backlight(0); // backlight off during deep sleep
                    esp_deep_sleep_start();
                }
            }
        }
        // Battery protection: cut the load if the cell gets critically low
        // (deep discharge damages the LiPo / swelling risk). Skipped while
        // charging (USB present) or if the ADC reads ~0 (no battery connected).
        if (task_time % 5 == 0) {
            uint32_t mv = calculate_battery();
            if (!charging && mv > 2500 && mv < BATTERY_CUTOFF_MV) {
                if (++low_batt_count >= 2) {
                    ESP_LOGW("BATTERY", "vbat=%lu mV critically low: cutting power to protect the cell", (unsigned long) mv);
                    if (screen_on == 1 && !menu_on) {
                        TFT_fillRect(0, _height / 2 - 20, _width, 40, TFT_WHITE);
                        TFT_setFont(MAIN_FONT, NULL);
                        _fg = colors[2]; // red
                        char msg[] = "BATT LOW";
                        TFT_print(msg, (_width - TFT_getStringWidth(msg)) / 2, _height / 2 - TFT_getfontheight() / 2);
                        _fg = colors[font_color];
                    }
                    nvs_write();
                    fflush(stdout);
                    vTaskDelay(2000 / portTICK_PERIOD_MS);
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
                    gpio_hold_dis(POWER_LATCH_GPIO);
                    gpio_set_level(POWER_LATCH_GPIO, 0); // board powers off on battery
#endif
                    set_backlight(0);
                    esp_deep_sleep_start(); // fallback if still powered (USB)
                }
            } else {
                low_batt_count = 0;
            }
        }
        // draw the settings overlay on top of everything while active
        if (screen_on == 1 && settings_overlay_on && !menu_on) {
            draw_settings_overlay();
        }
        // full-screen settings menu (takes over the display while open)
        if (screen_on == 1 && menu_on && menu_refresh) {
            draw_menu();
            menu_refresh = 0;
        }
        refresh_screen = 0;
    }
}

static void gpio_task(void* arg) {
    uint32_t io_num;
    uint8_t pressed0 = 1;
    uint8_t pressed1 = 1;
    int64_t press0_time = 0;
    int64_t press1_time = 0;
    for (;;) {
        if (xQueueReceive(gpio_evt_queue, &io_num, portMAX_DELAY)) {
            //printf("GPIO[%d] intr, val: %d\n", io_num, gpio_get_level(io_num));
            switch (io_num) {
                case GPIO_INPUT_IO_0:
                    // PLUS button: short press = open menu (or next/value+), long press = activate/confirm (or cycle color at home)
                    if (screen_on == 1) {
                        if (gpio_get_level(io_num) == 0) {
                            if (pressed0 == 1) {
                                pressed0 = 0;
                                press0_time = esp_timer_get_time();
                            }
                        } else {
                            if (pressed0 == 0) {
                                if (menu_on) {
                                    if (esp_timer_get_time() - press0_time >= 1200000) {
                                        menu_activate();
                                    } else {
                                        menu_next();
                                    }
                                } else if (esp_timer_get_time() - press0_time >= 1200000) {
                                    // long press at home: change color (previous behavior)
                                    if (font_color < color_size - 1) {
                                        font_color++;
                                    } else {
                                        font_color = 0;
                                    }
                                    _fg = colors[font_color];
                                    pokemon_changed = 2000; //trigger update
                                    refresh_screen = 1;
                                    if (display_state == 3) {
                                        pokemon_changed++;
                                    }
                                    nvs_write();
                                } else {
                                    // short press at home: open the on-screen menu
                                    menu_open();
                                }
                            }
                            pressed0 = 1;
                        }
                    }
                    break;
                case GPIO_INPUT_IO_1:
                    // PWR button: short press cycles backlight 3->2->1->0->screen off,
                    // long press toggles the screen on/off immediately
                    if (gpio_get_level(io_num) == 0) {
                        if (pressed1 == 1) {
                            pressed1 = 0;
                            press1_time = esp_timer_get_time();
                        }
                    } else {
                        if (pressed1 == 0) {
                            int64_t held = esp_timer_get_time() - press1_time;
                            if (menu_on && held < 4000000) {
                                if (held >= 1200000) {
                                    menu_back(); // long = back / exit menu
                                } else {
                                    menu_prev(); // short = previous row / value-
                                }
                                pressed1 = 1;
                                break;
                            }
                            if (held >= 4000000) {
                                // very long press: power off — cut the battery latch
                                // (on USB power VSYS stays on, only the screen goes off)
                                ESP_LOGI("GPIO", "PWR held >= 4s: cutting power latch");
                                screensaver = 0;
                                screen_on = 0;
                                settings_overlay_on = 0;
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
                                gpio_hold_dis(POWER_LATCH_GPIO);
                                gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
                            } else if (held >= 1200000) {
                                // long press: screen on/off toggle
                                if (screen_on == 1) {
                                    screensaver = 0;
                                    screen_on = 0;
                                    settings_overlay_on = 0;
                                    menu_on = 0;
                                } else {
                                    screensaver = screensaver_time;
                                    screen_on = 1;
                                    backlight_level = 3;
                                    pokemon_changed = 2000; //trigger update
                                    refresh_screen = 1;
                                }
                            } else {
                                // short press: cycle backlight level, then screen off
                                if (screen_on == 0) {
                                    screensaver = screensaver_time;
                                    screen_on = 1;
                                    backlight_level = 3;
                                    pokemon_changed = 2000; //trigger update
                                    refresh_screen = 1;
                                } else if (backlight_level > 0) {
                                    backlight_level--;
                                } else {
                                    screensaver = 0;
                                    screen_on = 0;
                                    settings_overlay_on = 0;
                                    menu_on = 0;
                                }
                                if (screen_on == 1 && !menu_on) {
                                    ui_show_settings_overlay();
                                }
                                nvs_write(); // persist backlight level
                            }
                            #if GPIO_OUTPUT_IO >= 0
            gpio_set_level(GPIO_OUTPUT_IO, screen_on);
#endif
                            set_backlight(screen_on);
                            if (screen_on == 0) {
                                display_clean();
                            }
                        }
                        pressed1 = 1;
                    }
                    break;
            }
        }
    }
}

// =============================================================================
//                                GPIO
// =============================================================================

void configure_gpio() {
    gpio_config_t io_conf;
    io_conf.intr_type = GPIO_INTR_ANYEDGE; //GPIO_PIN_INTR_POSEDGE; //GPIO_INTR_ANYEDGE 
    io_conf.pin_bit_mask = GPIO_INPUT_PIN_SEL;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_down_en = 1;
    io_conf.pull_up_en = 1;
    esp_err_t error = gpio_config(&io_conf);
    if (error != ESP_OK) {
        printf("error configuring inputs \n");
    }

#if GPIO_OUTPUT_PIN_SEL != 0
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = GPIO_OUTPUT_PIN_SEL;
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en = 0;
    error = gpio_config(&io_conf);
    if (error != ESP_OK) {
        printf("error configuring outputs \n");
    }
#endif

    //create a queue to handle gpio event from isr
    gpio_evt_queue = xQueueCreate(10, sizeof (uint32_t));
    //start gpio task
    xTaskCreate(gpio_task, "gpio_task", 8192, NULL, 10, NULL);
    if (touch_available) {
        xTaskCreate(touch_task, "touch_task", 4096, NULL, 10, NULL);
    }

    gpio_install_isr_service(ESP_INTR_FLAG_DEFAULT);
    //hook isr handler for specific gpio pin
    gpio_isr_handler_add(GPIO_INPUT_IO_0, gpio_isr_handler, (void*) GPIO_INPUT_IO_0);
#if GPIO_INPUT_IO_1 >= 0
    gpio_isr_handler_add(GPIO_INPUT_IO_1, gpio_isr_handler, (void*) GPIO_INPUT_IO_1);
#endif
}

static void IRAM_ATTR gpio_isr_handler(void* arg) {
    uint32_t gpio_num = (uint32_t) arg;
    xQueueSendFromISR(gpio_evt_queue, &gpio_num, NULL);
}

// =============================================================================
//                                  NVS
// =============================================================================

void nvs_init() {
    // Initialize NVS
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS partition was truncated and needs to be erased
        // Retry nvs_flash_init
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void nvs_read() {
    ESP_LOGI("NVS", "Opening Non-Volatile Storage (NVS) handle... ");
    nvs_handle my_handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGI("NVS", "Error (%s) opening NVS handle!", esp_err_to_name(err));
    } else {
        ESP_LOGI("NVS", "Done");

        // Read
        int16_t _pokemon_seen = 0; // value will default to 0, if not set yet in NVS
        int16_t _pokemon_caught = 0;
        int16_t _pokestops = 0;
        int8_t _font_color = 0;
        int8_t _minute = 60;
        int8_t _second = 0;
		int8_t _device = 0;
        err = nvs_get_i16(my_handle, "pokemon_seen", &_pokemon_seen);
        if (err == ESP_OK) {
            pokemon_seen = _pokemon_seen;
            ESP_LOGI("NVS", "Done");
        }
        err = nvs_get_i16(my_handle, "pokemon_caught", &_pokemon_caught);
        if (err == ESP_OK) {
            pokemon_caught = _pokemon_caught;
            ESP_LOGI("NVS", "Done");
        }
        err = nvs_get_i16(my_handle, "pokestops", &_pokestops);
        if (err == ESP_OK) {
            pokestops = _pokestops;
            ESP_LOGI("NVS", "Done");
        }
        err = nvs_get_i8(my_handle, "font_color", &_font_color);
        if (err == ESP_OK) {
            font_color = _font_color;
            ESP_LOGI("NVS", "Done");
        }
        err = nvs_get_i8(my_handle, "minute", &_minute);
        if (err == ESP_OK) {
            minute = _minute;
            ESP_LOGI("NVS", "Done");
        }
        err = nvs_get_i8(my_handle, "second", &_second);
        if (err == ESP_OK) {
            second = _second;
            ESP_LOGI("NVS", "Done");
        }
		err = nvs_get_i8(my_handle, "device", &_device);
        if (err == ESP_OK) {
            device = _device;
            ESP_LOGI("NVS", "Done");
        }
        int8_t _bkl = 3;
        err = nvs_get_i8(my_handle, "backlight", &_bkl);
        if (err == ESP_OK && _bkl >= 0 && _bkl <= 3) {
            backlight_level = _bkl;
            ESP_LOGI("NVS", "backlight level=%d", backlight_level);
        }

        // Close
        nvs_close(my_handle);
    }
}

void nvs_write() {
    if (nvs_lock == 0) {
        nvs_lock = 1;
        ESP_LOGI("NVS", "Opening Non-Volatile Storage (NVS) handle... ");
        nvs_handle my_handle;
        esp_err_t err = nvs_open("storage", NVS_READWRITE, &my_handle);
        if (err != ESP_OK) {
            ESP_LOGI("NVS", "Error (%s) opening NVS handle!", esp_err_to_name(err));
        } else {
            ESP_LOGI("NVS", "Done");

            // Write
            err = nvs_set_i16(my_handle, "pokemon_seen", pokemon_seen);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
            err = nvs_set_i16(my_handle, "pokemon_caught", pokemon_caught);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
            err = nvs_set_i16(my_handle, "pokestops", pokestops);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }

            err = nvs_set_i8(my_handle, "font_color", font_color);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
            
            err = nvs_set_i8(my_handle, "minute", minute);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
            err = nvs_set_i8(my_handle, "second", second);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
			err = nvs_set_i8(my_handle, "device", device);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }
            err = nvs_set_i8(my_handle, "backlight", (int8_t) backlight_level);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }

            // Commit written value.
            // After setting any values, nvs_commit() must be called to ensure changes are written
            // to flash storage. Implementations may write to storage at other times,
            // but this is not guaranteed.
            ESP_LOGI("NVS", "Committing updates in NVS ... ");
            err = nvs_commit(my_handle);
            if (err == ESP_OK) {
                ESP_LOGI("NVS", "Done");
            }

            // Close
            nvs_close(my_handle);
        }
        nvs_lock = 0;
    }
}

int8_t nvs_check_stats_change() {
    if (display_state == 3) {
        if (pokemon_changed != (pokemon_seen + pokemon_caught + pokestops)) {
            pokemon_changed = (pokemon_seen + pokemon_caught + pokestops);
            return 1;
        }
    }
    return 0;
}

// =============================================================================
//                                DISPLAY
// =============================================================================

void init_display() {
    esp_err_t ret;

    // Display config
    tft_disp_type = DEFAULT_DISP_TYPE;
    _width = DEFAULT_TFT_DISPLAY_WIDTH; // smaller dimension
    _height = DEFAULT_TFT_DISPLAY_HEIGHT; // larger dimension
    max_rdclock = 8000000;

    // Initialize pins
    TFT_PinsInit();

    // Configure SPI bus and attach the display device (standard spi_master driver)
    spi_bus_config_t buscfg = {
        .miso_io_num = PIN_NUM_MISO, // set SPI MISO pin (-1 if not connected)
        .mosi_io_num = PIN_NUM_MOSI, // set SPI MOSI pin
        .sclk_io_num = PIN_NUM_CLK, // set SPI CLK pin
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 8 * 1024,
    };
    ret = spi_bus_initialize(SPI_BUS, &buscfg, SPI_DMA_CH_AUTO);
    assert(ret == ESP_OK);

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = DEFAULT_SPI_CLOCK, // clock out at DEFAULT_SPI_CLOCK
        .mode = 0, // SPI mode 0
        .spics_io_num = -1, // we will use external CS pin
        .queue_size = 7,
    };

    ret = spi_bus_add_device(SPI_BUS, &devcfg, &disp_spi);
    assert(ret == ESP_OK);
    ESP_LOGI("SPI", "display device added to spi bus (%d)", SPI_BUS);

    // ==== Test select/deselect ====
    ret = disp_select();
    assert(ret == ESP_OK);
    ret = disp_deselect();
    assert(ret == ESP_OK);

    ESP_LOGI("SPI", "attached display device");

    // Initialize display
    ESP_LOGI("SPI", "display init...");
    TFT_display_init();
    TFT_invertDisplay(INVERT_ON);

    TFT_resetclipwin();
    TFT_setRotation(LANDSCAPE);
    display_clean();
    TFT_setFont(MAIN_FONT, NULL);
    _fg = colors[font_color];
    _bg = TFT_WHITE; //TFT_WHITE;
    // Red = Cyan
    // Green = Pink
    // Yellow = Blue (dark)
    ESP_LOGI("SPI", "Done");
}


// Backlight: on the Waveshare board GPIO46 is driven by LEDC PWM so we get
// several brightness levels (3=100%, 2=65%, 1=30%, 0=off while the panel stays on).
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
static const uint32_t backlight_duty[4] = {0, 308, 666, 1023}; // 10-bit duty: 0/30/65/100%

void backlight_init(void) {
    ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&tcfg);
    ledc_channel_config_t ccfg = {
        .gpio_num = PIN_NUM_BCKL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&ccfg);
    set_backlight(screen_on);
    ESP_LOGI("GPIO", "backlight PWM on GPIO%d, level=%u", PIN_NUM_BCKL, backlight_level);
}
#endif

// Turn the LCD backlight on/off together with the screen state;
// when on, the current backlight_level (0..3) is applied.
static void set_backlight(uint8_t on) {
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    uint8_t lvl = backlight_level > 3 ? 3 : backlight_level;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, on ? backlight_duty[lvl] : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
#elif PIN_NUM_BCKL > 0
    gpio_set_level(PIN_NUM_BCKL, on ? PIN_BCKL_ON : PIN_BCKL_OFF);
#endif
}

// ---------------------------------------------------------------------------
// On-screen settings overlay (shown for 5s after a button/app settings change)
// ---------------------------------------------------------------------------
void ui_show_settings_overlay(void) {
    if (menu_on) return;
    settings_overlay_on = 1;
    settings_overlay_until = esp_timer_get_time() + 5000000LL;
}

void ui_hide_settings_overlay(void) {
    settings_overlay_on = 0;
    refresh_screen = 1;
}

void draw_settings_overlay(void) {
    const control_settings_t *cs = control_get_settings();
    uint16_t px = 6, py = 34, pw = _width - 12, ph = 172;
    TFT_fillRect(px, py, pw, ph, TFT_WHITE);
    TFT_drawRect(px, py, pw, ph, colors[font_color]);

    _fg = colors[font_color];
    _bg = TFT_WHITE;
    char title[] = "SETTINGS";
    TFT_setFont(MAIN_FONT, NULL);
    TFT_print(title, (_width - TFT_getStringWidth(title)) / 2, py + 6);

    TFT_setFont(DETAIL_FONT, NULL);
    char buf[40];
    int y = py + 38;
    const char *bt = display_state == 3 ? "Connected" : (display_state == 2 ? "Connecting" : "Ready");
    snprintf(buf, sizeof (buf), "BT    %s", bt);
    TFT_print(buf, px + 8, y); y += 17;
    uint32_t mv = calculate_battery();
    snprintf(buf, sizeof (buf), "Batt  %u%% %lumV%s%s", battery_char_value[0], (unsigned long) mv,
             charging ? " CHG" : "", (!charging && mv > 2500 && mv < BATTERY_WARN_MV) ? " LOW" : "");
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "Conn  %u max", cs->max_connections);
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "LED   %s", cs->led_enabled ? "on" : "off");
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "Auto  %s%s", cs->autospin ? "spin" : "-", cs->catch_mode ? "+catch" : "");
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "Log   %u", cs->log_level);
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "Bkl   %u%s", backlight_level, backlight_level == 0 ? " (off)" : "");
    TFT_print(buf, px + 8, y); y += 17;
    snprintf(buf, sizeof (buf), "Dev   %d", device);
    TFT_print(buf, px + 8, y);
}

void display_clean() {
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
}

void display_clean_status() {
    TFT_fillRect(0, _height-20, _width, 20, TFT_WHITE);
}

void display_clean_stats() {
    TFT_fillRect(27, 7, 32, 14, TFT_WHITE);
    TFT_fillRect(27+64, 7, 32, 14, TFT_WHITE);
    TFT_fillRect(27+128, 7, 32, 14, TFT_WHITE);
}

void draw_screen() {
    // Lines
    color_t col = colors[font_color];
    uint8_t y = 14;
    uint8_t x = 14;
    
    TFT_drawFastHLine(0, (y*2), _width, col);
    TFT_drawFastHLine(0, _height - (y*2), _width, col);
    
    // Pokeball icon
    TFT_drawCircle(x, y, 3, col);
    TFT_drawCircle(x, y, 8, col);
    
    TFT_drawFastHLine(x - 8, y, 6, col);
    TFT_drawFastHLine(x + 3, y, 6, col);
    x += 64;
    
    // Cloud icon
    TFT_drawArc(x - 1, y - 4, 4, 4, 270, 180, col, TFT_WHITE);
    TFT_drawArc(x + 8, y - 2, 4, 4, 270, 180, col, TFT_WHITE);
    TFT_drawArc(x - 5, y + 5, 4, 4, 0, 270, col, TFT_WHITE);
    
    TFT_drawFastHLine(x - 8, y - 1, 8, col);
    TFT_drawFastHLine(x + 1, y + 1, 8, col);
    TFT_drawFastHLine(x - 11, y + 2, 7, col);
    x += 64;
    
    // Pokeball icon
    TFT_drawCircle(x, y, 4, col);
    TFT_drawCircle(x, y, 8, col);
    
    TFT_drawFastHLine(x - 8, y - 2, 5, col);
    TFT_drawFastHLine(x - 8, y + 1, 5, col);
    TFT_drawFastHLine(x + 3, y - 2, 5, col);
    TFT_drawFastHLine(x + 3, y + 1, 5, col);
    
    TFT_fillRect(x - 8, y - 1, 18, 2, TFT_WHITE);
    TFT_fillCircle(x, y, 1, col);
}

void draw_status() {
    if (display_state_old != display_state) {
        display_state_old = display_state;
        display_clean_status();
    }
    char *str;
    if (display_state == 0) {
        // Draw splash
        TFT_setFont(POKEMON48_FONT, NULL);
        str = "Sulpog";
        TFT_print(str, ((dispWin.x2 - dispWin.x1) / 2) - (TFT_getStringWidth(str) / 2), (dispWin.y2 - dispWin.y1) / 2 - (TFT_getfontheight() / 2));
        return;
    } else if (display_state == 1) {
        // Ready state — clear the bottom strip every redraw so the countdown never smears
        display_clean_status();
        display_state_ready = charging;
        char outbuf[16];
        TFT_setFont(DETAIL_FONT, NULL);
        int base_y = (_height - 14) - (TFT_getfontheight() / 2);
        if (charging == 1 || OPTION_USE_SLEEP == 0) {
            snprintf(outbuf, sizeof (outbuf), "Ready");
            TFT_print(outbuf, (_width / 2) - (TFT_getStringWidth(outbuf) / 2), base_y);
        } else {
            // countdown at bottom-left, "Ready" right next to it
            snprintf(outbuf, sizeof (outbuf), "%02d", current_time);
            TFT_print(outbuf, 4, base_y);
            int rx = 4 + TFT_getStringWidth(outbuf) + 8;
            snprintf(outbuf, sizeof (outbuf), "Ready");
            TFT_print(outbuf, rx, base_y);
        }
        return;
    } else if (display_state == 2) {
        // Connecting
        TFT_fillRect((_width / 2) - 20, _height * 0.7, 40, 13, TFT_WHITE);
        TFT_setFont(DETAIL_FONT, NULL);
        str = "Connecting";
    } else {
        // Connected
        TFT_setFont(DETAIL_FONT, NULL);
        str = "";
        //TODO: draw bluetooth device name
    }
    TFT_print(str, (_width / 2) - (TFT_getStringWidth(str) / 2), (_height - 14) - (TFT_getfontheight() / 2));
}

void draw_stats() {
    //stats
    if (nvs_check_stats_change() == 1 || display_state < 3 || refresh_screen == 1) {
        TFT_setFont(DETAIL_FONT, NULL);

        //draw catches
        char outbuf[8];
        snprintf(outbuf, sizeof (outbuf), "%u", pokemon_caught);
        TFT_print(outbuf, 28, 9);
        
        //draw flees
        char outbuf2[8];
        snprintf(outbuf2, sizeof (outbuf2), "%u", pokemon_seen-pokemon_caught);
        TFT_print(outbuf2, 28+64, 9);
        
        //draw stops
        char outbuf3[8];
        snprintf(outbuf3, sizeof (outbuf3), "%u", pokestops);
        TFT_print(outbuf3, 28+128, 9);
    }

    //clock
    //TFT_setFont(MAIN_FONT, NULL);
    TFT_setFont(DIGITAL32_FONT, NULL);
    char str[16];
    snprintf(str, sizeof (str), "%02d:%02d", minute, second);
    uint8_t ww = TFT_getStringWidth(str);
    TFT_print(str, ((dispWin.x2 - dispWin.x1) / 2) - (ww / 2), (dispWin.y2 - dispWin.y1) / 2 - (TFT_getfontheight() / 2));
}

void draw_device() {
	char str[5];
    snprintf(str, sizeof (str), "%i", device);
	TFT_setFont(DETAIL_FONT, NULL);
	TFT_print(str, _width-10, (_height - 14) - (TFT_getfontheight() / 2));
}

static adc_oneshot_unit_handle_t adc1_handle = NULL;

uint32_t calculate_battery() {
    // Battery voltage in millivolts, measured on BATTERY_ADC_CHANNEL through
    // the board's resistor divider (BATTERY_DIVIDER_COEF, x2 on the Waveshare).
    uint32_t adc_reading = 0;
    uint8_t NO_OF_SAMPLES = 64;
    int raw = 0;
    static adc_cali_handle_t cali_handle = NULL;

    if (adc1_handle == NULL) {
        adc_oneshot_unit_init_cfg_t init_config = {
            .unit_id = ADC_UNIT_1,
            .ulp_mode = ADC_ULP_MODE_DISABLE,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle));
        adc_oneshot_chan_cfg_t chan_config = {
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, BATTERY_ADC_CHANNEL, &chan_config));
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t cali_config = {
            .unit_id = ADC_UNIT_1,
            .chan = BATTERY_ADC_CHANNEL,
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        if (adc_cali_create_scheme_curve_fitting(&cali_config, &cali_handle) != ESP_OK) {
            cali_handle = NULL;
        }
#endif
    }

    for (int i = 0; i < NO_OF_SAMPLES; i++) {
        if (adc_oneshot_read(adc1_handle, BATTERY_ADC_CHANNEL, &raw) == ESP_OK) {
            adc_reading += raw;
        }
    }
    adc_reading /= NO_OF_SAMPLES;

    // pin voltage in mV (calibrated when possible, ~3.1V full scale at 12dB otherwise)
    int pin_mv = 0;
    if (cali_handle) {
        if (adc_cali_raw_to_voltage(cali_handle, adc_reading, &pin_mv) != ESP_OK) {
            pin_mv = (adc_reading * 3100) / 4095;
        }
    } else {
        pin_mv = (adc_reading * 3100) / 4095;
    }

    // real battery voltage through the divider
    uint32_t vbat_mv = (uint32_t)pin_mv * BATTERY_DIVIDER_COEF;

    // charging: the onboard charger pulls the battery rail above 4.25V while USB is in
    charging = (vbat_mv >= 4150);

    // LiPo percentage: 3.0V..4.2V -> 0..100%
    if (vbat_mv <= 3000) battery_char_value[0] = 0;
    else if (vbat_mv >= 4200) battery_char_value[0] = 100;
    else battery_char_value[0] = (uint8_t)(((vbat_mv - 3000) * 100) / 1200);

    static bool bat_logged = false;
    if (!bat_logged) {
        bat_logged = true;
        ESP_LOGI("BATTERY", "raw=%lu pin=%dmV vbat=%lumV chg=%d", (unsigned long)adc_reading, pin_mv, (unsigned long)vbat_mv, charging);
    }

    return vbat_mv;
}

void draw_battery() {
    //draw battery number
    //TFT_setFont(DETAIL_FONT, NULL);
    uint32_t adc_reading = calculate_battery();

    // low battery warning next to the icon
    if (!charging && adc_reading > 2500 && adc_reading < BATTERY_WARN_MV) {
        TFT_setFont(DETAIL_FONT, NULL);
        _fg = colors[2]; // red
        char low[] = "LOW";
        TFT_print(low, _width - 30 - TFT_getStringWidth(low) - 6, 14 - (TFT_getfontheight() / 2));
        _fg = colors[font_color];
    }

    /*uint16_t length = snprintf(NULL, 0, "%u", adc_reading);
    char* battery_str = malloc(length + 1);
    snprintf(battery_str, length + 1, "%u", adc_reading);
    uint8_t w = TFT_getStringWidth(battery_str);
    uint8_t h = TFT_getfontheight(battery_str);
    TFT_print(battery_str, _width - w - 3, _height - h - 5);
    free(battery_str);*/

    uint8_t x = _width - 30;
    uint8_t y = 14;

    uint8_t width = 24;
    uint8_t height = 14;
    // adc_reading is now the battery voltage in mV; map 3000..4200mV onto the icon
    adc_reading = (adc_reading > 3000) ? adc_reading : 3000;
    adc_reading = (adc_reading < 4200) ? adc_reading : 4200;
    uint8_t part = ((float) (adc_reading - 3000) / (float) (4200 - 3000)) * (width - 4);

    TFT_drawRect(x, y - (height / 2), width, height, colors[font_color]);
    TFT_fillRect(x + width, (uint8_t) y - (height / 4), (uint8_t) (width / 8), (uint8_t) (height / 2), colors[font_color]);

    TFT_fillRect(x + 2, y - (height / 2) + 2, part, height - 4, colors[font_color]);
    color_t black = {255, 255, 255};
    TFT_fillRect(x + 2 + part, y - (height / 2) + 2, (width - 4) - part, height - 4, black);

    // lightning bolt while charging (white over a full-enough fill, dark otherwise)
    if (charging) {
        color_t bolt = (part > (width - 4) / 2) ? black : colors[font_color];
        int cx = x + 2 + (width - 4) / 2;
        int top = y - (height / 2) + 2;
        int mid = y;
        int bot = y + (height / 2) - 2;
        TFT_fillTriangle(cx - 4, top + 1, cx + 2, top + 1, cx - 1, mid + 1, bolt);
        TFT_fillTriangle(cx - 1, mid - 1, cx + 4, mid - 1, cx + 1, bot, bolt);
    }
}

// =============================================================================
//                                MAIN
// =============================================================================

void app_main() {
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
    // Battery power latch (BAT_EN on GPIO2): the PWR button only powers the
    // board momentarily through P-FET Q2; holding GPIO2 HIGH keeps VSYS on so
    // the device keeps running from the LiPo when USB is unplugged.
    // gpio_hold_en keeps the latch alive during deep sleep.
    gpio_reset_pin(POWER_LATCH_GPIO);
    gpio_set_direction(POWER_LATCH_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(POWER_LATCH_GPIO, 1);
    gpio_hold_en(POWER_LATCH_GPIO);
#endif
	uint32_t vbat_boot = calculate_battery();
	if (!charging && vbat_boot > 2500 && vbat_boot < BATTERY_WARN_MV) {
		ESP_LOGW("BATTERY", "low battery at boot: %lu mV", (unsigned long) vbat_boot);
	}

    // NVS
    nvs_init();
    nvs_read();
	
	// Set device
	set_device(device);
	ESP_LOGI(GATTS_TABLE_TAG, "keys loaded: key[0..3]=%02x%02x%02x%02x blob[0..3]=%02x%02x%02x%02x mac=%02x:%02x:%02x:%02x:%02x:%02x",
		DEVICE_KEY[0], DEVICE_KEY[1], DEVICE_KEY[2], DEVICE_KEY[3],
		BLOB[0], BLOB[1], BLOB[2], BLOB[3],
		MAC[0], MAC[1], MAC[2], MAC[3], MAC[4], MAC[5]);

    // Draw
    init_display();

    // Touch panel (CST816, Touch-LCD-1.54). Probed on I2C: when the board has
    // no touch controller (plain LCD-1.54) this simply logs and the physical
    // buttons keep working alone.
    touch_available = touch_init() ? 1 : 0;
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    backlight_init(); // LEDC PWM on the backlight pin, applies backlight_level from NVS
#endif
    ESP_LOGI("DISPLAY", "Trying to draw something..");
    display_clean();
    draw_status();
    ESP_LOGI("DISPLAY", "Done");

    ESP_LOGI("GPIO", "Initialising button..");
    configure_gpio();
    ESP_LOGI("GPIO", "Done");
	
	// Check for device switch.
	// On battery the board is powered on BY pressing PWR, so a short press at boot
	// must NOT switch profile (that would load an empty slot and make BLE
	// undiscoverable). Only a long hold (>= 2.5 s) switches to the next
	// non-empty profile.
#if GPIO_INPUT_IO_1 >= 0
	if (gpio_get_level(GPIO_INPUT_IO_1) == 0) {
		int64_t t0 = esp_timer_get_time();
		while (esp_timer_get_time() - t0 < 2500000 && gpio_get_level(GPIO_INPUT_IO_1) == 0) {
			vTaskDelay(pdMS_TO_TICKS(50));
		}
		if (gpio_get_level(GPIO_INPUT_IO_1) == 0) {
			int8_t orig = device;
			bool found = false;
			for (int i = 1; i <= 6; i++) {
				int8_t cand = (int8_t)((orig + i) % 6);
				if (cand < 0) cand += 6;
				set_device((uint8_t)cand);
				bool empty = true;
				for (int m = 0; m < 6; m++) { if (MAC[m] != 0) { empty = false; break; } }
				if (!empty) { device = cand; found = true; break; }
			}
			if (!found) {
				device = orig;
				set_device((uint8_t)device);
			}
			nvs_write();
			ESP_LOGI("GPIO", "PWR held >= 2.5s at boot: profile %d -> %d", orig, device);
		} else {
			ESP_LOGI("GPIO", "PWR pressed at boot (power-on): keeping profile %d", device);
		}
	}
	draw_device();
#endif
	
    /* Initialize NVS. */
    esp_err_t ret;

    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);


    /* Configure parameters of an UART driver,
     * communication pins and install the driver */
    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE
    };

    uart_param_config(EX_UART_NUM, &uart_config);

    //Set UART log level
    esp_log_level_set(TAG, ESP_LOG_INFO);
    //Set UART pins (using UART0 default pins ie no changes.)
    uart_set_pin(EX_UART_NUM, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    //Install UART driver, and get the queue.
    uart_driver_install(EX_UART_NUM, BUF_SIZE * 2, BUF_SIZE * 2, 20, &uart0_queue, 0);

    button_queue = xQueueCreate(10, sizeof ( int));

    //Create a task to handler UART event from ISR
    xTaskCreate(uart_event_task, "uart_event_task", 8192, NULL, 12, NULL);

    xTaskCreate(auto_button_task, "auto_button_task", 8192, NULL, 12, NULL);

    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));

    memcpy(bt_mac, MAC, 6);
    memcpy(mac, MAC, 6);

    mac[5] -= 2; //TODO: check what happens if last byte is 0 or 1

    esp_base_mac_addr_set(mac);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable controller failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    esp_log_buffer_hex(GATTS_TABLE_TAG, cert_buffer, sizeof (cert_buffer));
    ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable controller failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_bluedroid_init();
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s init bluetooth failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_bluedroid_enable();
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable bluetooth failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_ble_gatts_register_callback(gatts_event_handler);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gatts register error, error code = %x", ret);
        return;
    }

    ret = esp_ble_gap_register_callback(gap_event_handler);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gap register error, error code = %x", ret);
        return;
    }

    ret = esp_ble_gatts_app_register(ESP_APP_ID);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gatts app register error, error code = %x", ret);
        return;
    }

    // companion-app control service (separate GATT profile)
    control_init();

    /* set the security iocap & auth_req & key size & init key response key parameters to the stack*/
    esp_ble_auth_req_t auth_req = ESP_LE_AUTH_BOND; //bonding with peer device after authentication
    esp_ble_io_cap_t iocap = ESP_IO_CAP_NONE; //set the IO capability to No output No input
    uint8_t key_size = 16; //the key size should be 7~16 bytes
    uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t rsp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, sizeof (uint8_t));
    /* If your BLE device act as a Slave, the init_key means you hope which types of key of the master should distribut to you,
    and the response key means which key you can distribut to the Master;
    If your BLE device act as a master, the response key means you hope which types of key of the slave should distribut to you,
    and the init key means which key you can distribut to the slave. */
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &init_key, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rsp_key, sizeof (uint8_t));


    esp_err_t local_mtu_ret = esp_ble_gatt_set_local_mtu(500);
    if (local_mtu_ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "set local  MTU failed, error code = %x", local_mtu_ret);
    }
    
    if (xHandleMainTask == NULL) {
        xTaskCreate(main_task, "main_task", 8192, NULL, 12, &xHandleMainTask);
    }
    
    display_clean();
    draw_screen();
    display_state = 1;
}