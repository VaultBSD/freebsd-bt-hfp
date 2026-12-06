/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <stdio.h>

#include "sco.h"

int
main(void)
{

	assert(bthfpd_cvsd_tx_bytes(0) == 48U);
	assert(bthfpd_cvsd_tx_bytes(12) == 48U);
	assert(bthfpd_cvsd_tx_bytes(16) == 16U);
	assert(bthfpd_cvsd_tx_bytes(25) == 24U);
	assert(bthfpd_cvsd_tx_bytes(30) == 30U);
	assert(bthfpd_cvsd_tx_bytes(47) == 46U);
	assert(bthfpd_cvsd_tx_bytes(48) == 48U);
	assert(bthfpd_cvsd_tx_bytes(60) == 48U);
	assert(bthfpd_cvsd_tx_bytes(96) == 48U);
	assert(bthfpd_cvsd_tx_bytes(240) == 48U);

	assert(bthfpd_cvsd_interval_ns(48) == 3000000L);
	assert(bthfpd_cvsd_interval_ns(24) == 1500000L);
	assert(bthfpd_cvsd_interval_ns(16) == 1000000L);
	assert(bthfpd_cvsd_interval_ns(30) == 1875000L);

	puts("test_sco: PASS");
	return (0);
}
