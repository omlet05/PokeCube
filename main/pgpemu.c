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
#include "driver/rtc_io.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "esp_attr.h"

#include "esp_system.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "pgpemu.h"
#include "control.h"

static void set_backlight(uint8_t on);
static void set_backlight_level(uint8_t on, uint8_t level);
void backlight_init(void);
void ui_show_settings_overlay(void);
void ui_hide_settings_overlay(void);
void draw_settings_overlay(void);
void draw_battery_critical(void);
uint32_t calculate_battery(void);
static void render_home(void);
static void render_home_dynamic(uint8_t dirty, uint8_t battery_dirty);
static void ui_set_refresh(void);
static uint8_t ui_take_refresh(void);
static void ui_clear_refresh(void);
#include "pgp-cert.h"
#include "secrets.h"
#include "touch.h"
#include "esp_gatt_common_api.h"

#include "tftspi.h"
#include "tft.h"
//#include "spiffs_vfs.h" //not needed
#include <time.h>
#include <unistd.h>
#include <string.h>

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
uint8_t auto_lock_enabled = 0;
uint8_t menu_timeout_time = 30;
static uint8_t menu_idle = 30;

// The embedded fonts are ASCII-only, so French UI strings intentionally avoid
// accents. Logs remain in English to keep diagnostics unambiguous.
enum { UI_LANG_EN = 0, UI_LANG_FR = 1 };
static uint8_t ui_language = UI_LANG_EN;
static const char *ui_tr(const char *english, const char *french)
{
    return ui_language == UI_LANG_FR ? french : english;
}

uint8_t waiting_time = 60;
uint8_t current_time = 60;

uint8_t charging = 0;
uint8_t screen_on = 1;
uint8_t backlight_level = 3; // 0=off, 1..3 = PWM duty levels

// Manual screen lock. RTC_NOINIT keeps the lock across Ready deep sleep; the
// magic distinguishes retained state from random memory after a power cycle.
#define UI_LOCK_HOLD_US   3000000LL
#define UI_LOCK_RTC_MAGIC 0x4C4F434BUL
static volatile uint8_t screen_locked = 0;
static RTC_NOINIT_ATTR uint32_t ui_lock_rtc_magic;
static RTC_NOINIT_ATTR uint8_t ui_lock_rtc_value;
static uint8_t lock_touch_active = 0;
static int64_t lock_touch_started_us = 0;
static uint8_t lock_progress = 0;
static uint8_t lock_refresh = 1;
static uint8_t lock_progress_dirty = 0;

static uint8_t settings_overlay_on = 0;
static int64_t settings_overlay_until = 0; // esp_timer_get_time() deadline, microseconds
static volatile uint8_t settings_overlay_request = 0;
static volatile uint8_t settings_overlay_hide_request = 0;
static uint8_t overlay_refresh = 1;
static uint8_t ui_screen_dirty = 1;
#define UI_DIRTY_STATS     0x01
#define UI_DIRTY_CLOCK     0x02
#define UI_DIRTY_COUNTDOWN 0x04
static uint8_t ui_dynamic_dirty = 0; // bitmask; a clock tick never dirties stats
static uint8_t ui_battery_dirty = 0;

// All menu state is owned by main_task. Input tasks only post events.
static uint8_t menu_on = 0;
static int8_t  menu_index = 0;
static uint8_t menu_edit = 0;
static int     menu_edit_value = 0;
static uint8_t menu_backlight_preview = 3; // live duty only; saved level stays unchanged until OK
static uint8_t menu_refresh = 1;
enum { MENU_CONFIRM_NONE, MENU_CONFIRM_POWEROFF, MENU_CONFIRM_RESTART };
static uint8_t menu_confirm = MENU_CONFIRM_NONE;

// touch panel (CST816S on the Waveshare ESP32-S3-Touch-LCD-1.54); probed at
// boot - when absent (plain LCD-1.54 board) everything keeps working with
// the physical buttons only.
static uint8_t touch_available = 0;
static uint8_t touch_prev_down = 0;
static volatile uint8_t touch_down_state = 0;
// Armed while the screen is off. Input is then swallowed until the panel
// reports a real finger release, so a finger held across a wake generates
// neither a down nor an up event and a fresh press is required (no phantom
// TOUCH_UP from the forced touch_prev_down=1).
static uint8_t touch_wait_release = 0;
static int64_t touch_last_us = 0;
static int     menu_first_row = 0;

// Shared menu geometry. The list ends at y=208; the hint bar starts at 212.
#define MENU_Y0       28
#define MENU_ROWH     30
#define MENU_VISIBLE  6
#define MENU_LIST_END (MENU_Y0 + MENU_ROWH * MENU_VISIBLE)
#define UI_BTN_Y      156
#define UI_BTN_H      48
#define UI_BTN_W      72
#define UI_CONFIRM_Y  156
#define UI_CONFIRM_H  48
#define UI_CONFIRM_W  90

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

volatile uint8_t refresh_screen = 1;

int8_t minute = 60;
int8_t second = 0;
int8_t charging_prev = 0;
int16_t battery_number = 0;

uint8_t nvs_lock = 0;

static QueueHandle_t button_queue;
static QueueHandle_t uart0_queue;

static QueueHandle_t gpio_evt_queue = NULL;

typedef enum {
    UI_EVT_TOUCH,
    UI_EVT_TOUCH_UP,
    UI_EVT_PLUS_SHORT,
    UI_EVT_PLUS_LONG,
    UI_EVT_PWR_SHORT,
    UI_EVT_PWR_LONG,
    UI_EVT_PWR_OFF,
    UI_EVT_CONNECTING,
    UI_EVT_CONNECTED,
    UI_EVT_DISCONNECTED,
    UI_EVT_REFRESH
} ui_event_type_t;

typedef struct {
    ui_event_type_t type;
    int x;
    int y;
} ui_event_t;

static QueueHandle_t ui_event_queue = NULL;

static portMUX_TYPE ui_refresh_mux = portMUX_INITIALIZER_UNLOCKED;

static void ui_set_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    refresh_screen = 1;
    portEXIT_CRITICAL(&ui_refresh_mux);
}

static uint8_t ui_take_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    uint8_t value = refresh_screen;
    refresh_screen = 0;
    portEXIT_CRITICAL(&ui_refresh_mux);
    return value;
}

static void ui_clear_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    refresh_screen = 0;
    portEXIT_CRITICAL(&ui_refresh_mux);
}

static void ui_post_event(ui_event_type_t type, int x, int y);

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
                // UI rendering is owned by main_task.
                ui_post_event(UI_EVT_REFRESH, 0, 0);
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
            pokemon_caught = pokemon_seen = pokestops = 0;
            pokemon_changed = 2000;
            ui_post_event(UI_EVT_CONNECTED, 0, 0);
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
                pokemon_caught = pokemon_seen = pokestops = 0;
                pokemon_changed = 2000;
                ui_post_event(UI_EVT_CONNECTED, 0, 0);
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
            ui_post_event(UI_EVT_CONNECTING, 0, 0);
            break;
        case ESP_GATTS_DISCONNECT_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_DISCONNECT_EVT, reason = %d", param->disconnect.reason);
            control_emit_event(CONTROL_EVENT_GAME_DISCONNECTED);
            // The main task applies the new state without waking the LCD or
            // drawing over an open menu.
            ui_post_event(UI_EVT_DISCONNECTED, 0, 0);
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


static void ui_post_event(ui_event_type_t type, int x, int y)
{
    ui_event_t event = { .type = type, .x = x, .y = y };
    if (ui_event_queue == NULL) return;
    // Ordinary input is never blocked. A power-off request gets a short grace
    // period because silently dropping it would leave the board on unexpectedly.
    TickType_t wait = (type == UI_EVT_PWR_OFF || type == UI_EVT_TOUCH_UP) ? pdMS_TO_TICKS(100) : 0;
    if (xQueueSend(ui_event_queue, &event, wait) != pdTRUE) {
        ESP_LOGW("UI", "input queue full, event=%d dropped", (int)type);
        ui_set_refresh();
    }
}

