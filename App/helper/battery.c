#include "helper/battery.h"
#include "board.h"
#include "misc.h"
#include "settings.h"

uint16_t gBatteryCalibration[6] = { 1900, 2000, 2100, 2000, 2200, 2300 };
uint16_t gBatteryCurrentVoltage = 0u;
uint16_t gBatteryCurrent        = 0u;
uint16_t gBatteryVoltages[4]    = { 0u };
uint16_t gBatteryVoltageAverage = 780u;
uint8_t  gBatteryDisplayLevel   = 5u;
bool     gChargingWithTypeC     = false;
bool     gLowBatteryBlink       = false;
bool     gLowBattery            = false;
bool     gLowBatteryConfirmed   = false;
uint16_t gBatteryCheckCounter   = 0u;

static uint8_t s_batt_idx = 0u;

static const uint16_t kBattCurves[5][6][2] = {
    [BATTERY_TYPE_1600_MAH] = { {828,100},{814,97},{760,25},{729,6},{630,0},{0,0} },
    [BATTERY_TYPE_2200_MAH] = { {832,100},{813,95},{740,60},{707,21},{682,5},{630,0} },
    [BATTERY_TYPE_3500_MAH] = { {837,100},{826,95},{750,50},{700,25},{620,5},{600,0} },
    [BATTERY_TYPE_1400_MAH] = { {828,100},{813,97},{758,25},{726,6},{630,0},{0,0} },
    [BATTERY_TYPE_2500_MAH] = { {839,100},{818,95},{745,55},{703,25},{668,5},{623,0} },
};

unsigned int BATTERY_VoltsToPercent(const unsigned int voltage_10mV)
{
    uint8_t t = gEeprom.BATTERY_TYPE;
    if (t >= BATTERY_TYPE_COUNT)
        t = BATTERY_TYPE_2500_MAH;
    const uint16_t (*crv)[2] = kBattCurves[t];
    for (unsigned int i = 1u; i < 6u; i++) {
        if (crv[i][0] == 0u && crv[i - 1u][0] == 0u)
            break;
        if (voltage_10mV > crv[i][0]) {
            const int denom = (int)crv[i - 1u][0] - (int)crv[i][0];
            if (denom <= 0)
                return crv[i - 1u][1];
            const int num = ((int)voltage_10mV - (int)crv[i][0]) *
                            ((int)crv[i - 1u][1] - (int)crv[i][1]);
            int p = (int)crv[i][1] + num / denom;
            if (p < 0) p = 0;
            if (p > 100) p = 100;
            return (unsigned int)p;
        }
    }
    return 0u;
}

void BATTERY_GetReadings(const bool bDisplayBatteryLevel)
{
    (void)bDisplayBatteryLevel;
    const uint16_t avg = (uint16_t)((gBatteryVoltages[0] + gBatteryVoltages[1] +
                                     gBatteryVoltages[2] + gBatteryVoltages[3]) / 4u);
    const uint16_t cal = gBatteryCalibration[3] ? gBatteryCalibration[3] : 2000u;
    gBatteryVoltageAverage = (uint16_t)(((uint32_t)avg * 760u) / cal);

    if (gBatteryVoltageAverage > 890u) {
        gBatteryDisplayLevel = 7u;
    } else if (gBatteryVoltageAverage < 620u) {
        gBatteryDisplayLevel = 0u;
    } else {
        gBatteryDisplayLevel = 1u;
        static const uint8_t levels[5] = { 5u, 17u, 41u, 65u, 88u };
        const uint8_t perc = (uint8_t)BATTERY_VoltsToPercent(gBatteryVoltageAverage);
        for (int i = 4; i >= 0; i--) {
            if (perc > levels[i]) {
                gBatteryDisplayLevel = (uint8_t)(i + 2);
                break;
            }
        }
    }

    gChargingWithTypeC = (gBatteryCurrent >= 501u);
    if (gBatteryDisplayLevel > 2u) {
        gLowBattery = false;
        gLowBatteryConfirmed = false;
    } else if (gBatteryDisplayLevel < 2u) {
        gLowBattery = true;
    }
}

void BATTERY_Sample(void)
{
    BOARD_ADC_GetBatteryInfo(&gBatteryVoltages[s_batt_idx], &gBatteryCurrent);
    s_batt_idx = (uint8_t)((s_batt_idx + 1u) & 3u);
    BATTERY_GetReadings(false);
}
