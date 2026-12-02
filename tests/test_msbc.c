/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/types.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msbc.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double
compute_snr_aligned(const int16_t *ref, const int16_t *got, size_t n,
    int max_lag)
{
	double best_snr = -100.0;
	int lag;

	for (lag = -max_lag; lag <= max_lag; lag++) {
		double sig = 0.0, err = 0.0;
		size_t i;

		for (i = (size_t)max_lag; i + (size_t)max_lag < n; i++) {
			double r = (double)ref[i];
			double g = (double)got[(ssize_t)i + lag];

			sig += r * r;
			err += (r - g) * (r - g);
		}
		if (err < 1e-9)
			err = 1e-9;
		{
			double snr = 10.0 * log10(sig / err);
			if (snr > best_snr)
				best_snr = snr;
		}
	}
	return (best_snr);
}

int
main(void)
{
	struct msbc_enc enc;
	struct msbc_dec dec;
	enum { NFRAMES = 32, NSAMP = NFRAMES * MSBC_SAMPLES_PER_FRAME };
	int16_t in_pcm[NSAMP];
	int16_t out_pcm[NSAMP];
	uint8_t esco_buf[NFRAMES * MSBC_ESCO_PACKET_BYTES];
	uint8_t msbc_raw[NFRAMES * MSBC_FRAME_BYTES];
	size_t i;
	double snr;

	for (i = 0; i < NSAMP; i++) {
		in_pcm[i] = (int16_t)(16000.0 *
		    sin(2.0 * M_PI * 1000.0 * (double)i / 16000.0));
	}

	msbc_enc_init(&enc);
	msbc_dec_init(&dec);

	for (i = 0; i < NFRAMES; i++) {
		uint8_t pkt[MSBC_ESCO_PACKET_BYTES];

		assert(msbc_encode_esco(&enc, &in_pcm[i * MSBC_SAMPLES_PER_FRAME],
		    pkt) == 0);
		assert(pkt[0] == 0x01);
		assert(pkt[2] == MSBC_SYNCWORD);
		memcpy(&esco_buf[i * MSBC_ESCO_PACKET_BYTES], pkt, sizeof(pkt));
		memcpy(&msbc_raw[i * MSBC_FRAME_BYTES], pkt + 2,
		    MSBC_FRAME_BYTES);
	}

	/* Decode through fragmented eSCO stream with leading garbage for resync. */
	{
		uint8_t noisy[13 + sizeof(esco_buf)];
		int decoded = 0;
		size_t off = 0;

		memset(noisy, 0x55, 13);
		memcpy(noisy + 13, esco_buf, sizeof(esco_buf));

		while (off < sizeof(noisy)) {
			size_t step = (sizeof(noisy) - off > 17) ? 17 :
			    (sizeof(noisy) - off);
			int n = msbc_decode_esco_stream(&dec, noisy + off,
			    step, out_pcm + decoded, NSAMP - (size_t)decoded);

			assert(n >= 0);
			decoded += n;
			off += step;
		}
		assert(decoded == NSAMP);
	}

	snr = compute_snr_aligned(in_pcm, out_pcm, NSAMP, 90);
	printf("Self roundtrip SNR: %.2f dB\n", snr);
	assert(snr > 25.0);

	/* Corrupt CRC test */
	{
		int16_t dummy[MSBC_SAMPLES_PER_FRAME];
		uint8_t bad[MSBC_FRAME_BYTES];

		memcpy(bad, msbc_raw, sizeof(bad));
		bad[3] ^= 0xFF;
		assert(msbc_decode_frame(&dec, bad, dummy) == -1);
	}

	/* Dump raw mSBC and reference PCM for optional sbcenc/sbcdec cross-check. */
	{
		FILE *fp;

		fp = fopen(".test/msbc_self.sbc", "wb");
		if (fp != NULL) {
			fwrite(msbc_raw, 1, sizeof(msbc_raw), fp);
			fclose(fp);
		}
		fp = fopen(".test/pcm_in.s16", "wb");
		if (fp != NULL) {
			fwrite(in_pcm, sizeof(int16_t), NSAMP, fp);
			fclose(fp);
		}
	}

	puts("test_msbc: PASS");
	return (0);
}
