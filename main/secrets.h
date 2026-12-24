#ifndef DEVICE_KEY_H
#define DEVICE_KEY_H

#include <stdint.h>
#include <stdio.h>
#include "pgp_plus_plus.h"

extern uint8_t MAC[6];
extern uint8_t DEVICE_KEY[16];
extern uint8_t BLOB[256];

void set_device(uint8_t device);

/* Detects whether the currently loaded slot is Classic PGP or GO Plus +. */
pgp_device_model_t secrets_detect_active_model(void);

#endif