static void ui_note_activity(void)
{
    screensaver = screensaver_time;
    if (display_state != 3) current_time = waiting_time;
    if (menu_on) menu_idle = menu_timeout_time;
    ui_set_refresh();
}

static void ui_store_lock_state(uint8_t locked)
{
    screen_locked = locked ? 1 : 0;
    ui_lock_rtc_magic = UI_LOCK_RTC_MAGIC;
    ui_lock_rtc_value = screen_locked;
}

static void ui_restore_lock_state(void)
{
    if (ui_lock_rtc_magic == UI_LOCK_RTC_MAGIC) {
        screen_locked = ui_lock_rtc_value ? 1 : 0;
    } else {
        ui_store_lock_state(0);
    }
    ESP_LOGI("UI", "lock state at boot=%u", screen_locked);
}

static void ui_cancel_lock_hold(void)
{
    lock_touch_active = 0;
    lock_progress = 0;
    lock_progress_dirty = 1;
}

static void ui_auto_lock_before_sleep(const char *reason)
{
    if (!auto_lock_enabled || !touch_available || screen_locked) return;
    ui_store_lock_state(1);
    ui_cancel_lock_hold();
    ESP_LOGI("UI", "auto lock before sleep: %s", reason);
}

static void ui_lock_screen(void)
{
    if (!touch_available) {
        ESP_LOGW("UI", "screen lock requires the touch panel; request ignored");
        return;
    }
    ui_store_lock_state(1);
    ui_cancel_lock_hold();
    menu_on = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    screen_on = 1;
    if (backlight_level == 0) backlight_level = 3;
    set_backlight(1);
    lock_refresh = 1;
    ui_screen_dirty = 1;
    ui_note_activity();
    ESP_LOGI("UI", "screen locked; continuous touch for %u ms unlocks",
             (unsigned)(UI_LOCK_HOLD_US / 1000LL));
}

static void ui_unlock_screen(void)
{
    if (!screen_locked) return;
    ui_store_lock_state(0);
    ui_cancel_lock_hold();
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    lock_refresh = 1;
    ui_screen_dirty = 1;
    ui_note_activity();
    ESP_LOGI("UI", "screen unlocked");
}

static void ui_screen_off(void)
{
    ui_cancel_lock_hold(); // a fresh touch is required after every wake
    screen_on = 0;
    screensaver = 0;
    menu_on = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    set_backlight(0);
#if GPIO_OUTPUT_IO >= 0
    gpio_set_level(GPIO_OUTPUT_IO, 0);
#endif
    ui_screen_dirty = 1;
    ui_set_refresh();
}

