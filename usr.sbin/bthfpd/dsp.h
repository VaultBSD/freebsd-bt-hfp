/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_DSP_H_
#define _BTHFPD_DSP_H_

#include <stddef.h>
#include <stdint.h>

struct bthfpd_dsp {
	double	b0, b1, b2, a1, a2;
	double	z1, z2;
	double	env;
	double	gain;
	double	att_env;
	double	rel_env;
	double	att_gain;
	double	rel_gain;
	double	thresh;
	double	floor_gain;
};

void	bthfpd_dsp_init(struct bthfpd_dsp *dsp, int sample_rate);
void	bthfpd_dsp_process_rx(struct bthfpd_dsp *dsp, int16_t *pcm,
	    size_t count);

#endif /* !_BTHFPD_DSP_H_ */
