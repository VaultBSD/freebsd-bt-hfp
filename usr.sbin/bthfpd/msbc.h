/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_MSBC_H_
#define _BTHFPD_MSBC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSBC_SAMPLE_RATE	16000
#define MSBC_SAMPLES_PER_FRAME	120
#define MSBC_FRAME_BYTES	57
#define MSBC_ESCO_PACKET_BYTES	60
#define MSBC_SYNCWORD		0xAD

struct msbc_enc {
	double		x[80];
	uint8_t		seq;
};

struct msbc_dec {
	double		v[160];
	int16_t		prev_pcm[MSBC_SAMPLES_PER_FRAME];
	uint8_t		rxbuf[MSBC_ESCO_PACKET_BYTES * 2];
	size_t		rxlen;
	bool		has_prev;
};

void	msbc_enc_init(struct msbc_enc *enc);
int	msbc_encode_frame(struct msbc_enc *enc,
	    const int16_t pcm[MSBC_SAMPLES_PER_FRAME],
	    uint8_t out[MSBC_FRAME_BYTES]);
int	msbc_encode_esco(struct msbc_enc *enc,
	    const int16_t pcm[MSBC_SAMPLES_PER_FRAME],
	    uint8_t out[MSBC_ESCO_PACKET_BYTES]);

void	msbc_dec_init(struct msbc_dec *dec);
int	msbc_decode_frame(struct msbc_dec *dec,
	    const uint8_t frame[MSBC_FRAME_BYTES],
	    int16_t pcm[MSBC_SAMPLES_PER_FRAME]);
int	msbc_decode_esco_stream(struct msbc_dec *dec, const uint8_t *data,
	    size_t len, int16_t *pcm_out, size_t max_samples);

#endif /* !_BTHFPD_MSBC_H_ */
