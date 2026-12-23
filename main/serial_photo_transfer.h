#pragma once
#include "esp_err.h"

/* Starts the serial photo receiver on the board's USB-UART console port (COM3 on Windows).
 * Start only after the TF card has been mounted. */
esp_err_t serial_photo_transfer_start(void);