static esp_err_t ui_enable_pwr_wake(void)
{
#if CONFIG_IDF_TARGET_ESP32S3 && GPIO_INPUT_IO_1 >= 0
    // PWR is an active-low RTC input on the Waveshare S3 board. Without a
    // wake source, Ready deep sleep would require a full power cycle to recover.
    // IDF requires the RTC-domain pulls to be configured by the application.
    esp_err_t err = rtc_gpio_pulldown_dis(GPIO_INPUT_IO_1);
    if (err == ESP_OK) err = rtc_gpio_pullup_en(GPIO_INPUT_IO_1);
    if (err == ESP_OK) err = esp_sleep_enable_ext0_wakeup(GPIO_INPUT_IO_1, 0);
    if (err == ESP_OK) {
        ESP_LOGI("CLOCK", "PWR wake enabled on GPIO%d (low)", GPIO_INPUT_IO_1);
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static void ui_screen_on(void)
{
    ui_cancel_lock_hold();
    lock_refresh = 1;
    screen_on = 1;
    // Manual power-off stores level 0 and therefore wakes at the visible
    // default. Screensaver/lock wake preserves the user's saved level instead
    // of silently overwriting it with 3 in RAM and NVS.
    if (backlight_level == 0) backlight_level = 3;
    screensaver = screensaver_time;
    current_time = waiting_time;
    set_backlight(1);
#if GPIO_OUTPUT_IO >= 0
    gpio_set_level(GPIO_OUTPUT_IO, 1);
#endif
    ui_screen_dirty = 1;
    menu_refresh = 1;
    ui_set_refresh();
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
    M_PROFILE, M_COLOR, M_LANGUAGE, M_SCREENSAVER, M_MENU_TIMEOUT, M_AUTOLOCK,
    M_LOCK, M_POWEROFF, M_RESTART, M_EXIT, M_COUNT
};
static const char *const menu_labels_en[M_COUNT] = {
    "Backlight", "Max conn", "LED", "Autospin", "Autocatch", "Log level", "Advertise",
    "PGP profile", "GUI color", "Language", "Screensaver", "Menu timeout", "Auto lock",
    "Lock screen", "Power off", "Restart", "Exit"
};
static const char *const menu_labels_fr[M_COUNT] = {
    "Luminosite", "Conn. max", "LED", "Spin auto", "Capture auto", "Niveau log", "Diffusion",
    "Profil PGP", "Couleur GUI", "Langue", "Veille", "Delai menu", "Verrou auto",
    "Verrouillage", "Eteindre", "Redemarrer", "Quitter"
};
static const char *menu_label(int row) {
    if (row < 0 || row >= M_COUNT) return "";
    return ui_language == UI_LANG_FR ? menu_labels_fr[row] : menu_labels_en[row];
}
static const uint8_t ss_opts[5] = {0, 10, 30, 60, 120}; // seconds

static int menu_seconds_index(uint8_t seconds) {
    for (int i = 0; i < 5; i++) if (ss_opts[i] == seconds) return i;
    return 2;
}

static void menu_seconds_str(int v, char *buf, size_t n) {
    if (v < 0 || v > 4) snprintf(buf, n, "?");
    else if (v == 0) snprintf(buf, n, "%s", ui_tr("off", "non"));
    else if (v == 4) snprintf(buf, n, "2min");
    else snprintf(buf, n, "%ds", ss_opts[v]);
}

static int menu_minval(int row) {
    if (row == M_MAXCONN) return 1;
    return 0;
}

static int menu_maxval(int row) {
    switch (row) {
        case M_BACKLIGHT: return 3;
        case M_MAXCONN:   return 6;
        case M_LED: case M_AUTOSPIN: case M_AUTOCATCH: case M_ADV:
        case M_LANGUAGE: case M_AUTOLOCK: return 1;
        case M_LOGLVL:    return 7;
        case M_PROFILE:   return 5;
        case M_COLOR:     return color_size - 1;
        case M_SCREENSAVER: case M_MENU_TIMEOUT: return 4;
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
        case M_LANGUAGE:  return ui_language;
        case M_SCREENSAVER: return menu_seconds_index(screensaver_time);
        case M_MENU_TIMEOUT: return menu_seconds_index(menu_timeout_time);
        case M_AUTOLOCK:  return auto_lock_enabled;
    }
    return 0;
}

static void menu_value_str(int row, int v, char *buf, size_t n) {
    switch (row) {
        case M_BACKLIGHT:
            if (v == 0) snprintf(buf, n, "%s", ui_tr("off", "eteint"));
            else snprintf(buf, n, "%d", v);
            break;
        case M_LED: case M_AUTOSPIN: case M_AUTOCATCH: case M_ADV: case M_AUTOLOCK:
            snprintf(buf, n, "%s", ui_tr(v ? "on" : "off", v ? "oui" : "non"));
            break;
        case M_LANGUAGE:
            snprintf(buf, n, "%s", v == UI_LANG_FR ? "Francais" : "English");
            break;
        case M_SCREENSAVER: case M_MENU_TIMEOUT:
            menu_seconds_str(v, buf, n);
            break;
        default: snprintf(buf, n, "%d", v); break;
    }
}

static void menu_apply(int row, int v) {
    control_settings_t cs;
    ESP_LOGI("UI", "apply row=%d value=%d", row, v);
    switch (row) {
        case M_BACKLIGHT:
            if (v <= 0) {
                backlight_level = 0;
                ui_screen_off();
            } else {
                backlight_level = v;
                menu_backlight_preview = (uint8_t)v;
                set_backlight(screen_on);
                ui_set_refresh();
            }
            ESP_LOGI("UI", "backlight saved level=%u", backlight_level);
            nvs_write();
            break;
        case M_MAXCONN:
            if (v < 1) v = 1;
            if (v > 6) v = 6;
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
            if (v < 0) v = 0;
            if (v >= color_size) v = color_size - 1;
            font_color = (int8_t)v;
            pokemon_changed = 2000;
            ui_set_refresh();
            nvs_write();
            break;
        case M_LANGUAGE:
            ui_language = v == UI_LANG_FR ? UI_LANG_FR : UI_LANG_EN;
            nvs_write();
            ui_set_refresh();
            ESP_LOGI("UI", "language=%s", ui_language == UI_LANG_FR ? "fr" : "en");
            break;
        case M_SCREENSAVER:
            if (v < 0 || v > 4) v = 2;
            screensaver_time = ss_opts[v];
            screensaver = screensaver_time;
            nvs_write();
            break;
        case M_MENU_TIMEOUT:
            if (v < 0 || v > 4) v = 2;
            menu_timeout_time = ss_opts[v];
            menu_idle = menu_timeout_time;
            nvs_write();
            break;
        case M_AUTOLOCK:
            auto_lock_enabled = v ? 1 : 0;
            nvs_write();
            ESP_LOGI("UI", "auto lock=%u", auto_lock_enabled);
            break;
    }
}

static void menu_power_off(void) {
    ESP_LOGI("GPIO", "menu: power off");
    ui_store_lock_state(0); // intentional power off also clears a retained lock
    ui_screen_off();
    // Commit before cutting the battery rail; on battery the rail can collapse
    // immediately after the latch is released.
    nvs_write();
    fflush(stdout);
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
    gpio_hold_dis(POWER_LATCH_GPIO);
    gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
    vTaskDelay(1500 / portTICK_PERIOD_MS);
    // Fallback when still powered (USB; on battery the rail has already
    // collapsed by now). Never enter a wake-source-less sleep: arm the PWR
    // wake source first, and if it cannot be armed stay awake on a usable
    // screen instead of sleeping unrecoverably.
    esp_err_t wake_err = ui_enable_pwr_wake();
    if (wake_err != ESP_OK) {
        ESP_LOGE("GPIO", "power-off fallback: PWR wake unavailable (%s); staying awake",
                 esp_err_to_name(wake_err));
        ui_screen_on();
        return;
    }
    esp_deep_sleep_start();
}

static int menu_compute_first(void) {
    int first = menu_index - MENU_VISIBLE / 2;
    if (first < 0) first = 0;
    if (first > M_COUNT - MENU_VISIBLE) first = M_COUNT - MENU_VISIBLE;
    return first;
}

static void menu_open(void) {
    ui_note_activity();
    menu_on = 1;
    menu_idle = menu_timeout_time;
    menu_index = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    ui_set_refresh();
    ESP_LOGI("UI", "menu open");
}

// Shared menu teardown. note_activity is false for the inactivity-timeout
// path: a timeout is not user activity, so it must not reset the screensaver
// or the Ready countdown. Explicit closes (Back / Exit / button) pass true.
static void menu_close_common(uint8_t note_activity) {
    if (menu_edit && menu_index == M_BACKLIGHT) {
        // Timeout/close cancels a live preview just like explicit Back.
        set_backlight(screen_on);
        ESP_LOGI("UI", "backlight preview cancelled on menu close, restored=%u", backlight_level);
    }
    menu_on = 0;
    menu_idle = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    if (note_activity) ui_note_activity();
    ui_set_refresh();
}

static void menu_close(void) {
    menu_close_common(1);
    ESP_LOGI("UI", "menu close");
}

static void menu_close_timeout(void) {
    menu_close_common(0); // no ui_note_activity(): timeout is not activity
    ESP_LOGI("UI", "menu close (inactivity timeout)");
}

static void menu_preview_edit(void)
{
    // Backlight is previewed immediately, but the persisted backlight_level is
    // deliberately left untouched until OK. Level 0 keeps the last visible
    // preview so the user can still see the editor and cancel; OK applies off.
    if (menu_edit && menu_index == M_BACKLIGHT && menu_edit_value > 0) {
        menu_backlight_preview = (uint8_t)menu_edit_value;
        set_backlight_level(1, menu_backlight_preview);
    }
    if (menu_edit) {
        ESP_LOGI("UI", "edit row=%d value=%d preview=%u saved=%u",
                 menu_index, menu_edit_value, menu_backlight_preview, backlight_level);
    }
}

static void menu_next(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    if (menu_edit) {
        int minv = menu_minval(menu_index);
        int maxv = menu_maxval(menu_index);
        int v = menu_edit_value + 1;
        if (v > maxv) v = minv;
        menu_edit_value = v;
        menu_preview_edit();
    } else {
        menu_index = (menu_index + 1) % M_COUNT;
    }
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
}

static void menu_prev(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    if (menu_edit) {
        int minv = menu_minval(menu_index);
        int maxv = menu_maxval(menu_index);
        int v = menu_edit_value - 1;
        if (v < minv) v = maxv;
        menu_edit_value = v;
        menu_preview_edit();
    } else {
        menu_index = (menu_index - 1 + M_COUNT) % M_COUNT;
    }
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
}

static void menu_activate(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    ESP_LOGI("UI", "activate row=%d edit=%u value=%d", menu_index, menu_edit, menu_edit_value);
    if (menu_edit) {
        menu_apply(menu_index, menu_edit_value);
        menu_edit = 0;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_LOCK) {
        ui_lock_screen();
        return;
    }
    if (menu_index == M_POWEROFF) {
        menu_confirm = MENU_CONFIRM_POWEROFF;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_RESTART) {
        menu_confirm = MENU_CONFIRM_RESTART;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_EXIT) {
        menu_close();
        return;
    }
    menu_edit = 1;
    menu_edit_value = menu_value(menu_index);
    menu_backlight_preview = backlight_level > 0 ? backlight_level : 3;
    menu_refresh = 1;
    ESP_LOGI("UI", "edit start row=%d value=%d", menu_index, menu_edit_value);
}

static void menu_back(void) {
    ESP_LOGI("UI", "back menu=%u edit=%u confirm=%u", menu_on, menu_edit, menu_confirm);
    if (menu_confirm != MENU_CONFIRM_NONE) {
        menu_confirm = MENU_CONFIRM_NONE;
        menu_refresh = 1;
    } else if (menu_edit) {
        if (menu_index == M_BACKLIGHT) {
            // Cancel discards the live preview and restores the saved duty.
            set_backlight(screen_on);
            ESP_LOGI("UI", "backlight preview cancelled, restored=%u", backlight_level);
        }
        menu_edit = 0;
        menu_refresh = 1;
    } else {
        menu_close();
    }
}

static void menu_confirm_action(bool confirmed) {
    uint8_t action = menu_confirm;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    if (!confirmed) return;
    if (action == MENU_CONFIRM_POWEROFF) {
        menu_power_off();
    } else if (action == MENU_CONFIRM_RESTART) {
        nvs_write();
        fflush(stdout);
        esp_restart();
    }
}

// Text helpers keep every label inside its own region, including on 240x240.
static int ui_fit_text(const char *text, char *buf, size_t n, int max_width) {
    if (n == 0) return 0;
    snprintf(buf, n, "%s", text ? text : "");
    if (max_width < 0) max_width = 0;
    size_t len = strlen(buf);
    while (len > 0 && TFT_getStringWidth(buf) > max_width) {
        buf[--len] = '\0';
    }
    return TFT_getStringWidth(buf);
}

static void ui_text_limited(const char *text, int x, int y, int max_width) {
    char buf[64];
    ui_fit_text(text, buf, sizeof(buf), max_width);
    TFT_print(buf, x, y);
}

static void ui_text_center_at(const char *text, int center_x, int y, int max_width) {
    char buf[64];
    int width = ui_fit_text(text, buf, sizeof(buf), max_width);
    TFT_print(buf, center_x - width / 2, y);
}

static void ui_text_center(const char *text, int y, int max_width) {
    ui_text_center_at(text, _width / 2, y, max_width);
}

static void ui_draw_button(int x, int y, int w, int h, const char *label, bool primary) {
    color_t col = colors[font_color];
    if (primary) {
        TFT_fillRect(x, y, w, h, col);
        _fg = TFT_WHITE;
        _bg = col;
    } else {
        TFT_fillRect(x, y, w, h, TFT_WHITE);
        _fg = col;
        _bg = TFT_WHITE;
    }
    TFT_drawRect(x, y, w, h, col);
    TFT_setFont(h < 40 ? DETAIL_FONT : MAIN_FONT, NULL);
    ui_text_center_at(label, x + w / 2, y + (h - TFT_getfontheight()) / 2, w - 8);
}

static void draw_menu(void) {
    color_t col = colors[font_color];
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);

    menu_first_row = menu_compute_first();
    ui_text_limited(ui_tr("SETTINGS", "REGLAGES"), 8, 6, 112);
    char page[32];
    int last = menu_first_row + MENU_VISIBLE;
    if (last > M_COUNT) last = M_COUNT;
    snprintf(page, sizeof(page), "%d-%d/%d", menu_first_row + 1, last, M_COUNT);
    int page_w = TFT_getStringWidth(page);
    TFT_print(page, _width - 8 - page_w, 6);
    TFT_drawFastHLine(4, 24, _width - 8, col);

    for (int i = 0; i < MENU_VISIBLE && (menu_first_row + i) < M_COUNT; i++) {
        int row = menu_first_row + i;
        int y = MENU_Y0 + i * MENU_ROWH;
        int selected = (row == menu_index);
        if (selected) {
            TFT_fillRect(4, y, _width - 8, MENU_ROWH - 1, col);
            _fg = TFT_WHITE;
            _bg = col;
        } else {
            _fg = col;
            _bg = TFT_WHITE;
        }

        char raw_value[32];
        char value[32];
        if (row == M_LOCK && !touch_available) snprintf(raw_value, sizeof(raw_value), "n/a");
        else if (row >= M_LOCK) snprintf(raw_value, sizeof(raw_value), ">");
        else menu_value_str(row, menu_value(row), raw_value, sizeof(raw_value));
        int value_w = ui_fit_text(raw_value, value, sizeof(value), 80);
        int label_max = _width - 16 - value_w - 10;
        if (label_max < 24) label_max = 24;
        ui_text_limited(menu_label(row), 8, y + 9, label_max);
        TFT_print(value, _width - 8 - value_w, y + 9);
    }

    _fg = col;
    _bg = TFT_WHITE;
    // Touch-only scrolling and an explicit Back button; physical buttons remain
    // available in parallel for the same previous/next/back actions.
    ui_draw_button(4, _height - 28, 72, 28, "^", false);
    ui_draw_button(84, _height - 28, 72, 28, ui_tr("Back", "Retour"), true);
    ui_draw_button(164, _height - 28, 72, 28, "v", false);
}

static void draw_menu_edit(void) {
    color_t col = colors[font_color];
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_limited(ui_tr("EDIT", "EDITION"), 8, 6, 80);
    // Only this explicit rectangle is a touch Back target. The old whole top
    // and bottom strips caused accidental exits around the row/buttons.
    ui_draw_button(164, 2, 68, 26, ui_tr("Back", "Retour"), false);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 32, _width - 8, col);
    ui_text_center(menu_label(menu_index), 44, _width - 16);

    char value[32];
    menu_value_str(menu_index, menu_edit_value, value, sizeof(value));
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(value, 78, _width - 20);

    TFT_setFont(DETAIL_FONT, NULL);
    const char *hint = ui_tr("OK = save", "OK = sauver");
    if (menu_index == M_BACKLIGHT) {
        hint = menu_edit_value == 0 ? ui_tr("OK = screen off", "OK = ecran eteint")
                                     : ui_tr("Live preview", "Apercu direct");
    }
    ui_text_center(hint, 112, _width - 16);

    ui_draw_button(8, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "-", false);
    ui_draw_button(84, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "OK", true);
    ui_draw_button(160, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "+", false);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("PWR long = Back", "PWR long = Retour"), _height - 18, _width - 12);
}

