#include "stm32f7xx_it.h"
#include "sd_diskio.h"
#include "audio_out.h"

void DMA2_Stream3_IRQHandler(void)
{
    sd_diskio_dma_irq();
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
