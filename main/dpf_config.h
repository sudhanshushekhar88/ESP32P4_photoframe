#pragma once

#include "sdkconfig.h"
#include "driver/gpio.h"

/* Expansion-header signals. Verify the silkscreen and board revision before wiring. */
#define DPF_FAN_GATE_GPIO       GPIO_NUM_48  /* 40-pin header physical pin 1 */
#define DPF_IR_RX_GPIO          GPIO_NUM_47  /* 40-pin header physical pin 3 */
#define DPF_TMP102_SDA_GPIO     GPIO_NUM_46  /* 40-pin header physical pin 5 */
#define DPF_TMP102_SCL_GPIO     GPIO_NUM_52  /* 40-pin header physical pin 4 */

#define DPF_TMP102_I2C_ADDR     0x48
#define DPF_FAN_ON_TEMP_C       45.0f
#define DPF_FAN_OFF_TEMP_C      40.0f
#define DPF_FAN_SENSOR_FAIL_ON  1

#define DPF_MAX_PHOTOS          512
#define DPF_MAX_PATH            256
#define DPF_PHOTO_SLIDE_MS      (CONFIG_DPF_SLIDE_INTERVAL_SEC * 1000U)
#define DPF_WEATHER_REFRESH_MS  (30U * 60U * 1000U)
#define DPF_CITY_REFRESH_MS     (12U * 60U * 60U * 1000U)
#define DPF_IR_RX_RESOLUTION_HZ 1000000
#define DPF_IR_SYMBOL_COUNT     64

#define DPF_IR_PLAY_PAUSE       CONFIG_DPF_IR_PLAY_PAUSE
#define DPF_IR_NEXT             CONFIG_DPF_IR_NEXT
#define DPF_IR_PREVIOUS         CONFIG_DPF_IR_PREVIOUS
#define DPF_IR_VOLUME_UP        CONFIG_DPF_IR_VOLUME_UP
#define DPF_IR_VOLUME_DOWN      CONFIG_DPF_IR_VOLUME_DOWN
#define DPF_IR_MUTE             CONFIG_DPF_IR_MUTE
#define DPF_IR_DISPLAY          CONFIG_DPF_IR_DISPLAY
#define DPF_IR_THEME_NEXT       CONFIG_DPF_IR_THEME_NEXT
