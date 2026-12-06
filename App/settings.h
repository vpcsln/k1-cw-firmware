#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BATTERY_TYPE_1600_MAH = 0,
    BATTERY_TYPE_2200_MAH,
    BATTERY_TYPE_3500_MAH,
    BATTERY_TYPE_1400_MAH,
    BATTERY_TYPE_2500_MAH,
    BATTERY_TYPE_COUNT
} BATTERY_Type_t;

typedef enum {
    ROGER_MODE_OFF = 0,
    ROGER_MODE_ROGER,
    ROGER_MODE_MDC
} ROGER_Mode_t;

/* Minimal hardware-driver mirror synchronized from gCwCfg. */
typedef struct {
    uint8_t  VOLUME_GAIN;
    uint8_t  DAC_GAIN;
    uint8_t  BACKLIGHT_TIME;
    uint8_t  BACKLIGHT_MIN;
    uint8_t  BACKLIGHT_MAX;
    uint8_t  BATTERY_TYPE;
    uint8_t  ROGER;
    int16_t  BK4819_XTAL_FREQ_LOW;
} DriverEepromShim_t;

extern DriverEepromShim_t gEeprom;

#endif
