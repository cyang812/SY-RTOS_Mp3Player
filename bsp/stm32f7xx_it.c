#include "stm32f7xx_it.h"
#include "sd_diskio.h"
#include "audio_out.h"
#include "control_bus.h"
#include "console.h"
#include "display.h"
#include "usb_msc_device.h"
#include "eth_net.h"

void DMA2_Stream3_IRQHandler(void)
{
    sd_diskio_dma_irq();
}

void DMA2_Stream6_IRQHandler(void)
{
    sd_diskio_tx_dma_irq();
}

void SDMMC1_IRQHandler(void)
{
    sd_diskio_sd_irq();
}

void DMA2_Stream4_IRQHandler(void)
{
    audio_out_dma_irq();
}

void SAI2_IRQHandler(void)
{
    audio_out_sai_irq();
}

void I2C3_EV_IRQHandler(void)
{
    control_bus_event_irq();
}

void I2C3_ER_IRQHandler(void)
{
    control_bus_error_irq();
}

void USART1_IRQHandler(void)
{
    console_uart_irq();
}

void OTG_FS_IRQHandler(void)
{
    usb_msc_device_irq();
}

void LTDC_IRQHandler(void)
{
    display_ltdc_irq();
}

void DMA2D_IRQHandler(void)
{
    display_dma2d_irq();
}

void ETH_IRQHandler(void)
{
    eth_net_irq();
}
