#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the CST816S capacitive touch controller (Waveshare
 * ESP32-S3-Touch-LCD-1.54: TP_SCL=GPIO41, TP_SDA=GPIO42, TP_RST=GPIO47,
 * TP_INT=GPIO48, I2C addr 0x15). The reset pulse and chip-ID read follow the
 * official Waveshare/Espressif initialization sequence.
 *
 * Returns true if the touch controller answered on the I2C bus. When it
 * returns false (plain ESP32-S3-LCD-1.54 without touch panel), the caller
 * must simply keep using the physical buttons - everything else keeps working.
 */
bool touch_init(void);

/**
 * Poll the touch controller.
 * Returns 1 when a finger is currently down and stores display coordinates
 * (0..239) in *x / *y, 0 when no finger is down, and -1 on an I2C/read error.
 * The caller can therefore tolerate a transient bus error without mistaking
 * it for a real release during a long-press gesture. The CST816S native axes
 * are rotated and mirrored to match the ST7789 landscape framebuffer.
 */
int touch_poll(int *x, int *y);

#ifdef __cplusplus
}
#endif
