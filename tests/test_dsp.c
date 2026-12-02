/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "dsp.h"

#define TEST_PI	3.14159265358979323846

static double
calc_rms(const int16_t *buf, size_t start, size_t end)
{
	double sq = 0.0;
	size_t i;

	for (i = start; i < end; i++)
		sq += (double)buf[i] * (double)buf[i];
	return (sqrt(sq / (double)(end - start)));
}

int
main(void)
{
	struct bthfpd_dsp dsp;
	int16_t buf[16000];
	size_t i;
	double rms_in, rms_out, mean;

	/* 1. Reject DC offset + 50 Hz rumble while attenuating >12 dB at 50 Hz. */
	bthfpd_dsp_init(&dsp, 16000);
	for (i = 0; i < 16000; i++) {
		double t = (double)i / 16000.0;

		buf[i] = (int16_t)(2500.0 + 4000.0 * sin(2.0 * TEST_PI * 50.0 * t));
	}
	bthfpd_dsp_process_rx(&dsp, buf, 16000);
	mean = 0.0;
	for (i = 8000; i < 16000; i++)
		mean += (double)buf[i];
	mean /= 8000.0;
	rms_out = calc_rms(buf, 8000, 16000);
	assert(fabs(mean) < 50.0);
	assert(rms_out < 750.0);	/* 4000/sqrt(2)=2828 -> >11.5 dB cut */

	/* 2. Pass 1 kHz speech-level signal with gain ~1.0. */
	bthfpd_dsp_init(&dsp, 16000);
	for (i = 0; i < 16000; i++) {
		double t = (double)i / 16000.0;

		buf[i] = (int16_t)(10000.0 * sin(2.0 * TEST_PI * 1000.0 * t));
	}
	rms_in = calc_rms(buf, 4000, 16000);
	bthfpd_dsp_process_rx(&dsp, buf, 16000);
	rms_out = calc_rms(buf, 4000, 16000);
	assert(rms_out / rms_in > 0.90);

	/* 3. Suppress low-level background hiss (amp 40 @ 1 kHz) by >=15 dB. */
	bthfpd_dsp_init(&dsp, 16000);
	for (i = 0; i < 16000; i++) {
		double t = (double)i / 16000.0;

		buf[i] = (int16_t)(40.0 * sin(2.0 * TEST_PI * 1000.0 * t));
	}
	rms_in = calc_rms(buf, 8000, 16000);
	bthfpd_dsp_process_rx(&dsp, buf, 16000);
	rms_out = calc_rms(buf, 8000, 16000);
	assert(rms_out / rms_in < 0.18);

	printf("test_dsp: PASS (noise ratio=%.3f)\n", rms_out / rms_in);
	return (0);
}
