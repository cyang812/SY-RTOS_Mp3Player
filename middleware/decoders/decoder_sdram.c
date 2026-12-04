#include "decoder_sdram.h"

#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
DecoderSdramScratch decoder_sdram;
