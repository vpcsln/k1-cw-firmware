#ifndef BATTERY_H
#define BATTERY_H

#include <stdbool.h>
#include <stdint.h>
#include "settings.h"

extern uint16_t gBatteryCalibration[6];
extern uint16_t gBatteryCurrentVoltage;
extern uint16_t gBatteryCurrent;
extern uint16_t gBatteryVoltages[4];
extern uint16_t gBatteryVoltageAverage;
extern uint8_t  gBatteryDisplayLevel;
extern bool     gChargingWithTypeC;
extern bool     gLowBatteryBlink;
extern bool     gLowBattery;
extern bool     gLowBatteryConfirmed;
extern uint16_t gBatteryCheckCounter;

unsigned int BATTERY_VoltsToPercent(unsigned int voltage_10mV);
void         BATTERY_GetReadings(bool bDisplayBatteryLevel);
void         BATTERY_Sample(void);

#endif
