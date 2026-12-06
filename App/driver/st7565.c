#include <stdint.h>
#include <stdio.h>

#include "py32f071_ll_bus.h"
#include "py32f071_ll_spi.h"
#include "py32f071_ll_gpio.h"
#include "driver/gpio.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "misc.h"
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
#include "fw_assets.h"
#endif

#define SPIx   SPI1
#define PIN_CS GPIO_MAKE_PIN(GPIOB, LL_GPIO_PIN_2)
#define PIN_A0 GPIO_MAKE_PIN(GPIOA, LL_GPIO_PIN_6)

uint8_t gStatusLine[LCD_WIDTH];
uint8_t gFrameBuffer[FRAME_LINES][LCD_WIDTH];

static void SPI_Init(void)
{
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SPI1);
    LL_IOP_GRP1_EnableClock(LL_IOP_GRP1_PERIPH_GPIOA);

    LL_GPIO_InitTypeDef gpio;
    LL_GPIO_StructInit(&gpio);
    gpio.Mode       = LL_GPIO_MODE_ALTERNATE;
    gpio.Alternate  = LL_GPIO_AF0_SPI1;
    gpio.OutputType = LL_GPIO_OUTPUT_PUSHPULL;
    gpio.Speed      = LL_GPIO_SPEED_FREQ_VERY_HIGH;

    gpio.Pin  = LL_GPIO_PIN_5;
    gpio.Pull = LL_GPIO_PULL_UP;
    LL_GPIO_Init(GPIOA, &gpio);

    gpio.Pin  = LL_GPIO_PIN_7;
    gpio.Pull = LL_GPIO_PULL_NO;
    LL_GPIO_Init(GPIOA, &gpio);

    LL_SPI_InitTypeDef spi;
    LL_SPI_StructInit(&spi);
    spi.TransferDirection = LL_SPI_FULL_DUPLEX;
    spi.Mode              = LL_SPI_MODE_MASTER;
    spi.DataWidth         = LL_SPI_DATAWIDTH_8BIT;
    spi.ClockPolarity     = LL_SPI_POLARITY_HIGH;
    spi.ClockPhase        = LL_SPI_PHASE_2EDGE;
    spi.NSS               = LL_SPI_NSS_SOFT;
    spi.BitOrder          = LL_SPI_MSB_FIRST;
    spi.CRCCalculation    = LL_SPI_CRCCALCULATION_DISABLE;
    spi.BaudRate          = LL_SPI_BAUDRATEPRESCALER_DIV64;
    LL_SPI_Init(SPIx, &spi);
    LL_SPI_Enable(SPIx);
}

static inline void CS_Assert(void)  { GPIO_ResetOutputPin(PIN_CS); }
static inline void CS_Release(void) { GPIO_SetOutputPin(PIN_CS);   }
static inline void A0_Set(void)     { GPIO_SetOutputPin(PIN_A0);   }
static inline void A0_Reset(void)   { GPIO_ResetOutputPin(PIN_A0); }

static uint8_t SPI_WriteByte(uint8_t Value)
{
    while (!LL_SPI_IsActiveFlag_TXE(SPIx)) {}
    LL_SPI_TransmitData8(SPIx, Value);
    while (!LL_SPI_IsActiveFlag_RXNE(SPIx)) {}
    return LL_SPI_ReceiveData8(SPIx);
}

#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
#define LCD_BLANK() (!FW_ASSETS_IsValid())
#else
#define LCD_BLANK() false
#endif

static void DrawLine(uint8_t column, uint8_t line, const uint8_t *lineBuffer, unsigned size_defVal)
{
    const bool blank = LCD_BLANK();
    ST7565_SelectColumnAndLine((uint8_t)(column + 4u), line);
    A0_Set();
    for (unsigned i = 0u; i < size_defVal; i++)
        SPI_WriteByte(blank ? 0u : (lineBuffer ? lineBuffer[i] : (uint8_t)size_defVal));
}

void ST7565_DrawLine(const unsigned int Column, const unsigned int Line, const uint8_t *pBitmap, const unsigned int Size)
{
    CS_Assert();
    DrawLine((uint8_t)Column, (uint8_t)Line, pBitmap, Size);
    CS_Release();
}

static void ST7565_BlitScreen(uint8_t line)
{
    CS_Assert();
    ST7565_WriteByte(0x40u);
    if (line == 0u) {
        DrawLine(0u, 0u, gStatusLine, LCD_WIDTH);
    } else if (line <= FRAME_LINES) {
        DrawLine(0u, line, gFrameBuffer[line - 1u], LCD_WIDTH);
    } else {
        for (uint8_t l = 1u; l <= FRAME_LINES; l++)
            DrawLine(0u, l, gFrameBuffer[l - 1u], LCD_WIDTH);
    }
    CS_Release();
}