static void draw_menu_confirm(void) {
    color_t col = colors[font_color];
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_limited(ui_tr("CONFIRM", "CONFIRMER"), 8, 6, 112);
    ui_draw_button(164, 2, 68, 26, ui_tr("Back", "Retour"), false);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 32, _width - 8, col);
    TFT_setFont(MAIN_FONT, NULL);
    const char *message = menu_confirm == MENU_CONFIRM_POWEROFF
                              ? ui_tr("Power off?", "Eteindre?")
                              : ui_tr("Restart?", "Redemarrer?");
    ui_text_center(message, 62, _width - 16);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("Choose an option", "Choisir une option"), 104, _width - 16);
    ui_draw_button(20, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H, ui_tr("NO", "NON"), false);
    ui_draw_button(130, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H, ui_tr("YES", "OUI"), true);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("PWR long = Back", "PWR long = Retour"), _height - 18, _width - 12);
}

static void draw_lock_progress(void)
{
    color_t col = colors[font_color];
    int fill = (176 * lock_progress) / 100;
    TFT_fillRect(32, 152, 176, 20, TFT_WHITE);
    if (fill > 0) {
        _fg = col;
        TFT_fillRect(32, 152, fill, 20, col);
    }
    _fg = col;
    _bg = TFT_WHITE;
    TFT_drawRect(30, 150, 180, 24, col);

    // Only the bar and percentage are redrawn while the finger is held.
    TFT_fillRect(0, 180, _width, 24, TFT_WHITE);
    TFT_setFont(DETAIL_FONT, NULL);
    char buf[32];
    if (lock_touch_active) snprintf(buf, sizeof(buf), "%u%%", lock_progress);
    else snprintf(buf, sizeof(buf), "%s", ui_tr("Waiting for touch", "En attente contact"));
    ui_text_center(buf, 184, _width - 16);
}

static void draw_lock_screen(void)
{
    color_t col = colors[font_color];
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center("SULPOG", 10, _width - 16);
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("SCREEN LOCKED", "ECRAN BLOQUE"), 48, _width - 12);
    TFT_setFont(DETAIL_FONT, NULL);
    char hold[40];
    snprintf(hold, sizeof(hold), "%s %u s", ui_tr("Touch + hold", "Maintenir"),
             (unsigned)(UI_LOCK_HOLD_US / 1000000LL));
    ui_text_center(hold, 94, _width - 16);
    ui_text_center(ui_tr("anywhere to unlock", "n'importe ou"), 114, _width - 16);
    draw_lock_progress();
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("Release early to cancel", "Relacher tot annule"), 216, _width - 12);
}

static void render_menu(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) draw_menu_confirm();
    else if (menu_edit) draw_menu_edit();
    else draw_menu();
}

