/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <math.h>
#include <string.h>

#include "dsp.h"

#define BTHFPD_PI		3.14159265358979323846
#define BTHFPD_HPF_HZ		100.0
#define BTHFPD_GATE_THRESH	260.0	/* ~-42 dBFS */
#define BTHFPD_GATE_FLOOR	0.08	/* ~-22 dB attenuation */

void
bthfpd_dsp_init(struct bthfpd_dsp *dsp, int sample_rate)
{
	double fs, w0, cosw0, sinw0, alpha, a0;

	memset(dsp, 0, sizeof(*dsp));
	fs = (sample_rate > 0) ? (double)sample_rate : 16000.0;

	w0 = 2.0 * BTHFPD_PI * (BTHFPD_HPF_HZ / fs);
	cosw0 = cos(w0);
	sinw0 = sin(w0);
	alpha = sinw0 / sqrt(2.0);
	a0 = 1.0 + alpha;

	dsp->b0 = ((1.0 + cosw0) * 0.5) / a0;
	dsp->b1 = -(1.0 + cosw0) / a0;
	dsp->b2 = dsp->b0;
	dsp->a1 = (-2.0 * cosw0) / a0;
	dsp->a2 = (1.0 - alpha) / a0;

	dsp->att_env = 1.0 - exp(-1.0 / (0.005 * fs));
	dsp->rel_env = 1.0 - exp(-1.0 / (0.160 * fs));
	dsp->att_gain = 1.0 - exp(-1.0 / (0.004 * fs));
	dsp->rel_gain = 1.0 - exp(-1.0 / (0.120 * fs));
	dsp->thresh = BTHFPD_GATE_THRESH;
	dsp->floor_gain = BTHFPD_GATE_FLOOR;
	dsp->gain = 1.0;
}

void
bthfpd_dsp_process_rx(struct bthfpd_dsp *dsp, int16_t *pcm, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		double x = (double)pcm[i];
		double y, ay, target, out;
		long iv;

		/* 2nd-order Butterworth 100 Hz HPF (Direct Form II T). */
		y = dsp->b0 * x + dsp->z1;
		dsp->z1 = dsp->b1 * x - dsp->a1 * y + dsp->z2;
		dsp->z2 = dsp->b2 * x - dsp->a2 * y;

		/* Envelope follower + soft downward expander gate. */
		ay = fabs(y);
		dsp->env += ((ay > dsp->env) ? dsp->att_env : dsp->rel_env) *
		    (ay - dsp->env);

		if (dsp->env >= dsp->thresh) {
			target = 1.0;
		} else {
			double ratio = dsp->env / dsp->thresh;

			target = dsp->floor_gain +
			    (1.0 - dsp->floor_gain) * (ratio * ratio);
		}
		dsp->gain += ((target > dsp->gain) ?
		    dsp->att_gain : dsp->rel_gain) * (target - dsp->gain);

		out = y * dsp->gain;
		iv = lrint(out);
		if (iv > 32767L)
			iv = 32767L;
		else if (iv < -32768L)
			iv = -32768L;
		pcm[i] = (int16_t)iv;
	}
}