void ST7565_BlitFullScreen(void) { ST7565_BlitScreen(8u); }
void ST7565_BlitLine(unsigned line) { ST7565_BlitScreen((uint8_t)(line + 1u)); }
void ST7565_BlitStatusLine(void) { ST7565_BlitScreen(0u); }

void ST7565_FillScreen(uint8_t value)
{
    if (LCD_BLANK())
        value = 0u;
    CS_Assert();
    for (uint8_t line = 0u; line < 8u; line++) {
        ST7565_SelectColumnAndLine(4u, line);
        A0_Set();
        for (uint8_t col = 0u; col < LCD_WIDTH; col++)
            SPI_WriteByte(value);
    }
    CS_Release();
}

#define ST7565_CMD_SOFTWARE_RESET  0xE2u
#define ST7565_CMD_BIAS_SELECT     0xA2u
#define ST7565_CMD_COM_DIRECTION   0xC0u
#define ST7565_CMD_SEG_DIRECTION   0xA0u
#define ST7565_CMD_INVERSE_DISPLAY 0xA6u
#define ST7565_CMD_ALL_PIXEL_ON    0xA4u
#define ST7565_CMD_REGULATION_RATIO 0x20u
#define ST7565_CMD_SET_EV          0x81u
#define ST7565_CMD_POWER_CIRCUIT   0x28u
#define ST7565_CMD_SET_START_LINE  0x40u
#define ST7565_CMD_DISPLAY_ON_OFF  0xAEu

static const uint8_t cmds[] = {
    ST7565_CMD_BIAS_SELECT | 0u,
    ST7565_CMD_COM_DIRECTION | 0u,
    ST7565_CMD_SEG_DIRECTION | 1u,
    ST7565_CMD_INVERSE_DISPLAY | 0u,
    ST7565_CMD_ALL_PIXEL_ON | 0u,
    ST7565_CMD_REGULATION_RATIO | 4u,
    ST7565_CMD_SET_EV,
    31u,
    ST7565_CMD_POWER_CIRCUIT | 0x07u,
    ST7565_CMD_SET_START_LINE | 0u,
    ST7565_CMD_DISPLAY_ON_OFF | 1u,
};

static void ST7565_Cmd(uint8_t i)
{
    if (i == 3u)
        ST7565_WriteByte((uint8_t)(ST7565_CMD_INVERSE_DISPLAY | (gSetting_set_inv ? 1u : 0u)));
    else if (i == 7u)
        ST7565_WriteByte((uint8_t)(21u + gSetting_set_ctr));
    else
        ST7565_WriteByte(cmds[i]);
}

void ST7565_ContrastAndInv(void)
{
    CS_Assert();
    ST7565_WriteByte((uint8_t)(ST7565_CMD_INVERSE_DISPLAY | (gSetting_set_inv ? 1u : 0u)));
    ST7565_WriteByte(ST7565_CMD_SET_EV);
    ST7565_WriteByte((uint8_t)(21u + gSetting_set_ctr));
    CS_Release();
}

void ST7565_Init(void)
{
    SPI_Init();
    CS_Assert();
    ST7565_WriteByte(ST7565_CMD_DISPLAY_ON_OFF | 0u);
    ST7565_WriteByte(ST7565_CMD_SOFTWARE_RESET);
    SYSTEM_DelayMs(120);

    for (uint8_t i = 0u; i < 8u; i++)
        ST7565_Cmd(i);

    ST7565_WriteByte(ST7565_CMD_POWER_CIRCUIT | 0x03u);
    SYSTEM_DelayMs(1);
    ST7565_WriteByte(ST7565_CMD_POWER_CIRCUIT | 0x06u);
    SYSTEM_DelayMs(1);
    for (uint8_t i = 0u; i < 4u; i++)
        ST7565_WriteByte(ST7565_CMD_POWER_CIRCUIT | 0x07u);

    SYSTEM_DelayMs(40);
    ST7565_WriteByte(ST7565_CMD_SET_START_LINE | 0u);
    CS_Release();

    ST7565_FillScreen(0x00u);

    CS_Assert();
    ST7565_WriteByte(ST7565_CMD_DISPLAY_ON_OFF | 1u);
    CS_Release();
}

void ST7565_FixInterfGlitch(void)
{
    CS_Assert();
    for (uint8_t i = 0u; i < ARRAY_SIZE(cmds); i++)
        ST7565_Cmd(i);
    CS_Release();
}

void ST7565_HardwareReset(void) {}

void ST7565_SelectColumnAndLine(uint8_t Column, uint8_t Line)
{
    A0_Reset();
    SPI_WriteByte((uint8_t)(Line + 176u));
    SPI_WriteByte((uint8_t)(((Column >> 4) & 0x0Fu) | 0x10u));
    SPI_WriteByte((uint8_t)(Column & 0x0Fu));
}

void ST7565_WriteByte(uint8_t Value)
{
    A0_Reset();
    SPI_WriteByte(Value);
}
