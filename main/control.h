#pragma once
#include <stdint.h>
void control_start(void);
void control_storage_changed(void);
void control_handle_ir(uint8_t command);
void control_power_off(void);
