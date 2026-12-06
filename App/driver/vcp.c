#include "driver/vcp.h"
#include "usb_config.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_gpio.h"
#include "driver/system.h"

uint8_t           VCP_RxBuf[VCP_RX_BUF_SIZE];
volatile uint32_t VCP_RxBufPointer = 0u;

void VCP_Init(void)
{
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
    LL_IOP_GRP1_EnableClock(LL_IOP_GRP1_PERIPH_GPIOA);

    /* Force clean USB re-enumeration after bootloader hand-off. */
    LL_APB1_GRP1_ForceReset(LL_APB1_GRP1_PERIPH_USBD);
    LL_GPIO_ResetOutputPin(GPIOA, LL_GPIO_PIN_12);
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_12, LL_GPIO_MODE_OUTPUT);
    SYSTEM_DelayMs(50);
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_12, LL_GPIO_MODE_ANALOG);
    LL_APB1_GRP1_ReleaseReset(LL_APB1_GRP1_PERIPH_USBD);

    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_USBD);

    cdc_acm_rx_buf_t rx_buf = {
        .buf = VCP_RxBuf,
        .size = sizeof(VCP_RxBuf),
        .write_pointer = &VCP_RxBufPointer,
    };
    cdc_acm_init(rx_buf);

    NVIC_SetPriority(USBD_IRQn, 3);
    NVIC_EnableIRQ(USBD_IRQn);
}

void VCP_Send(const void *buf, uint32_t len)
{
    if (len == 0u || !buf)
        return;
    cdc_acm_data_send_with_dtr((const uint8_t *)buf, len);
}

void VCP_SendReply(const void *buf, uint32_t len)
{
    if (len == 0u || !buf)
        return;
    cdc_acm_data_send_reply((const uint8_t *)buf, len);
}

bool VCP_IsConnected(void)
{
    return cdc_acm_is_dtr_active();
}
