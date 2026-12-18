#include "touch.h"

#include <string.h>
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Waveshare ESP32-S3-Touch-LCD-1.54 touch bus (shared with CODEC/IMU) */
#define TOUCH_I2C_SCL_IO   41
#define TOUCH_I2C_SDA_IO   42
#define TOUCH_RST_IO       47
#define TOUCH_INT_IO       48
#define TOUCH_I2C_ADDR     0x15   /* CST816S 7-bit address */
#define TOUCH_I2C_FREQ_HZ  400000

/* CST816S register map (official Espressif driver):
 *   0xA7: chip ID
 *   0x02: finger count, 0x03 X high, 0x04 X low,
 *   0x05 Y high, 0x06 Y low                                      */
#define CST816_REG_CHIP_ID  0xA7
#define CST816_REG_DATA     0x02
#define CST816_DATA_LEN     5

static const char *TAG = "TOUCH";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_ok;

bool touch_init(void)
{
    s_ok = false;

    /* The CST816S is held in reset until GPIO47 is pulsed. This sequence
     * matches Espressif's esp_lcd_touch_cst816s driver and Waveshare's demo. */
    const gpio_config_t rst_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << TOUCH_RST_IO,
    };
    esp_err_t err = gpio_config(&rst_gpio_config);
    if (err == ESP_OK) err = gpio_set_level(TOUCH_RST_IO, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch reset GPIO config failed: %s", esp_err_to_name(err));
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
    err = gpio_set_level(TOUCH_RST_IO, 1);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch reset release failed: %s", esp_err_to_name(err));
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(200));

    /* INT is not required for polling, but configure it as an input just like
     * the official board support package. */
    const gpio_config_t int_gpio_config = {
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_DISABLE,
        .pin_bit_mask = 1ULL << TOUCH_INT_IO,
    };
    err = gpio_config(&int_gpio_config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch INT GPIO config failed: %s", esp_err_to_name(err));
        return false;
    }

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = TOUCH_I2C_SCL_IO,
        .sda_io_num = TOUCH_I2C_SDA_IO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
        return false;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TOUCH_I2C_ADDR,
        .scl_speed_hz = TOUCH_I2C_FREQ_HZ,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2c add device failed: %s", esp_err_to_name(err));
        return false;
    }

    /* Read the chip ID first, then verify that the touch data registers are
     * readable. On the plain LCD-1.54 (no touch panel) this fails and we simply
     * run without touch (buttons only). */
    uint8_t id_reg = CST816_REG_CHIP_ID;
    uint8_t chip_id = 0;
    err = i2c_master_transmit_receive(s_dev, &id_reg, 1, &chip_id, 1, 100);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "no touch controller on I2C (buttons only): %s", esp_err_to_name(err));
        return false;
    }

    uint8_t reg = CST816_REG_DATA;
    uint8_t buf[CST816_DATA_LEN];
    err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), 100);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "touch data registers unreadable (buttons only): %s", esp_err_to_name(err));
        return false;
    }

    s_ok = true;
    ESP_LOGI(TAG, "CST816S touch controller found: chip_id=0x%02x SCL=%d SDA=%d RST=%d INT=%d",
             chip_id, TOUCH_I2C_SCL_IO, TOUCH_I2C_SDA_IO, TOUCH_RST_IO, TOUCH_INT_IO);
    return true;
}

int touch_poll(int *x, int *y)
{
    if (!s_ok) return -1;
    uint8_t reg = CST816_REG_DATA;
    uint8_t buf[CST816_DATA_LEN];
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), 20);
    if (err != ESP_OK) return -1;

    uint8_t fingers = buf[0];
    if (fingers == 0) return 0;

    int raw_x = ((buf[1] & 0x0F) << 8) | buf[2];
    int raw_y = ((buf[3] & 0x0F) << 8) | buf[4];
    if (raw_x < 0) raw_x = 0;
    if (raw_y < 0) raw_y = 0;
    if (raw_x > 239) raw_x = 239;
    if (raw_y > 239) raw_y = 239;

    // Calibrated on the Waveshare panel with the ST7789 in MADCTL_MV
    // landscape mode: raw_x follows display Y and raw_y is display X mirrored.
    // Convert the controller's native axes into the coordinates drawn on LCD.
    int px = 239 - raw_y;
    int py = raw_x;
    *x = px;
    *y = py;
    return 1;
}
