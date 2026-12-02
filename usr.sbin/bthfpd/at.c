/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "at.h"

#define AG_FEAT_ECNR		(1U << 1)
#define AG_FEAT_REJECT_CALL	(1U << 5)
#define AG_FEAT_ENH_CALL_STATUS	(1U << 6)
#define AG_FEAT_EXT_ERR		(1U << 8)
#define AG_FEAT_CODEC_NEG	(1U << 9)

#define HF_FEAT_CODEC_NEG	(1U << 7)

static void
reply_append(struct bthfpd_at_reply *rep, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (rep->len >= sizeof(rep->buf))
		return;
	va_start(ap, fmt);
	n = vsnprintf(rep->buf + rep->len, sizeof(rep->buf) - rep->len,
	    fmt, ap);
	va_end(ap);
	if (n > 0) {
		size_t add = (size_t)n;
		if (add >= sizeof(rep->buf) - rep->len)
			rep->len = sizeof(rep->buf) - 1;
		else
			rep->len += add;
	}
}

void
bthfpd_at_init(struct bthfpd_state *st, int profile)
{

	st->active_profile = profile;
	st->hf_features = 0;
	st->hf_supports_msbc = false;
	st->codec_neg_enabled = (profile == BTHFPD_PROFILE_HFP &&
	    st->cfg.codec_pref != BTHFPD_CODEC_CVSD);
	st->active_codec = HFP_CODEC_CVSD;
	st->bcs_pending = 0;
	st->bcs_confirmed = 0;
	st->slc_ready = (profile == BTHFPD_PROFILE_HSP);
	st->ag_vgs = 12;
	st->ag_vgm = 12;
	st->battery_pct = -1;
}

static bool
bac_has_codec(const char *arg, int target)
{
	const char *p = arg;

	while (*p != '\0') {
		char *endp;
		long val;

		while (*p == ',' || isspace((unsigned char)*p))
			p++;
		if (*p == '\0')
			break;
		val = strtol(p, &endp, 10);
		if (endp == p)
			break;
		if (val == target)
			return (true);
		p = endp;
	}
	return (false);
}

static void
handle_iphone_accev(struct bthfpd_state *st, const char *arg)
{
	const char *p = arg;
	char *endp;
	long count, i;

	count = strtol(p, &endp, 10);
	if (endp == p || count <= 0)
		return;
	p = endp;
	for (i = 0; i < count && *p != '\0'; i++) {
		long key, val;

		if (*p == ',')
			p++;
		key = strtol(p, &endp, 10);
		if (endp == p || *endp != ',')
			break;
		p = endp + 1;
		val = strtol(p, &endp, 10);
		if (endp == p)
			break;
		p = endp;
		if (key == 1 && val >= 0 && val <= 9)
			st->battery_pct = (int)(val + 1) * 10;
	}
}

int
bthfpd_at_process_line(struct bthfpd_state *st, const char *raw,
    struct bthfpd_at_reply *rep)
{
	char line[256];
	size_t len;

