/*
 * Portions Copyright (c) 1995-2002 RealNetworks, Inc. All Rights Reserved.
 * Version: RCSL 1.0/RPSL 1.0.
 *
 * The contents of this file, and the files included with this file, are subject
 * to the RealNetworks Public Source License Version 1.0 (the "RPSL"), available
 * at https://www.helixcommunity.org/content/rpsl unless you have licensed this
 * file under the RealNetworks Community Source License Version 1.0 (the "RCSL"),
 * available at https://www.helixcommunity.org/content/rcsl, in which case the
 * RCSL applies. License copies are in third_party/helix. You may not use this
 * file except in compliance with the RPSL or an applicable valid RCSL.
 *
 * This file is part of the Helix DNA Technology. RealNetworks is the developer
 * of the Original Code and owns the copyrights in the portions it created.
 * Distributed AS IS, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, QUIET
 * ENJOYMENT OR NON-INFRINGEMENT.
 *
 * Modified 2026-11-20 for SY-RTOS MP3 Player: replace dynamic allocation with
 * fixed, single-instance storage. No decoder calculations are changed.
 */
#include "coder.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    MP3DecInfo decoder;
    FrameHeader header;
    SideInfo side;
    ScaleFactorInfo scales;
    HuffmanInfo huffman;
    DequantInfo dequant;
    IMDCTInfo imdct;
    SubbandInfo subband;
} DecoderStorage;

static DecoderStorage storage;
static bool allocated;

MP3DecInfo *AllocateBuffers(void)
{
    if (allocated) {
        return NULL;
    }
    memset(&storage, 0, sizeof storage);
    storage.decoder.FrameHeaderPS = &storage.header;
    storage.decoder.SideInfoPS = &storage.side;
    storage.decoder.ScaleFactorInfoPS = &storage.scales;
    storage.decoder.HuffmanInfoPS = &storage.huffman;
    storage.decoder.DequantInfoPS = &storage.dequant;
    storage.decoder.IMDCTInfoPS = &storage.imdct;
    storage.decoder.SubbandInfoPS = &storage.subband;
    allocated = true;
    return &storage.decoder;
}

void FreeBuffers(MP3DecInfo *decoder)
{
    assert(decoder == &storage.decoder);
    memset(&storage, 0, sizeof storage);
    allocated = false;
}
