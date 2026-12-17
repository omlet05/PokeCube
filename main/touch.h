#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the CST816 capacitive touch controller (Waveshare
 * ESP32-S3-Touch-LCD-1.54: TP_SCL=GPIO41, TP_SDA=GPIO42, I2C addr 0x15).
 *
 * Returns true if the touch controller answered on the I2C bus. When it
 * returns false (plain ESP32-S3-LCD-1.54 without touch panel), the caller
 * must simply keep using the physical buttons - everything else keeps working.
 */
bool touch_init(void);

/**
 * Poll the touch controller.
 * Returns true when a finger is currently down, and stores the panel
 * coordinates (0..239) in *x / *y. Returns false when no finger is down
 * or the controller is not present.
 */
bool touch_poll(int *x, int *y);

#ifdef __cplusplus
}
#endif
