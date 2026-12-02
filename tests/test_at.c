/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "at.h"

int
main(void)
{
	struct bthfpd_state st;
	struct bthfpd_at_reply rep;
	char buf[64];

	/* 1. HFP 1.7 AirPods Pro 2 mSBC handshake */
	memset(&st, 0, sizeof(st));
	st.cfg.profile_mode = BTHFPD_PROFILE_HFP;
	st.cfg.codec_pref = BTHFPD_CODEC_AUTO;
	bthfpd_at_init(&st, BTHFPD_PROFILE_HFP);
	assert(!st.slc_ready);

	assert(bthfpd_at_process_line(&st, "AT+BRSF=1023\r", &rep) == 0);
	assert(strstr(rep.buf, "+BRSF:") != NULL);
	assert(strstr(rep.buf, "OK") != NULL);
	assert(st.codec_neg_enabled);

	assert(bthfpd_at_process_line(&st, "AT+BAC=1,2\r", &rep) == 0);
	assert(st.hf_supports_msbc);

	assert(bthfpd_at_process_line(&st, "AT+CIND=?\r", &rep) == 0);
	assert(strstr(rep.buf, "+CIND:") != NULL);

	assert(bthfpd_at_process_line(&st, "AT+CIND?\r", &rep) == 0);
	assert(strstr(rep.buf, "+CIND: 1,0,0,0,5,0,5") != NULL);

	assert(bthfpd_at_process_line(&st, "AT+CMER=3,0,0,1\r", &rep) == 0);
	assert(st.slc_ready);

	assert(bthfpd_at_process_line(&st, "AT+CHLD=?\r", &rep) == 0);
	assert(strstr(rep.buf, "+CHLD:") != NULL);

	assert(bthfpd_at_process_line(&st, "AT+XAPL=05AC-2014-0100,10\r",
	    &rep) == 0);
	assert(strstr(rep.buf, "+XAPL=iPhone,7") != NULL);

	assert(bthfpd_at_process_line(&st, "AT+IPHONEACCEV=2,1,8,2,0\r",
	    &rep) == 0);
	assert(st.battery_pct == 90);

	assert(bthfpd_at_process_line(&st, "AT+VGS=14\r", &rep) == 0);
	assert(st.ag_vgs == 14);
	assert(bthfpd_at_process_line(&st, "AT+VGM=9\r", &rep) == 0);
	assert(st.ag_vgm == 9);

	assert(bthfpd_at_process_line(&st, "AT+BCC\r", &rep) == 0);
	assert(rep.request_bcs);
	assert(rep.bcs_codec == HFP_CODEC_MSBC);

	assert(bthfpd_at_process_line(&st, "AT+BCS=2\r", &rep) == 0);
	assert(rep.bcs_accepted);
	assert(st.active_codec == HFP_CODEC_MSBC);

	/* 2. Forced CVSD fallback */
	memset(&st, 0, sizeof(st));
	st.cfg.profile_mode = BTHFPD_PROFILE_HFP;
	st.cfg.codec_pref = BTHFPD_CODEC_CVSD;
	bthfpd_at_init(&st, BTHFPD_PROFILE_HFP);
	assert(bthfpd_at_process_line(&st, "AT+BRSF=895\r", &rep) == 0);
	assert(!st.codec_neg_enabled);
	assert(bthfpd_at_process_line(&st, "AT+BCC\r", &rep) == 0);
	assert(rep.start_sco_direct);
	assert(st.active_codec == HFP_CODEC_CVSD);

	/* 3. HSP profile */
	memset(&st, 0, sizeof(st));
	bthfpd_at_init(&st, BTHFPD_PROFILE_HSP);
	assert(st.slc_ready);
	assert(bthfpd_at_process_line(&st, "AT+CKPD=200\r", &rep) == 0);
	assert(rep.start_sco_direct);

	assert(bthfpd_at_format_bcs(buf, sizeof(buf), HFP_CODEC_MSBC) > 0);
	assert(bthfpd_at_format_vgs(buf, sizeof(buf), 99) > 0);
	assert(bthfpd_at_format_vgm(buf, sizeof(buf), -1) > 0);

	puts("test_at: PASS");
	return (0);
}
