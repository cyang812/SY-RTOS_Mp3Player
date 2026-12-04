/*
 * Portions Copyright (c) 1995-2002 RealNetworks, Inc. All Rights Reserved.
 * Version: RCSL 1.0/RPSL 1.0.
 *
 * The contents of this file, and the files included with this file, are subject
 * to the RealNetworks Public Source License Version 1.0 (the "RPSL"), available
 * at https://www.helixcommunity.org/content/rpsl unless you have licensed this
 * file under the RealNetworks Community Source License Version 1.0 (the "RCSL"),
 * available at https://www.helixcommunity.org/content/rcsl, in which case the
 * RCSL applies. License copies are in third_party/helix-aac. You may not use
 * this file except in compliance with the RPSL or an applicable valid RCSL.
 *
 * Modified 2026-12-03 for SY-RTOS MP3 Player: replace dynamic allocation with
 * fixed, single-instance storage backed by DecoderSdramScratch (zero C heap).
 */
#include "aac_coder.h"
#include "decoder_sdram.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>

_Static_assert(sizeof(decoder_sdram.m4a.codec.aac.dec_info) >= sizeof(AACDecInfo),
               "M4A_AAC_DEC_WORDS too small for AACDecInfo");
_Static_assert(sizeof(decoder_sdram.m4a.codec.aac.ps_info) >= sizeof(PSInfoBase),
               "M4A_AAC_PS_WORDS too small for PSInfoBase");

static bool allocated;

void ClearBuffer(void *buf, int nBytes)
{
    if (buf != NULL && nBytes > 0) {
        memset(buf, 0, (size_t)nBytes);
    }
}

AACDecInfo *AllocateBuffers(void)
{
    AACDecInfo *aacDecInfo;
    PSInfoBase *psInfoBase;

    if (allocated) {
        return NULL;
    }

    aacDecInfo = (AACDecInfo *)(void *)decoder_sdram.m4a.codec.aac.dec_info;
    psInfoBase = (PSInfoBase *)(void *)decoder_sdram.m4a.codec.aac.ps_info;
    memset(aacDecInfo, 0, sizeof(AACDecInfo));
    memset(psInfoBase, 0, sizeof(PSInfoBase));
    aacDecInfo->psInfoBase = (void *)psInfoBase;
    allocated = true;
    return aacDecInfo;
}

AACDecInfo *AllocateBuffersPre(void **space, int *len)
{
    (void)space;
    (void)len;
    return NULL;
}

void FreeBuffers(AACDecInfo *aacDecInfo)
{
    if (aacDecInfo == NULL) {
        return;
    }
    assert((void *)aacDecInfo == (void *)decoder_sdram.m4a.codec.aac.dec_info);
    memset(decoder_sdram.m4a.codec.aac.dec_info, 0, sizeof(AACDecInfo));
    memset(decoder_sdram.m4a.codec.aac.ps_info, 0, sizeof(PSInfoBase));
    allocated = false;
}