	memset(rep, 0, sizeof(*rep));
	strlcpy(line, raw, sizeof(line));
	len = strlen(line);
	while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' ||
	    line[len - 1] == ' ')) {
		line[--len] = '\0';
	}
	if (len == 0)
		return (0);

	if (strncmp(line, "AT+BRSF=", 8) == 0) {
		uint32_t ag_feat = AG_FEAT_ECNR | AG_FEAT_REJECT_CALL |
		    AG_FEAT_ENH_CALL_STATUS | AG_FEAT_EXT_ERR;

		st->hf_features = (uint32_t)strtoul(line + 8, NULL, 10);
		if (st->codec_neg_enabled &&
		    (st->hf_features & HF_FEAT_CODEC_NEG) != 0) {
			ag_feat |= AG_FEAT_CODEC_NEG;
		} else {
			st->codec_neg_enabled = false;
		}
		reply_append(rep, "\r\n+BRSF: %u\r\n\r\nOK\r\n", ag_feat);
	} else if (strncmp(line, "AT+BAC=", 7) == 0) {
		st->hf_supports_msbc = bac_has_codec(line + 7, HFP_CODEC_MSBC);
		reply_append(rep, "\r\nOK\r\n");
	} else if (strcmp(line, "AT+CIND=?") == 0) {
		reply_append(rep,
		    "\r\n+CIND: (\"service\",(0,1)),(\"call\",(0,1)),"
		    "(\"callsetup\",(0-3)),(\"callheld\",(0-2)),"
		    "(\"signal\",(0-5)),(\"roam\",(0,1)),"
		    "(\"battchg\",(0-5))\r\n\r\nOK\r\n");
	} else if (strcmp(line, "AT+CIND?") == 0) {
		reply_append(rep, "\r\n+CIND: 1,%d,0,0,5,0,5\r\n\r\nOK\r\n",
		    st->sco_want ? 1 : 0);
	} else if (strncmp(line, "AT+CMER=", 8) == 0) {
		st->slc_ready = true;
		reply_append(rep, "\r\nOK\r\n");
	} else if (strcmp(line, "AT+CHLD=?") == 0) {
		reply_append(rep, "\r\n+CHLD: (0,1,2)\r\n\r\nOK\r\n");
	} else if (strncmp(line, "AT+BIA=", 7) == 0 ||
	    strncmp(line, "AT+NREC=", 8) == 0 ||
	    strncmp(line, "AT+CCWA=", 8) == 0 ||
	    strncmp(line, "AT+CLIP=", 8) == 0 ||
	    strncmp(line, "AT+CMEE=", 8) == 0 ||
	    strncmp(line, "AT+COPS=", 8) == 0 ||
	    strncmp(line, "AT+XEVENT=", 10) == 0) {
		reply_append(rep, "\r\nOK\r\n");
	} else if (strcmp(line, "AT+COPS?") == 0) {
		reply_append(rep, "\r\n+COPS: 0,0,\"FreeBSD\"\r\n\r\nOK\r\n");
	} else if (strcmp(line, "AT+CLCC") == 0 ||
	    strcmp(line, "AT+CNUM") == 0) {
		reply_append(rep, "\r\nOK\r\n");
	} else if (strncmp(line, "AT+XAPL=", 8) == 0) {
		reply_append(rep, "\r\n+XAPL=iPhone,7\r\n\r\nOK\r\n");
	} else if (strncmp(line, "AT+IPHONEACCEV=", 15) == 0) {
		handle_iphone_accev(st, line + 15);
		reply_append(rep, "\r\nOK\r\n");
	} else if (strncmp(line, "AT+VGS=", 7) == 0) {
		long v = strtol(line + 7, NULL, 10);
		if (v >= 0 && v <= 15)
			st->ag_vgs = (int)v;
		reply_append(rep, "\r\nOK\r\n");
	} else if (strncmp(line, "AT+VGM=", 7) == 0) {
		long v = strtol(line + 7, NULL, 10);
		if (v >= 0 && v <= 15)
			st->ag_vgm = (int)v;
		reply_append(rep, "\r\nOK\r\n");
	} else if (strcmp(line, "AT+BCC") == 0) {
		int codec = (st->codec_neg_enabled && st->hf_supports_msbc &&
		    st->cfg.codec_pref != BTHFPD_CODEC_CVSD) ?
		    HFP_CODEC_MSBC : HFP_CODEC_CVSD;

		reply_append(rep, "\r\nOK\r\n");
		if (st->codec_neg_enabled) {
			st->bcs_pending = codec;
			rep->request_bcs = true;
			rep->bcs_codec = codec;
		} else {
			st->active_codec = HFP_CODEC_CVSD;
			rep->start_sco_direct = true;
		}
	} else if (strncmp(line, "AT+BCS=", 7) == 0) {
		long c = strtol(line + 7, NULL, 10);

		if (c == HFP_CODEC_CVSD ||
		    (c == HFP_CODEC_MSBC && st->hf_supports_msbc)) {
			st->active_codec = (int)c;
			st->bcs_confirmed = (int)c;
			st->bcs_pending = 0;
			rep->bcs_accepted = true;
			rep->bcs_codec = (int)c;
			reply_append(rep, "\r\nOK\r\n");
		} else {
			reply_append(rep, "\r\nERROR\r\n");
		}
	} else if (strncmp(line, "AT+CKPD=", 8) == 0) {
		st->slc_ready = true;
		st->active_codec = HFP_CODEC_CVSD;
		rep->start_sco_direct = true;
		reply_append(rep, "\r\nOK\r\n");
	} else if (strcmp(line, "AT+CHUP") == 0 || strcmp(line, "ATA") == 0) {
		reply_append(rep, "\r\nOK\r\n");
	} else {
		reply_append(rep, "\r\nOK\r\n");
	}

	return (0);
}

int
bthfpd_at_format_bcs(char *buf, size_t cap, int codec)
{

	return (snprintf(buf, cap, "\r\n+BCS: %d\r\n", codec));
}

int
bthfpd_at_format_vgs(char *buf, size_t cap, int gain)
{

	if (gain < 0)
		gain = 0;
	else if (gain > 15)
		gain = 15;
	return (snprintf(buf, cap, "\r\n+VGS: %d\r\n", gain));
}

int
bthfpd_at_format_vgm(char *buf, size_t cap, int gain)
{

	if (gain < 0)
		gain = 0;
	else if (gain > 15)
		gain = 15;
	return (snprintf(buf, cap, "\r\n+VGM: %d\r\n", gain));
}
