/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "at.h"
#include "msbc.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct bthfpd_state st;
	struct bthfpd_at_reply rep;
	struct msbc_dec dec;
	int16_t pcm[MSBC_SAMPLES_PER_FRAME * 8];
	char line[256];
	size_t n;

	memset(&st, 0, sizeof(st));
	bthfpd_at_init(&st, BTHFPD_PROFILE_HFP);
	n = (size < sizeof(line) - 1) ? size : sizeof(line) - 1;
	memcpy(line, data, n);
	line[n] = '\0';
	bthfpd_at_process_line(&st, line, &rep);

	msbc_dec_init(&dec);
	msbc_decode_esco_stream(&dec, data, size, pcm,
	    sizeof(pcm) / sizeof(pcm[0]));
	return (0);
}