// =============================================================================
// TOUCH PANEL (CST816, Waveshare ESP32-S3-Touch-LCD-1.54)
//  Home: tap opens Settings. List: one tap on a row opens its editor/action.
//  Only the drawn Back rectangles navigate back; large invisible strips are
//  intentionally not used because they caused accidental returns to Home.
// =============================================================================
static bool ui_touch_hit(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void touch_handle(int x, int y)
{
    if (!screen_on || backlight_level == 0) return;

    if (menu_confirm != MENU_CONFIRM_NONE) {
        if (ui_touch_hit(x, y, 164, 2, 68, 26)) menu_back();
        else if (ui_touch_hit(x, y, 20, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H)) menu_confirm_action(false);
        else if (ui_touch_hit(x, y, 130, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H)) menu_confirm_action(true);
        return;
    }

    if (menu_edit) {
        if (ui_touch_hit(x, y, 164, 2, 68, 26)) {
            menu_back();
        } else if (ui_touch_hit(x, y, 8, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch minus row=%d", menu_index);
            menu_prev();
        } else if (ui_touch_hit(x, y, 84, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch OK row=%d", menu_index);
            menu_activate();
        } else if (ui_touch_hit(x, y, 160, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch plus row=%d", menu_index);
            menu_next();
        }
        return;
    }

    if (!menu_on) {
        menu_open();
        return;
    }

    // Title and unused space are deliberately inert.
    if (y < MENU_Y0) return;
    if (y >= MENU_LIST_END) {
        int by = _height - 28;
        if (ui_touch_hit(x, y, 4, by, 72, 28)) menu_prev();
        else if (ui_touch_hit(x, y, 84, by, 72, 28)) menu_back();
        else if (ui_touch_hit(x, y, 164, by, 72, 28)) menu_next();
        return;
    }

    int idx = (y - MENU_Y0) / MENU_ROWH;
    if (idx < 0 || idx >= MENU_VISIBLE) return;
    menu_first_row = menu_compute_first();
    int row = menu_first_row + idx;
    if (row < 0 || row >= M_COUNT) return;

    // Direct activation avoids the old select-then-tap-again sequence, which
    // made the second tap land on Back when coordinates were near an edge.
    menu_index = (int8_t)row;
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
    ESP_LOGI("UI", "touch row=%d", row);
    menu_activate();
}

static void touch_task(void *arg)
{
    int x = 0, y = 0;
    uint8_t read_errors = 0;
    ESP_LOGI("TOUCH", "[touch task start] available=%d", touch_available);
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(40));
        if (!touch_available) continue;

        // Do not poll the I2C controller while the screen is off. Arm the
        // block-until-release flag so a finger held across the wake is
        // swallowed (neither down nor up) and a fresh press is required.
        if (!screen_on || backlight_level == 0) {
            touch_prev_down = 1;
            touch_down_state = 0;
            touch_wait_release = 1;
            read_errors = 0;
            continue;
        }
        int sample = touch_poll(&x, &y);
        if (sample < 0) {
            // A shared-bus glitch is not a finger release. Tolerate two bad
            // reads; a real 0 sample still releases immediately.
            if (touch_prev_down) {
                read_errors++;
                ESP_LOGW("TOUCH", "read error while pressed (%u/3)", read_errors);
                if (read_errors < 3) continue;
            }
            sample = 0;
            read_errors = 0;
        } else {
            read_errors = 0;
        }
        int down = sample;

        if (touch_wait_release) {
            // Swallow all input until the panel reports a real release (no
            // finger). This removes the phantom TOUCH_UP that the forced
            // touch_prev_down=1 produced on the first poll after every wake.
            touch_down_state = 0;
            if (!down) {
                touch_wait_release = 0;
                touch_prev_down = 0;
            }
            continue;
        }

        touch_down_state = (uint8_t)down;
        if (down && !touch_prev_down) {
            int64_t now = esp_timer_get_time();
            if (screen_locked || now - touch_last_us > 250000) {
                touch_last_us = now;
                ESP_LOGI("TOUCH", "touch down at %d,%d (menu=%d edit=%d confirm=%d locked=%d)",
                         x, y, menu_on, menu_edit, menu_confirm, screen_locked);
                ui_post_event(UI_EVT_TOUCH, x, y);
            }
        } else if (!down && touch_prev_down) {
            ESP_LOGI("TOUCH", "touch up at %d,%d", x, y);
            ui_post_event(UI_EVT_TOUCH_UP, x, y);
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

static void ui_handle_plus(bool long_press)
{
    if (screen_locked) return;
    if (!screen_on || backlight_level == 0) return;

    if (menu_confirm != MENU_CONFIRM_NONE) {
        if (long_press) menu_confirm_action(true);
        return;
    }
    if (menu_on) {
        if (long_press) menu_activate();
        else menu_next();
        return;
    }

    if (long_press) {
        font_color = (font_color + 1) % color_size;
        pokemon_changed = 2000;
        ui_set_refresh();
        nvs_write();
    } else {
        menu_open();
    }
}

static void ui_handle_pwr_short(void)
{
    if (screen_locked) {
        // PWR may wake the panel, but it never bypasses the touch hold.
        if (!screen_on || backlight_level == 0) {
            ui_screen_on();
            nvs_write();
        }
        return;
    }
    if (menu_confirm != MENU_CONFIRM_NONE) {
        menu_back();
        return;
    }
    if (menu_on) {
        menu_prev();
        return;
    }
    if (!screen_on || backlight_level == 0) {
        ui_screen_on();
        nvs_write();
        return;
    }

    if (backlight_level > 1) {
        backlight_level--;
        set_backlight(1);
        settings_overlay_request = 1;
        ui_set_refresh();
    } else {
        // Level zero is a real off state: no invisible touch targets.
        backlight_level = 0;
        ui_screen_off();
    }
    nvs_write();
}

static void ui_handle_pwr_long(void)
{
    if (screen_locked) {
        if (!screen_on || backlight_level == 0) {
            ui_screen_on();
            nvs_write();
        }
        return;
    }
    if (menu_on || menu_confirm != MENU_CONFIRM_NONE) {
        menu_back();
        return;
    }
    if (screen_on && backlight_level > 0) {
        backlight_level = 0;
        ui_screen_off();
    } else {
        ui_screen_on();
    }
    nvs_write();
}

static void ui_handle_event(const ui_event_t *event)
{
    switch (event->type) {
        case UI_EVT_TOUCH:
            if (screen_on && backlight_level > 0) {
                ui_note_activity();
                if (screen_locked) {
                    lock_touch_active = 1;
                    lock_touch_started_us = esp_timer_get_time();
                    lock_progress = 0;
                    lock_progress_dirty = 1;
                    ESP_LOGI("UI", "unlock hold started");
                } else {
                    touch_handle(event->x, event->y);
                }
            }
            break;
        case UI_EVT_TOUCH_UP:
            if (screen_locked && lock_touch_active) {
                // Regional redraw only: ui_cancel_lock_hold() marks
                // lock_progress_dirty, so no full-screen refresh is needed.
                // Touch-down and the continuous-held path already count as
                // activity, so a release must not reset the idle timers.
                ESP_LOGI("UI", "unlock hold cancelled at %u%%", lock_progress);
                ui_cancel_lock_hold();
            }
            break;
        case UI_EVT_PLUS_SHORT:
        case UI_EVT_PLUS_LONG:
            if (!screen_locked && screen_on && backlight_level > 0) {
                ui_note_activity();
                ui_handle_plus(event->type == UI_EVT_PLUS_LONG);
            }
            break;
        case UI_EVT_PWR_SHORT:
            ui_note_activity();
            ui_handle_pwr_short();
            break;
        case UI_EVT_PWR_LONG:
            ui_note_activity();
            ui_handle_pwr_long();
            break;
        case UI_EVT_PWR_OFF:
            menu_power_off();
            break;
        case UI_EVT_CONNECTING:
            display_state = 2;
            current_time = waiting_time;
            screensaver = screensaver_time;
            ui_set_refresh();
            break;
        case UI_EVT_CONNECTED:
            display_state = 3;
            minute = 60;
            second = 0;
            current_time = waiting_time;
            screensaver = screensaver_time;
            ui_set_refresh();
            break;
        case UI_EVT_DISCONNECTED:
            // Preserve screen/menu state; only the underlying home state changes.
            display_state = 1;
            minute = 60;
            second = 0;
            current_time = waiting_time;
            screensaver = screensaver_time;
            settings_overlay_on = 0;
            settings_overlay_request = 0;
            settings_overlay_hide_request = 0;
            overlay_refresh = 1;
            ui_set_refresh();
            break;
        case UI_EVT_REFRESH:
            ui_set_refresh();
            break;
    }
}

static void ui_update_lock_hold(int64_t now)
{
    if (!screen_locked || !lock_touch_active) return;
    // The polled level is a fallback in case a release event was dropped.
    if (!touch_down_state) {
        ESP_LOGI("UI", "unlock hold cancelled at %u%% (touch released)", lock_progress);
        ui_cancel_lock_hold();
        return;
    }
    int64_t held = now - lock_touch_started_us;
    if (held >= UI_LOCK_HOLD_US) {
        ui_unlock_screen();
        return;
    }
    uint8_t progress = (uint8_t)((held * 100) / UI_LOCK_HOLD_US);
    if (progress > 99) progress = 99;
    if (progress != lock_progress) {
        lock_progress = progress;
        lock_progress_dirty = 1;
    }
}

static void ui_second_tick(uint32_t task_time)
{
    if (task_time % 5 == 0) {
        uint32_t mv = calculate_battery();
        ui_battery_dirty = 1;
        // Battery protection remains in the render thread. A critical warning
        // replaces the current layer instead of drawing over the menu/overlay.
        if (!charging && mv > 2500 && mv < BATTERY_CUTOFF_MV) {
            if (++low_batt_count >= 2) {
                ESP_LOGW("BATTERY", "vbat=%lu mV critically low: cutting power to protect the cell", (unsigned long)mv);
                ui_store_lock_state(0);
                menu_close();
                settings_overlay_on = 0;
                draw_battery_critical();
                ui_clear_refresh();
                ui_dynamic_dirty = 0;
                ui_battery_dirty = 0;
                nvs_write();
                fflush(stdout);
                vTaskDelay(2000 / portTICK_PERIOD_MS);
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
                gpio_hold_dis(POWER_LATCH_GPIO);
                gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
                set_backlight(0);
                esp_deep_sleep_start();
                return;
            }
        } else {
            low_batt_count = 0;
        }
    }
    if (charging_prev != charging) {
        charging_prev = charging;
        current_time = waiting_time;
        screensaver = screensaver_time;
        ui_set_refresh(); // USB plug/unplug changes the home layout.
    }

    if (menu_on && menu_timeout_time > 0 && screen_on && !screen_locked) {
        // A finger held on the panel is continuous activity: reset the idle
        // counter before decrementing so a long press cannot expire mid-gesture.
        if (touch_down_state) menu_idle = menu_timeout_time;
        if (menu_idle > 0) menu_idle--;
        if (menu_idle == 0) {
            ESP_LOGI("UI", "menu inactivity timeout, returning home");
            menu_close_timeout();
        }
    }

    if (display_state == 3) {
        // Session time keeps its original meaning; it is only rendered on the
        // connected home screen, never in Ready or in the settings menu.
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
            return;
        }
        ui_dynamic_dirty |= UI_DIRTY_CLOCK;
        if (nvs_check_stats_change()) ui_dynamic_dirty |= UI_DIRTY_STATS;
        // Activity resets this timer on every input. Leaving a menu untouched
        // still turns the screen off, protecting the battery from indefinite drain.
        if (screensaver > 0 && charging == 0) {
            screensaver--;
            if (screensaver == 0) {
                ui_auto_lock_before_sleep("screensaver");
                ui_screen_off();
            }
        }
        if (task_time % 10 == 0) nvs_write();
    } else if (display_state == 1) {
        // Connecting (state 2) is deliberately sleep-proof during pairing.
        if (charging == 1 || OPTION_USE_SLEEP == 0) {
            current_time = waiting_time;
        } else {
            if (current_time > 0) {
                current_time--;
                ui_dynamic_dirty |= UI_DIRTY_COUNTDOWN;
            }
            if (current_time == 0) {
                // Arm the PWR wake source BEFORE touching the lock or the
                // screen: on failure we stay awake with no lock applied and
                // no off/on blink of the panel.
                esp_err_t wake_err = ui_enable_pwr_wake();
                if (wake_err != ESP_OK) {
                    // Fail safe: never enter a wake-source-less sleep that
                    // could leave the board unrecoverable without a power cycle.
                    ESP_LOGE("CLOCK", "PWR wake setup failed: %s; staying awake", esp_err_to_name(wake_err));
                    current_time = waiting_time; // back off rather than retry every second
                    return;
                }
                ESP_LOGI("CLOCK", "Ready inactivity timeout, entering deep sleep");
                ui_auto_lock_before_sleep("ready-depth-sleep");
                ui_screen_off();
                nvs_write();
                fflush(stdout);
                esp_bluedroid_disable();
                esp_bt_controller_disable();
                // Keep the ESP-IDF default ESP_PD_OPTION_AUTO for every power
                // domain. Manual OFF calls without matching ON calls decrement
                // the IDF reference counters and assert on ESP-IDF 5.3.
                esp_deep_sleep_start();
                return;
            }
        }
    }
}

static void render_frame(void)
{
    // Atomically take the full-redraw request. Periodic dirty flags are owned
    // by main_task and never require a full-screen white fill.
    uint8_t full_dirty = ui_take_refresh();
    uint8_t dynamic_dirty = ui_dynamic_dirty;
    uint8_t battery_dirty = ui_battery_dirty;
    ui_dynamic_dirty = 0;
    ui_battery_dirty = 0;

    static uint8_t last_mode = 255;
    uint8_t mode;
    if (!screen_on || backlight_level == 0) mode = 0;
    else if (screen_locked) mode = 4;
    else if (menu_on) mode = 1;
    else if (settings_overlay_on) mode = 2;
    else mode = 3;
    uint8_t mode_changed = (mode != last_mode);
    if (mode_changed) {
        ESP_LOGI("UI", "render mode=%u", mode);
        last_mode = mode;
    }

    if (mode == 0) {
        if (ui_screen_dirty || mode_changed) {
            display_clean();
            ui_screen_dirty = 0;
        }
        menu_refresh = 0;
        overlay_refresh = 0;
        return;
    }

    // Exactly one layer is eligible to draw during a frame. Mode transitions
    // always force a full frame, even if a flag was consumed by another event.
    if (mode == 4) {
        if (lock_refresh || full_dirty || mode_changed) {
            draw_lock_screen();
            lock_refresh = 0;
            lock_progress_dirty = 0;
        } else if (lock_progress_dirty) {
            draw_lock_progress();
            lock_progress_dirty = 0;
        }
    } else if (mode == 1) {
        if (menu_refresh || mode_changed) {
            render_menu();
            menu_refresh = 0;
        }
    } else if (mode == 2) {
        if (overlay_refresh || full_dirty || mode_changed) {
            draw_settings_overlay();
            overlay_refresh = 0;
        }
    } else if (full_dirty || mode_changed) {
        render_home();
    } else if (dynamic_dirty || battery_dirty) {
        render_home_dynamic(dynamic_dirty, battery_dirty);
    }
}

static void main_task(void *pvParameters) {
    uint32_t task_time = 0;
    int64_t last_tick_us = esp_timer_get_time();
    charging_prev = charging;
    current_time = waiting_time;
    ui_set_refresh();
    ui_screen_dirty = 1;

    while (1) {
        ui_event_t event;
        if (ui_event_queue != NULL) {
            while (xQueueReceive(ui_event_queue, &event, 0) == pdTRUE) {
                ui_handle_event(&event);
            }
        }

        int64_t now = esp_timer_get_time();
        ui_update_lock_hold(now);
        if (settings_overlay_hide_request) {
            settings_overlay_hide_request = 0;
            settings_overlay_on = 0;
            overlay_refresh = 1;
            ui_set_refresh();
        }
        if (settings_overlay_request) {
            settings_overlay_request = 0;
            // A companion-app overlay never covers the menu or lock screen.
            if (screen_on && backlight_level > 0 && !menu_on && !screen_locked) {
                settings_overlay_on = 1;
                settings_overlay_until = now + 5000000LL;
                screensaver = screensaver_time;
                current_time = waiting_time;
                overlay_refresh = 1;
                ui_set_refresh();
            }
        }
        if (settings_overlay_on && now >= settings_overlay_until) {
            settings_overlay_on = 0;
            overlay_refresh = 1;
            ui_set_refresh();
        }

        if (now - last_tick_us >= 1000000LL) {
            // Do not spiral after a long SPI/NVS operation; the next loop can
            // still process input within one 50 ms scheduling slot.
            last_tick_us = now;
            task_time++;
            ui_second_tick(task_time);
        }

        render_frame();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void gpio_task(void* arg) {
    uint32_t io_num;
    uint8_t pressed0 = 1;
    uint8_t pressed1 = 1;
    int64_t press0_time = 0;
    int64_t press1_time = 0;

    for (;;) {
        if (xQueueReceive(gpio_evt_queue, &io_num, portMAX_DELAY) != pdTRUE) continue;
        int64_t now = esp_timer_get_time();
        switch (io_num) {
            case GPIO_INPUT_IO_0:
                // Track both edges even while the screen is off, so a stale
                // press can never become a long-press action on the next use.
                if (gpio_get_level(io_num) == 0) {
                    if (pressed0 == 1) {
                        pressed0 = 0;
                        press0_time = now;
                    }
                } else if (pressed0 == 0) {
                    int64_t held = now - press0_time;
                    pressed0 = 1;
                    ui_post_event(held >= 1200000 ? UI_EVT_PLUS_LONG : UI_EVT_PLUS_SHORT, 0, 0);
                }
                break;
            case GPIO_INPUT_IO_1:
                if (gpio_get_level(io_num) == 0) {
                    if (pressed1 == 1) {
                        pressed1 = 0;
                        press1_time = now;
                    }
                } else if (pressed1 == 0) {
                    int64_t held = now - press1_time;
                    pressed1 = 1;
                    ui_event_type_t type = held >= 4000000 ? UI_EVT_PWR_OFF :
                                           (held >= 1200000 ? UI_EVT_PWR_LONG : UI_EVT_PWR_SHORT);
                    ui_post_event(type, 0, 0);
                }
                break;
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
        if (font_color < 0 || font_color >= color_size) font_color = 0;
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
        int8_t _screensaver = 30;
        err = nvs_get_i8(my_handle, "screensaver", &_screensaver);
        if (err == ESP_OK) screensaver_time = ss_opts[menu_seconds_index((uint8_t)_screensaver)];
        int8_t _menu_timeout = 30;
        err = nvs_get_i8(my_handle, "menu_to", &_menu_timeout);
        if (err == ESP_OK) menu_timeout_time = ss_opts[menu_seconds_index((uint8_t)_menu_timeout)];
        menu_idle = menu_timeout_time;
        int8_t _auto_lock = 0;
        err = nvs_get_i8(my_handle, "auto_lock", &_auto_lock);
        if (err == ESP_OK && _auto_lock >= 0 && _auto_lock <= 1) auto_lock_enabled = (uint8_t)_auto_lock;
        int8_t _language = UI_LANG_EN;
        err = nvs_get_i8(my_handle, "lang", &_language);
        if (err == ESP_OK && _language >= UI_LANG_EN && _language <= UI_LANG_FR) ui_language = (uint8_t)_language;
        screensaver = screensaver_time;
        ESP_LOGI("NVS", "lang=%u auto_lock=%u menu_timeout=%u screensaver=%u",
                 ui_language, auto_lock_enabled, menu_timeout_time, screensaver_time);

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
            err = nvs_set_i8(my_handle, "screensaver", (int8_t)screensaver_time);
            if (err != ESP_OK) ESP_LOGW("NVS", "screensaver write failed: %s", esp_err_to_name(err));
            err = nvs_set_i8(my_handle, "menu_to", (int8_t)menu_timeout_time);
            if (err != ESP_OK) ESP_LOGW("NVS", "menu timeout write failed: %s", esp_err_to_name(err));
            err = nvs_set_i8(my_handle, "auto_lock", (int8_t)auto_lock_enabled);
            if (err != ESP_OK) ESP_LOGW("NVS", "auto lock write failed: %s", esp_err_to_name(err));
            err = nvs_set_i8(my_handle, "lang", (int8_t)ui_language);
            if (err != ESP_OK) ESP_LOGW("NVS", "language write failed: %s", esp_err_to_name(err));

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

// Apply a specific duty without changing the persisted backlight_level. The
// editor uses this for live preview; OK alone updates the saved level.
static void set_backlight_level(uint8_t on, uint8_t level) {
    uint8_t lvl = level > 3 ? 3 : level;
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, on ? backlight_duty[lvl] : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
#elif PIN_NUM_BCKL > 0
    gpio_set_level(PIN_NUM_BCKL, (on && lvl > 0) ? PIN_BCKL_ON : PIN_BCKL_OFF);
#else
    (void)on;
    (void)lvl;
#endif
}

// Turn the LCD backlight on/off together with the screen state;
// when on, the current backlight_level (0..3) is applied.
static void set_backlight(uint8_t on) {
    set_backlight_level(on, backlight_level);
}

// ---------------------------------------------------------------------------
// On-screen settings overlay (shown for 5s after a button/app settings change)
// ---------------------------------------------------------------------------
void ui_show_settings_overlay(void) {
    // Called by the companion-app task; main_task owns the actual UI state.
    settings_overlay_request = 1;
}

void ui_hide_settings_overlay(void) {
    settings_overlay_hide_request = 1;
}

void draw_settings_overlay(void) {
    const control_settings_t *cs = control_get_settings();
    color_t col = colors[font_color];
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("SETTINGS", "REGLAGES"), 6, _width - 16);
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 34, _width - 8, col);
    TFT_drawRect(6, 40, _width - 12, 168, col);

    char buf[96];
    int y = 48;
    const char *bt = display_state == 3 ? ui_tr("Connected", "Connecte")
                   : (display_state == 2 ? ui_tr("Connecting", "Connexion")
                                         : ui_tr("Ready", "Pret"));
    snprintf(buf, sizeof(buf), "BT     %s", bt);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    uint32_t mv = calculate_battery();
    snprintf(buf, sizeof(buf), "%-7s%u%% %lumV%s%s", ui_tr("Batt", "Bat"), battery_char_value[0], (unsigned long)mv,
             charging ? ui_tr(" CHG", " CHARGE") : "", (!charging && mv > 2500 && mv < BATTERY_WARN_MV) ? ui_tr(" LOW", " BAS") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "Conn   %u max", cs->max_connections);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "LED    %s", cs->led_enabled ? ui_tr("on", "oui") : ui_tr("off", "non"));
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "Auto   %s%s", cs->autospin ? "spin" : "-", cs->catch_mode ? ui_tr("+catch", "+capture") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "Log    %u", cs->log_level);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "%-7s%u%s", ui_tr("Bkl", "Lum"), backlight_level, backlight_level == 0 ? ui_tr(" off", " eteint") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "%-7sP%d", ui_tr("Dev", "App"), device);
    ui_text_limited(buf, 14, y, _width - 28);

    _fg = col;
    _bg = TFT_WHITE;
    ui_text_center(ui_tr("Tap for full menu", "Toucher pour menu"), _height - 18, _width - 12);
}

void display_clean() {
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
}

void display_clean_status() {
    TFT_fillRect(0, _height - 30, _width, 30, TFT_WHITE);
}

void display_clean_stats() {
    TFT_fillRect(0, 30, _width, 44, TFT_WHITE);
}

void draw_screen() {
    color_t col = colors[font_color];
    _fg = col;
    _bg = TFT_WHITE;
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(0, 26, _width, col);
    TFT_drawFastHLine(0, _height - 30, _width, col);

    // Three equal columns, derived from the actual display width.
    const char *labels[3] = { ui_tr("CAUGHT", "PRIS"), ui_tr("FLED", "FUITES"), "STOPS" };
    int column_width = _width / 3;
    for (int i = 0; i < 3; i++) {
        int center_x = i * column_width + column_width / 2;
        ui_text_center_at(labels[i], center_x, 32, column_width - 6);
    }
}

static void draw_countdown(void) {
    if (display_state != 1 || !OPTION_USE_SLEEP) return;
    char buf[16];
    if (charging) snprintf(buf, sizeof(buf), "USB");
    else snprintf(buf, sizeof(buf), "%us", current_time);
    TFT_setFont(DETAIL_FONT, NULL);
    _fg = colors[font_color];
    _bg = TFT_WHITE;
    TFT_print(buf, 8, _height - 18);
}

void draw_status() {
    color_t col = colors[font_color];
    _fg = col;
    _bg = TFT_WHITE;
    display_state_old = display_state;
    display_state_ready = charging;

    const char *state = display_state == 3 ? ui_tr("Connected", "Connecte") :
                        (display_state == 2 ? ui_tr("Connecting", "Connexion") :
                         (display_state == 1 ? ui_tr("Ready", "Pret") : "Sulpog"));
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_limited(state, 8, 6, _width - 72);

    if (display_state == 0) {
        TFT_setFont(POKEMON48_FONT, NULL);
        ui_text_center("Sulpog", 92, _width - 12);
    } else if (display_state == 1) {
        TFT_setFont(MAIN_FONT, NULL);
        ui_text_center(ui_tr("Ready", "Pret"), 88, _width - 16);
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center(ui_tr("Tap for settings", "Toucher pour reglages"), 126, _width - 16);
    } else if (display_state == 2) {
        TFT_setFont(MAIN_FONT, NULL);
        ui_text_center(ui_tr("Connecting", "Connexion"), 92, _width - 16);
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center(ui_tr("Please wait", "Veuillez patienter"), 130, _width - 16);
    }

    // The only Ready countdown is in the bottom status bar.
    draw_countdown();
}

static void draw_stat_values(void) {
    _fg = colors[font_color];
    _bg = TFT_WHITE;
    int values[3] = {
        pokemon_caught,
        pokemon_seen - pokemon_caught,
        pokestops
    };
    int column_width = _width / 3;
    TFT_setFont(MAIN_FONT, NULL);
    for (int i = 0; i < 3; i++) {
        if (values[i] < 0) values[i] = 0;
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", values[i]);
        ui_text_center_at(buf, i * column_width + column_width / 2, 48, column_width - 8);
    }
}

static void draw_session_clock(void) {
    if (display_state != 3) return;
    _fg = colors[font_color];
    _bg = TFT_WHITE;
    TFT_setFont(DIGITAL32_FONT, NULL);
    char str[16];
    snprintf(str, sizeof(str), "%02d:%02d", minute, second);
    int width = TFT_getStringWidth(str);
    // Digital32 gives every digit/colon the same 27px advance. TFT_print
    // replaces each glyph cell (background + new pixels) in one transaction,
    // so no white rectangle or full-region erase is needed once per second.
    TFT_print(str, (_width - width) / 2, 104);
}

void draw_stats() {
    draw_stat_values();
    // Do not show a stale 60:00 session clock on Ready/Connecting screens.
    if (display_state == 3) {
        _fg = colors[font_color];
        _bg = TFT_WHITE;
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center("SESSION", 80, _width - 16);
        draw_session_clock();
    }
}

void draw_device() {
    char str[10];
    snprintf(str, sizeof(str), "P%d", device);
    TFT_setFont(DETAIL_FONT, NULL);
    _fg = colors[font_color];
    _bg = TFT_WHITE;
    int width = TFT_getStringWidth(str);
    TFT_print(str, _width - 8 - width, 6);
}

static void render_home(void) {
    // A full frame is intentional: transitions cannot leave menu/overlay
    // pixels or old LOW/battery/countdown fragments behind.
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _fg = colors[font_color];
    _bg = TFT_WHITE;
    draw_screen();
    draw_status();
    draw_stats();
    draw_device();
    draw_battery();
    _fg = colors[font_color];
    _bg = TFT_WHITE;
}

static void render_home_dynamic(uint8_t dirty, uint8_t battery_dirty) {
    color_t col = colors[font_color];
    _fg = col;
    _bg = TFT_WHITE;

    if (dirty & UI_DIRTY_STATS) {
        // Only the numeric values change; labels and separators stay untouched.
        TFT_fillRect(0, 46, _width, 28, TFT_WHITE);
        draw_stat_values();
    }
    if (dirty & UI_DIRTY_CLOCK) {
        // Glyph cells are replaced directly: no central white flash at 1 Hz.
        draw_session_clock();
    }
    if ((dirty & UI_DIRTY_COUNTDOWN) && display_state == 1) {
        TFT_fillRect(0, _height - 30, 80, 30, TFT_WHITE);
        TFT_drawFastHLine(0, _height - 30, 80, col);
        draw_countdown();
    }
    if (battery_dirty) draw_battery();
    _fg = col;
    _bg = TFT_WHITE;
}

static adc_oneshot_unit_handle_t adc1_handle = NULL;

uint32_t calculate_battery() {
    // Battery voltage in millivolts, measured on BATTERY_ADC_CHANNEL through
    // the board's resistor divider (BATTERY_DIVIDER_COEF, x3 on the Waveshare).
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
    color_t col = colors[font_color];
    TFT_fillRect(_width - 76, _height - 30, 76, 30, TFT_WHITE);
    TFT_drawFastHLine(_width - 76, _height - 30, 76, col);
    uint32_t mv = calculate_battery();
    int x = _width - 30;
    int y = _height - 13;
    int width = 24;
    int height = 12;
    int label_x = _width - 68;

    TFT_setFont(DETAIL_FONT, NULL);
    _bg = TFT_WHITE;
    if (charging) {
        _fg = col;
        TFT_print("CHG", label_x, _height - 28);
    } else if (mv > 2500 && mv < BATTERY_WARN_MV) {
        char low[8];
        _fg = colors[2];
        snprintf(low, sizeof(low), "%s", ui_tr("LOW", "BAS"));
        TFT_print(low, label_x, _height - 28);
    }
    char percent[8];
    snprintf(percent, sizeof(percent), "%u%%", battery_char_value[0]);
    _fg = col;
    TFT_print(percent, label_x, _height - 16);

    uint32_t clamped = (mv > 3000) ? mv : 3000;
    clamped = (clamped < 4200) ? clamped : 4200;
    int part = (int)(((float)(clamped - 3000) / (float)(4200 - 3000)) * (width - 4));
    int top = y - height / 2;

    TFT_drawRect(x, top, width, height, col);
    TFT_fillRect(x + width, y - height / 4, width / 8, height / 2, col);
    TFT_fillRect(x + 2, top + 2, part, height - 4, col);
    TFT_fillRect(x + 2 + part, top + 2, (width - 4) - part, height - 4, TFT_WHITE);

    if (charging) {
        color_t bolt = (part > (width - 4) / 2) ? TFT_WHITE : col;
        int cx = x + 2 + (width - 4) / 2;
        int mid = y;
        int bot = y + height / 2 - 2;
        TFT_fillTriangle(cx - 4, top + 3, cx + 2, top + 3, cx - 1, mid + 1, bolt);
        TFT_fillTriangle(cx - 1, mid - 1, cx + 4, mid - 1, cx + 1, bot, bolt);
    }
    _fg = col;
    _bg = TFT_WHITE;
}

void draw_battery_critical(void) {
    TFT_fillRect(0, 0, _width, _height, TFT_WHITE);
    _bg = TFT_WHITE;
    _fg = colors[2];
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("BATT LOW", "BATT BASSE"), 88, _width - 16);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("Powering off", "Arret en cours"), 128, _width - 16);
}

// =============================================================================
//                                MAIN
// =============================================================================

void app_main() {
    ui_restore_lock_state();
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
    if (!touch_available && screen_locked) {
        // Fail safe: never leave a buttons-only board trapped on a touch lock.
        ESP_LOGW("UI", "touch unavailable after wake; clearing retained lock");
        ui_store_lock_state(0);
    }
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    backlight_init(); // LEDC PWM on the backlight pin, applies backlight_level from NVS
#endif
    ESP_LOGI("DISPLAY", "Trying to draw something..");
    if (screen_locked) draw_lock_screen();
    else {
        display_clean();
        draw_status();
    }
    ESP_LOGI("DISPLAY", "Done");

    // Input tasks post events here; main_task is the only UI state owner.
    ui_event_queue = xQueueCreate(32, sizeof(ui_event_t));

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
	if (!screen_locked) draw_device();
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
    
    display_state = 1;
    ui_set_refresh();
    ui_screen_dirty = 1;
    if (xHandleMainTask == NULL) {
        xTaskCreate(main_task, "main_task", 10240, NULL, 12, &xHandleMainTask);
    }
}