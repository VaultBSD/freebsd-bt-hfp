/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "sco.h"

#define BTHFPD_CVSD_ALT2_TX_BYTES	48U	/* 3 * 17 - 3 USB ISOC payload */
#define BTHFPD_CVSD_MIN_TX_BYTES	16U

size_t
bthfpd_cvsd_tx_bytes(uint16_t esco_tx_pkt_len)
{

	/*
	 * open_esco_socket() sets USB ISOC alt=2 (wMaxPacketSize=17, 3 * 17 =
	 * 51B = 3B HCI SCO header + 48B payload). Clamp invalid (< 16B) and
	 * larger (>= 48B, e.g. 2-EV3 60B or HV3/EV3) packet lengths to 48B so
	 * every TX packet stays aligned to USB ISOC frame boundaries.
	 */
	if (esco_tx_pkt_len < BTHFPD_CVSD_MIN_TX_BYTES ||
	    esco_tx_pkt_len >= BTHFPD_CVSD_ALT2_TX_BYTES)
		return (BTHFPD_CVSD_ALT2_TX_BYTES);
	return ((size_t)(esco_tx_pkt_len & ~1U));
}

long
bthfpd_cvsd_interval_ns(size_t tx_bytes)
{
	size_t tx_samples = tx_bytes / sizeof(int16_t);

	return ((long)(tx_samples * 1000000000ULL / 8000ULL));
}
