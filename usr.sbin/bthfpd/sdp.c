/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/types.h>
#include <netinet/in.h>

#define L2CAP_SOCKET_CHECKED 1
#include <bluetooth.h>
#include <errno.h>
#include <sdp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "bthfpd.h"

#define SDP_NRECS	16
#define SDP_NATTRS	4
#define SDP_BSIZE	256

static int
parse_rfcomm_channel_from_proto(const uint8_t *start, const uint8_t *end)
{
	const uint8_t *p = start;
	uint32_t type, len;

	if (end - p < 2)
		return (-1);

	SDP_GET8(type, p);
	switch (type) {
	case SDP_DATA_SEQ8:
		SDP_GET8(len, p);
		break;
	case SDP_DATA_SEQ16:
		if (end - p < 2)
			return (-1);
		SDP_GET16(len, p);
		break;
	case SDP_DATA_ALT8:
		SDP_GET8(len, p);
		if (p < end && (*p == SDP_DATA_SEQ8 || *p == SDP_DATA_SEQ16))
			return (parse_rfcomm_channel_from_proto(p, end));
		break;
	default:
		return (-1);
	}
	if ((size_t)(end - p) < len)
		return (-1);
	end = p + len;

	while (p < end) {
		uint32_t seq_type, seq_len;
		const uint8_t *seq_end;

		if (end - p < 2)
			break;
		SDP_GET8(seq_type, p);
		if (seq_type == SDP_DATA_SEQ8) {
			SDP_GET8(seq_len, p);
		} else if (seq_type == SDP_DATA_SEQ16) {
			if (end - p < 2)
				break;
			SDP_GET16(seq_len, p);
		} else {
			break;
		}
		if ((size_t)(end - p) < seq_len)
			break;
		seq_end = p + seq_len;

		if (seq_end - p >= 3) {
			uint8_t u_type;
			uint16_t uuid16 = 0;

			SDP_GET8(u_type, p);
			if (u_type == SDP_DATA_UUID16 && seq_end - p >= 2) {
				SDP_GET16(uuid16, p);
				if (uuid16 == SDP_UUID_PROTOCOL_RFCOMM &&
				    seq_end - p >= 2) {
					uint8_t p_type, ch;

					SDP_GET8(p_type, p);
					if (p_type == SDP_DATA_UINT8) {
						SDP_GET8(ch, p);
						return ((int)ch);
					}
				}
			}
		}
		p = seq_end;
	}
	return (-1);
}

static int
find_service_channel(void *ss, uint16_t service_uuid)
{
	static uint32_t attrs[2] = {
		SDP_ATTR_RANGE(SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
		    SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST),
		SDP_ATTR_RANGE(SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
		    SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST),
	};
	uint8_t buf[SDP_NRECS * 2][SDP_BSIZE];
	sdp_attr_t values[SDP_NRECS * 2];
	uint32_t i;
	int err;

	memset(buf, 0, sizeof(buf));
	for (i = 0; i < (uint32_t)(SDP_NRECS * 2); i++) {
		values[i].flags = SDP_ATTR_INVALID;
		values[i].attr = 0;
		values[i].vlen = SDP_BSIZE;
		values[i].value = buf[i];
	}

	err = sdp_search(ss, 1, &service_uuid, 2, attrs,
	    SDP_NRECS * 2, values);
	if (err != 0)
		return (-1);

	for (i = 0; i < (uint32_t)(SDP_NRECS * 2); i++) {
		if (values[i].flags == SDP_ATTR_OK &&
		    values[i].attr == SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST) {
			int ch = parse_rfcomm_channel_from_proto(
			    values[i].value,
			    values[i].value + values[i].vlen);
			if (ch > 0 && ch <= 30)
				return (ch);
		}
	}
	return (-1);
}

int
bthfpd_sdp_discover(const bdaddr_t *local, const bdaddr_t *remote,
    uint8_t *hfp_chan, uint8_t *hsp_chan)
{
	void *ss;
	int ch;

	*hfp_chan = 0;
	*hsp_chan = 0;

	ss = sdp_open(local, remote);
	if (ss == NULL)
		return (-1);
	if (sdp_error(ss) != 0) {
		sdp_close(ss);
		return (-1);
	}

	ch = find_service_channel(ss, SDP_SERVICE_CLASS_HANDSFREE);
	if (ch > 0)
		*hfp_chan = (uint8_t)ch;

	ch = find_service_channel(ss, SDP_SERVICE_CLASS_HEADSET);
	if (ch > 0)
		*hsp_chan = (uint8_t)ch;

	sdp_close(ss);
	return ((*hfp_chan != 0 || *hsp_chan != 0) ? 0 : -1);
}
