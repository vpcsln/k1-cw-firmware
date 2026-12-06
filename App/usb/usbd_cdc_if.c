#include "usbd_core.h"
#include "usbd_cdc.h"
#include "usb_config.h"

void usbd_ep_cancel_write(const uint8_t ep);

#define CDC_IN_EP  0x81
#define CDC_OUT_EP 0x02
#define CDC_INT_EP 0x83

#define USBD_VID           0x36b7
#define USBD_PID           0xFFFF
#define USBD_MAX_POWER     100
#define USBD_LANGID_STRING 1033

#define USB_CONFIG_SIZE (9 + CDC_ACM_DESCRIPTOR_LEN)
#define CDC_MAX_MPS     64

uint8_t dma_in_ep_idx  = (CDC_IN_EP & 0x7f);
uint8_t dma_out_ep_idx = CDC_OUT_EP;

static const uint8_t cdc_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01, USBD_VID, USBD_PID, 0x0100, 0x01),
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE, 0x02, 0x01, USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    CDC_ACM_DESCRIPTOR_INIT(0x00, CDC_INT_EP, CDC_OUT_EP, CDC_IN_EP, 0x02),
    USB_LANGID_INIT(USBD_LANGID_STRING),
    /* string 1: manufacturer "UV-K1" */
    0x0C, USB_DESCRIPTOR_TYPE_STRING,
    'U', 0, 'V', 0, '-', 0, 'K', 0, '1', 0,
    /* string 2: product "UV-K1 CW" */
    0x12, USB_DESCRIPTOR_TYPE_STRING,
    'U', 0, 'V', 0, '-', 0, 'K', 0, '1', 0, ' ', 0, 'C', 0, 'W', 0,
    /* string 3: serial number */
    0x16, USB_DESCRIPTOR_TYPE_STRING,
    'K', 0, '1', 0, 'C', 0, 'W', 0, '0', 0, '0', 0, '0', 0, '0', 0, '0', 0, '1', 0,
    0x00
};

/* Arm OUT reads for one endpoint packet (CDC_MAX_MPS = 64 B) so exact 64-byte
 * transfers (e.g. slot-install packets) are delivered immediately. */
USB_MEM_ALIGNX uint8_t read_buffer[CDC_MAX_MPS];

static cdc_acm_rx_buf_t client_rx_buf;
volatile bool    ep_tx_busy_flag = false;
volatile uint8_t dtr_enable      = 0u;
static uint8_t   cdc_tx_fail_run = 0u;

void usbd_configure_done_callback(void)
{
    usbd_ep_start_read(CDC_OUT_EP, read_buffer, sizeof(read_buffer));
}

void usbd_cdc_acm_bulk_out(uint8_t ep, uint32_t nbytes)
{
    (void)ep;
    cdc_acm_rx_buf_t *rx_buf = &client_rx_buf;
    if (nbytes && rx_buf->buf) {
        cdc_tx_fail_run = 0u;
        const uint8_t *buf = read_buffer;
        uint32_t pointer = *rx_buf->write_pointer;
        while (nbytes) {
            const uint32_t rem = rx_buf->size - pointer;
            if (rem == 0u) {
                pointer = 0u;
                continue;
            }
            const uint32_t size = (rem < nbytes) ? rem : nbytes;
            memcpy(rx_buf->buf + pointer, buf, size);
            buf     += size;
            nbytes  -= size;
            pointer += size;
        }
        if (pointer >= rx_buf->size)
            pointer = 0u;
        *rx_buf->write_pointer = pointer;
    }
    usbd_ep_start_read(CDC_OUT_EP, read_buffer, sizeof(read_buffer));
}

void usbd_cdc_acm_bulk_in(uint8_t ep, uint32_t nbytes)
{
    (void)ep;
    if ((nbytes % CDC_MAX_MPS) == 0u && nbytes) {
        usbd_ep_start_write(CDC_IN_EP, NULL, 0u);
    } else {
        ep_tx_busy_flag = false;
    }
}

struct usbd_endpoint cdc_out_ep = {
    .ep_addr = CDC_OUT_EP,
    .ep_cb   = usbd_cdc_acm_bulk_out
};

struct usbd_endpoint cdc_in_ep = {
    .ep_addr = CDC_IN_EP,
    .ep_cb   = usbd_cdc_acm_bulk_in
};

struct usbd_interface intf0;
struct usbd_interface intf1;

void cdc_acm_init(cdc_acm_rx_buf_t rx_buf)
{
    memcpy(&client_rx_buf, &rx_buf, sizeof(cdc_acm_rx_buf_t));
    *client_rx_buf.write_pointer = 0u;

    usbd_desc_register(cdc_descriptor);
    usbd_add_interface(usbd_cdc_acm_init_intf(&intf0));
    usbd_add_interface(usbd_cdc_acm_init_intf(&intf1));
    usbd_add_endpoint(&cdc_out_ep);
    usbd_add_endpoint(&cdc_in_ep);
    usbd_initialize();
}

void usbd_cdc_acm_set_dtr(uint8_t intf, bool dtr)
{
    (void)intf;
    dtr_enable      = dtr ? 1u : 0u;
    cdc_tx_fail_run = 0u;
}

bool cdc_acm_is_dtr_active(void)
{
    return dtr_enable != 0u;
}

static void cdc_send_blocking(const uint8_t *buf, uint32_t size, bool track_dtr)
{
    uint32_t timeout = 400000u;
    ep_tx_busy_flag = true;
    while (usbd_ep_start_write(CDC_IN_EP, buf, size) != 0 && --timeout)
        ;
    while (timeout && ep_tx_busy_flag && --timeout)
        ;
    if (!timeout) {
        const uint32_t primask = __get_PRIMASK();
        __disable_irq();
        usbd_ep_cancel_write(CDC_IN_EP);
        ep_tx_busy_flag = false;
        __set_PRIMASK(primask);
        if (track_dtr && ++cdc_tx_fail_run >= 3u)
            dtr_enable = 0u;
    } else {
        cdc_tx_fail_run = 0u;
    }
}

void cdc_acm_data_send_with_dtr(const uint8_t *buf, uint32_t size)
{
    if (!dtr_enable || size == 0u)
        return;
    cdc_send_blocking(buf, size, true);
}

void cdc_acm_data_send_reply(const uint8_t *buf, uint32_t size)
{
    if (size == 0u)
        return;
    cdc_send_blocking(buf, size, false);
}

void cdc_acm_data_send_with_dtr_async(const uint8_t *buf, uint32_t size)
{
    if (size != 0u)
        usbd_ep_start_write(CDC_IN_EP, buf, size);
}
