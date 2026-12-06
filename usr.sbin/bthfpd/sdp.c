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
#define SDP_NATTRS	3
#define SDP_BSIZE	256

static bool
service_class_list_contains(const uint8_t *start, const uint8_t *end,
    uint16_t want_uuid)
{
	static const uint8_t bt_base_tail[12] = {
		0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
		0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb
	};
	const uint8_t *p = start;
	uint32_t type, len;

	if (start == NULL || end == NULL || end - p < 2)
		return (false);

	SDP_GET8(type, p);
	switch (type) {
	case SDP_DATA_SEQ8:
		SDP_GET8(len, p);
		break;
	case SDP_DATA_SEQ16:
		if (end - p < 2)
			return (false);
		SDP_GET16(len, p);
		break;
	default:
		return (false);
	}
	if ((size_t)(end - p) < len)
		return (false);
	end = p + len;

	while (p < end) {
		uint8_t u_type;

		SDP_GET8(u_type, p);
		switch (u_type) {
		case SDP_DATA_UUID16: {
			uint16_t u16;

			if (end - p < 2)
				return (false);
			SDP_GET16(u16, p);
			if (u16 == want_uuid)
				return (true);
			break;
		}
		case SDP_DATA_UUID32: {
			uint32_t u32;

			if (end - p < 4)
				return (false);
			SDP_GET32(u32, p);
			if (u32 == (uint32_t)want_uuid)
				return (true);
			break;
		}
		case SDP_DATA_UUID128:
			if (end - p < 16)
				return (false);
			if (p[0] == 0x00 && p[1] == 0x00 &&
			    p[2] == (uint8_t)(want_uuid >> 8) &&
			    p[3] == (uint8_t)(want_uuid & 0xff) &&
			    memcmp(p + 4, bt_base_tail,
			    sizeof(bt_base_tail)) == 0)
				return (true);
			p += 16;
			break;
		default:
			return (false);
		}
	}

	return (false);
}

static int
parse_rfcomm_channel_from_proto(const uint8_t *start, const uint8_t *end)
{
	const uint8_t *p = start;
	uint32_t type, len;

	if (start == NULL || end == NULL || end - p < 2)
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
		if ((size_t)(end - p) < len)
			return (-1);
		end = p + len;
		if (p < end && (*p == SDP_DATA_SEQ8 || *p == SDP_DATA_SEQ16))
			return (parse_rfcomm_channel_from_proto(p, end));
		return (-1);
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

int
bthfpd_sdp_select_channel(const sdp_attr_t *values, uint32_t nvalues,
    uint16_t service_uuid)
{
	bool saw_service_class = false;
	bool rec_matches = false;
	int fallback_ch = -1;
	uint32_t last_attr = 0;
	uint32_t i;

	if (values == NULL || nvalues == 0)
		return (-1);

	for (i = 0; i < nvalues; i++) {
		if (values[i].flags == SDP_ATTR_INVALID)
			continue;

		if (values[i].attr <= last_attr)
			rec_matches = false;
		last_attr = values[i].attr;

		if (values[i].attr == SDP_ATTR_SERVICE_CLASS_ID_LIST) {
			saw_service_class = true;
			if (values[i].flags == SDP_ATTR_OK &&
			    values[i].value != NULL) {
				rec_matches = service_class_list_contains(
				    values[i].value,
				    values[i].value + values[i].vlen,
				    service_uuid);
			} else {
				rec_matches = false;
			}
			continue;
		}

		if (values[i].attr == SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST &&
		    values[i].flags == SDP_ATTR_OK &&
		    values[i].value != NULL) {
			int ch = parse_rfcomm_channel_from_proto(
			    values[i].value,
			    values[i].value + values[i].vlen);

			if (ch > 0 && ch <= 30) {
				if (rec_matches)
					return (ch);
				if (fallback_ch < 0)
					fallback_ch = ch;
			}
		}
	}

	return (saw_service_class ? -1 : fallback_ch);
}

static int
find_service_channel(void *ss, uint16_t service_uuid)
{
	static uint32_t attrs[SDP_NATTRS] = {
		SDP_ATTR_RANGE(SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    SDP_ATTR_SERVICE_CLASS_ID_LIST),
		SDP_ATTR_RANGE(SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
		    SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST),
		SDP_ATTR_RANGE(SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
		    SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST),
	};
	uint8_t buf[SDP_NRECS * SDP_NATTRS][SDP_BSIZE];
	sdp_attr_t values[SDP_NRECS * SDP_NATTRS];
	uint32_t i;
	int err;

	memset(buf, 0, sizeof(buf));
	for (i = 0; i < (uint32_t)(SDP_NRECS * SDP_NATTRS); i++) {
		values[i].flags = SDP_ATTR_INVALID;
		values[i].attr = 0;
		values[i].vlen = SDP_BSIZE;
		values[i].value = buf[i];
	}

	err = sdp_search(ss, 1, &service_uuid, SDP_NATTRS, attrs,
	    SDP_NRECS * SDP_NATTRS, values);
	if (err != 0)
		return (-1);

	return (bthfpd_sdp_select_channel(values, SDP_NRECS * SDP_NATTRS,
	    service_uuid));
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
