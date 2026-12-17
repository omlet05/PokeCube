#include "touch.h"

#include <string.h>
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"

/* Waveshare ESP32-S3-Touch-LCD-1.54 touch bus (shared with CODEC/IMU) */
#define TOUCH_I2C_SCL_IO   41
#define TOUCH_I2C_SDA_IO   42
#define TOUCH_I2C_ADDR     0x15   /* CST816 7-bit address */
#define TOUCH_I2C_FREQ_HZ  400000

/* CST816 register map (read 6 bytes starting at 0x01):
 *   0x01 gesture, 0x02 finger count, 0x03 X high, 0x04 X low,
 *   0x05 Y high, 0x06 Y low                                        */
#define CST816_REG_DATA    0x01
#define CST816_DATA_LEN    6

static const char *TAG = "TOUCH";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_ok;

bool touch_init(void)
{
    s_ok = false;
    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = TOUCH_I2C_SCL_IO,
        .sda_io_num = TOUCH_I2C_SDA_IO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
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
    /* Probe: read the data registers - a CST816 always ACKs at 0x15.
     * On the plain ESP32-S3-LCD-1.54 (no touch panel) this fails and we
     * simply run without touch (buttons only). */
    uint8_t reg = CST816_REG_DATA;
    uint8_t buf[CST816_DATA_LEN];
    err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), 100);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "no touch controller on I2C (buttons only): %s", esp_err_to_name(err));
        return false;
    }
    s_ok = true;
    ESP_LOGI(TAG, "CST816 touch controller found on I2C (SCL=%d SDA=%d)",
             TOUCH_I2C_SCL_IO, TOUCH_I2C_SDA_IO);
    return true;
}

bool touch_poll(int *x, int *y)
{
    if (!s_ok) return false;
    uint8_t reg = CST816_REG_DATA;
    uint8_t buf[CST816_DATA_LEN];
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), 20);
    if (err != ESP_OK) return false;

    uint8_t fingers = buf[1];
    if (fingers == 0 || fingers > 5) return false;

    int px = ((buf[2] & 0x0F) << 8) | buf[3];
    int py = ((buf[4] & 0x0F) << 8) | buf[5];
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > 239) px = 239;
    if (py > 239) py = 239;
    *x = px;
    *y = py;
    return true;
}
