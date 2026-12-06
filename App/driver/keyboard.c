#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/systick.h"
#include "misc.h"

KEY_Code_t gKeyReading0     = KEY_INVALID;
KEY_Code_t gKeyReading1     = KEY_INVALID;
uint16_t   gDebounceCounter = 0u;
bool       gWasFKeyPressed  = false;

static const KEY_Code_t kKeyMap[5][4] = {
    { KEY_SIDE1, KEY_SIDE2, KEY_INVALID, KEY_INVALID },
    { KEY_MENU,  KEY_1,     KEY_4,       KEY_7       },
    { KEY_UP,    KEY_2,     KEY_5,       KEY_8       },
    { KEY_DOWN,  KEY_3,     KEY_6,       KEY_9       },
    { KEY_EXIT,  KEY_STAR,  KEY_0,       KEY_F       },
};

static const uint32_t kColMasks[4] = {
    LL_GPIO_PIN_6, LL_GPIO_PIN_5, LL_GPIO_PIN_4, LL_GPIO_PIN_3
};

static const uint32_t kRowMasks[4] = {
    LL_GPIO_PIN_15, LL_GPIO_PIN_14, LL_GPIO_PIN_13, LL_GPIO_PIN_12
};

#define ALL_COLS (LL_GPIO_PIN_6 | LL_GPIO_PIN_5 | LL_GPIO_PIN_4 | LL_GPIO_PIN_3)
#define ALL_ROWS (LL_GPIO_PIN_15 | LL_GPIO_PIN_14 | LL_GPIO_PIN_13 | LL_GPIO_PIN_12)

KEY_Code_t KEYBOARD_Poll(void)
{
    KEY_Code_t Key = KEY_INVALID;

    for (unsigned int j = 0u; j < 5u; j++) {
        GPIOB->BSRR = ALL_COLS;
        if (j > 0u)
            GPIOB->BRR = kColMasks[j - 1u];

        uint32_t reg = 0u;
        uint32_t match = 0u;
        for (unsigned int k = 0u; k < 8u; k++) {
            SYSTICK_DelayUs(10);
            const uint32_t r2 = GPIOB->IDR & ALL_ROWS;
            if (r2 != reg) {
                match = 0u;
                reg   = r2;
            } else {
                match++;
                if (match >= 2u)
                    break;
            }
        }
        if (match < 2u)
            continue;

        for (unsigned int i = 0u; i < 4u; i++) {
            if ((reg & kRowMasks[i]) == 0u) {
                Key = kKeyMap[j][i];
                break;
            }
        }
        if (Key != KEY_INVALID)
            break;
    }

    GPIOB->BSRR = ALL_COLS;
    return Key;
}

KEY_Code_t KEYBOARD_GetKey(void)
{
    KEY_Code_t btn = KEYBOARD_Poll();
    if (btn == KEY_INVALID && GPIO_IsPttPressed())
        btn = KEY_PTT;
    return btn;
}

void HideFKeyIcon(void)
{
    gWasFKeyPressed = false;
    gUpdateStatus   = true;
}
