/* Host emulation stubs for PY25Q16 flash, ST7565 framebuffer, Multiboot & battery. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cw/cw_rf.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "helper/battery.h"
#include "misc.h"
#include "settings.h"
#include "ui/multiboot.h"

/* Simulated 64 KiB bank of PY25Q16 NOR flash */
uint8_t gSimFlash[65536];

uint8_t gStatusLine[LCD_WIDTH];
uint8_t gFrameBuffer[FRAME_LINES][LCD_WIDTH];

DriverEepromShim_t gEeprom;
KEY_Code_t gKeyReading0     = KEY_INVALID;
KEY_Code_t gKeyReading1     = KEY_INVALID;
uint16_t   gDebounceCounter = 0u;
bool       gWasFKeyPressed  = false;

uint16_t gBatteryCalibration[6] = { 1900, 2000, 2100, 2000, 2200, 2300 };
uint16_t gBatteryCurrentVoltage = 2050u;
uint16_t gBatteryCurrent        = 0u;
uint16_t gBatteryVoltages[4]    = { 2050, 2050, 2050, 2050 };
uint16_t gBatteryVoltageAverage = 805u;
uint8_t  gBatteryDisplayLevel   = 5u;
bool     gChargingWithTypeC     = false;
bool     gLowBatteryBlink       = false;
bool     gLowBattery            = false;
bool     gLowBatteryConfirmed   = false;
uint16_t gBatteryCheckCounter   = 0u;

unsigned int BATTERY_VoltsToPercent(unsigned int voltage_10mV)
{
    if (voltage_10mV >= 830u) return 100u;
    if (voltage_10mV <= 630u) return 0u;
    return (voltage_10mV - 630u) / 2u;
}

void SIM_FlashReset(void)
{
    memset(gSimFlash, 0xFF, sizeof(gSimFlash));
}

void PY25Q16_ReadBuffer(uint32_t Address, void *pBuffer, uint32_t Size)
{
    if (Address + Size <= sizeof(gSimFlash))
        memcpy(pBuffer, gSimFlash + Address, Size);
    else
        memset(pBuffer, 0xFF, Size);
}

void PY25Q16_SectorErase(uint32_t Address)
{
    const uint32_t base = Address & ~0xFFFu;
    if (base + 4096u <= sizeof(gSimFlash))
        memset(gSimFlash + base, 0xFF, 4096u);
}

void PY25Q16_WriteBuffer(uint32_t Address, const void *pBuffer, uint32_t Size, bool Append)
{
    (void)Append;
    if (Address + Size > sizeof(gSimFlash))
        return;
    const uint8_t *src = (const uint8_t *)pBuffer;
    /* Real NOR flash behavior: programming can only clear 1 -> 0 bits */
    for (uint32_t i = 0u; i < Size; i++)
        gSimFlash[Address + i] &= src[i];
}

uint8_t MB_GetRunningSlot(void) { return 1u; }
uint8_t MB_GetActiveBank(void)  { return 1u; }

uint32_t gSimStatusBlits = 0u;
uint32_t gSimLineBlits[FRAME_LINES] = { 0u };

void ST7565_BlitFullScreen(void)
{
    for (unsigned i = 0u; i < FRAME_LINES; i++)
        gSimLineBlits[i]++;
}
void ST7565_BlitStatusLine(void) { gSimStatusBlits++; }
void ST7565_BlitLine(unsigned line)
{
    if (line < FRAME_LINES)
        gSimLineBlits[line]++;
}
void ST7565_DrawLine(const unsigned int Column, const unsigned int Line, const uint8_t *pBitmap, const unsigned int Size)
{ (void)Column; (void)Line; (void)pBitmap; (void)Size; }
void ST7565_ContrastAndInv(void) {}

int16_t CW_RF_RssiToDbm(uint16_t raw_rssi, uint32_t freq_10hz)
{
    (void)freq_10hz;
    int16_t dbm = (int16_t)((int16_t)(raw_rssi >> 1) - 164);
    if (dbm < -150) dbm = -150;
    if (dbm > -30)  dbm = -30;
    return dbm;
}

void _putchar(char c) { (void)c; }

uint32_t SCHEDULER_GetTick10ms(void) { return 100u; }
uint32_t SCHEDULER_NowMs(void)       { return 1000u; }

/* Export current 128x64 ST7565 framebuffer (status line + 7 pages) as a crisp
 * 4x-upscaled 512x256 RGB PPM image (classic dark-green-on-amber/ice LCD look). */
void SIM_SaveLcdPpm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const int scale = 4;
    const int W = 128 * scale;
    const int H = 64 * scale;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = 0; y < H; y++) {
        const int ly = y / scale;
        const int page = ly / 8;
        const int bit  = ly % 8;
        for (int x = 0; x < W; x++) {
            const int lx = x / scale;
            const uint8_t byte = (page == 0) ? gStatusLine[lx] : gFrameBuffer[page - 1][lx];
            const bool on = ((byte >> bit) & 1u) != 0u;
            /* Crisp backlit LCD palette: off = soft ice-blue, on = deep navy-black */
            uint8_t rgb[3];
            if (on) { rgb[0] = 18;  rgb[1] = 26;  rgb[2] = 42;  }
            else    { rgb[0] = 220; rgb[1] = 232; rgb[2] = 240; }
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}
