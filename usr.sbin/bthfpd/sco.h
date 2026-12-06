/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_SCO_H_
#define _BTHFPD_SCO_H_

#include <stddef.h>
#include <stdint.h>

size_t	bthfpd_cvsd_tx_bytes(uint16_t esco_tx_pkt_len);
long	bthfpd_cvsd_interval_ns(size_t tx_bytes);

#endif /* !_BTHFPD_SCO_H_ */
