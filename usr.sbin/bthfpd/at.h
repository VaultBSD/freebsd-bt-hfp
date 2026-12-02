/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_AT_H_
#define _BTHFPD_AT_H_

#include <stdbool.h>
#include <stddef.h>

#include "bthfpd.h"

struct bthfpd_at_reply {
	char	buf[1024];
	size_t	len;
	bool	request_bcs;
	int	bcs_codec;
	bool	bcs_accepted;
	bool	start_sco_direct;
};

void	bthfpd_at_init(struct bthfpd_state *st, int profile);
int	bthfpd_at_process_line(struct bthfpd_state *st, const char *line,
	    struct bthfpd_at_reply *rep);
int	bthfpd_at_format_bcs(char *buf, size_t cap, int codec);
int	bthfpd_at_format_vgs(char *buf, size_t cap, int gain);
int	bthfpd_at_format_vgm(char *buf, size_t cap, int gain);

#endif /* !_BTHFPD_AT_H_ */
