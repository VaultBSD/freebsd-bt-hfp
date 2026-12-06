/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/types.h>
#include <assert.h>
#define L2CAP_SOCKET_CHECKED 1
#include <bluetooth.h>
#include <sdp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bthfpd.h"

static void
make_attr(sdp_attr_t *a, uint16_t attr, const uint8_t *data, uint32_t len)
{
	a->flags = SDP_ATTR_OK;
	a->attr = attr;
	a->vlen = len;
	a->value = (uint8_t *)(uintptr_t)data;
}

static size_t
build_proto_rfcomm(uint8_t *out, uint8_t ch)
{
	/* SEQ8(12): SEQ8(3){UUID16(L2CAP)}, SEQ8(5){UUID16(RFCOMM), UINT8(ch)} */
	uint8_t raw[] = {
		SDP_DATA_SEQ8, 12,
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x01, 0x00,
		SDP_DATA_SEQ8, 5, SDP_DATA_UUID16, 0x00, 0x03,
		    SDP_DATA_UINT8, ch,
	};
	memcpy(out, raw, sizeof(raw));
	return (sizeof(raw));
}

static size_t
build_profile_list_uuid16(uint8_t *out, uint16_t uuid, uint16_t ver)
{
	uint8_t raw[] = {
		SDP_DATA_SEQ8, 8,
		SDP_DATA_SEQ8, 6,
		SDP_DATA_UUID16, (uint8_t)(uuid >> 8), (uint8_t)(uuid & 0xff),
		0x09, (uint8_t)(ver >> 8), (uint8_t)(ver & 0xff),
	};
	memcpy(out, raw, sizeof(raw));
	return (sizeof(raw));
}

#ifndef __FreeBSD__
static int g_mock_sdp_dummy;
static int g_mock_open_fail;
static int g_mock_err_ret;
static int g_mock_search_fail;
static uint8_t g_proto_ag[32], g_proto_hf[32], g_proto_hsp[32];
static uint8_t g_prof_hfp[32];

void *
sdp_open(bdaddr_t const *l, bdaddr_t const *r)
{
	(void)l;
	(void)r;
	if (g_mock_open_fail)
		return (NULL);
	return (&g_mock_sdp_dummy);
}

int32_t
sdp_error(void *xs)
{
	(void)xs;
	return (g_mock_err_ret);
}

int32_t
sdp_close(void *xs)
{
	(void)xs;
	return (0);
}

int32_t
sdp_search(void *xs, uint32_t plen, uint16_t const *pp,
    uint32_t alen, uint32_t const *ap, uint32_t vlen, sdp_attr_t *vp)
{
	static const uint8_t sc_ag[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1F
	};
	static const uint8_t sc_hf[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1E
	};
	static const uint8_t sc_hsp[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x08
	};
	size_t n;

	(void)xs;
	if (g_mock_search_fail)
		return (-1);
	assert(plen == 1);
	assert(alen == 3);
	assert(ap[0] == SDP_ATTR_RANGE(SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    SDP_ATTR_SERVICE_CLASS_ID_LIST));
	assert(ap[1] == SDP_ATTR_RANGE(SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST));
	assert(ap[2] == SDP_ATTR_RANGE(
	    SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
	    SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST));
	assert(vlen == 16 * 3);

	if (pp[0] == SDP_SERVICE_CLASS_HANDSFREE) {
		n = build_proto_rfcomm(g_proto_ag, 13);
		make_attr(&vp[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    sc_ag, sizeof(sc_ag));
		make_attr(&vp[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
		    g_proto_ag, (uint32_t)n);
		n = build_profile_list_uuid16(g_prof_hfp, 0x111E, 0x0109);
		make_attr(&vp[2], SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
		    g_prof_hfp, (uint32_t)n);

		n = build_proto_rfcomm(g_proto_hf, 7);
		make_attr(&vp[3], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    sc_hf, sizeof(sc_hf));
		make_attr(&vp[4], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
		    g_proto_hf, (uint32_t)n);
		n = build_profile_list_uuid16(g_prof_hfp, 0x111E, 0x0109);
		make_attr(&vp[5], SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
		    g_prof_hfp, (uint32_t)n);
		return (0);
	}

	if (pp[0] == SDP_SERVICE_CLASS_HEADSET) {
		n = build_proto_rfcomm(g_proto_hsp, 4);
		make_attr(&vp[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    sc_hsp, sizeof(sc_hsp));
		make_attr(&vp[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
		    g_proto_hsp, (uint32_t)n);
		return (0);
	}

	return (-1);
}
#endif

static void
test_dual_role_prefers_matching_service_class(void)
{
	uint8_t proto_ag[32], proto_hf[32], prof_hfp[32];
	size_t proto_ag_len = build_proto_rfcomm(proto_ag, 13);
	size_t proto_hf_len = build_proto_rfcomm(proto_hf, 7);
	size_t prof_len = build_profile_list_uuid16(prof_hfp, 0x111E, 0x0109);
	static const uint8_t sc_ag[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1F
	};
	static const uint8_t sc_hf[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1E
	};
	sdp_attr_t vals[8];

	memset(vals, 0, sizeof(vals));
	for (size_t i = 0; i < 8; i++)
		vals[i].flags = SDP_ATTR_INVALID;

	/* Record 0: HFP AG (0x111F) ch=13, profile list mentions 0x111E */
	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_ag, sizeof(sc_ag));
	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_ag, (uint32_t)proto_ag_len);
	make_attr(&vals[2], SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
	    prof_hfp, (uint32_t)prof_len);

	/* Record 1: HFP HF (0x111E) ch=7 */
	make_attr(&vals[3], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_hf, sizeof(sc_hf));
	make_attr(&vals[4], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_hf, (uint32_t)proto_hf_len);
	make_attr(&vals[5], SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
	    prof_hfp, (uint32_t)prof_len);

	assert(bthfpd_sdp_select_channel(vals, 8,
	    SDP_SERVICE_CLASS_HANDSFREE) == 7);
	assert(bthfpd_sdp_select_channel(vals, 8,
	    SDP_SERVICE_CLASS_HANDSFREE_AUDIO_GATEWAY) == 13);
}

static void
test_ag_only_does_not_fallback_to_wrong_record(void)
{
	uint8_t proto_ag[32], prof_hfp[32];
	size_t proto_ag_len = build_proto_rfcomm(proto_ag, 13);
	size_t prof_len = build_profile_list_uuid16(prof_hfp, 0x111E, 0x0109);
	static const uint8_t sc_ag[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1F
	};
	sdp_attr_t vals[3];

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_ag, sizeof(sc_ag));
	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_ag, (uint32_t)proto_ag_len);
	make_attr(&vals[2], SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST,
	    prof_hfp, (uint32_t)prof_len);

	assert(bthfpd_sdp_select_channel(vals, 3,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);
}

static void
test_uuid32_and_uuid128_and_seq16(void)
{
	uint8_t proto[32];
	size_t proto_len = build_proto_rfcomm(proto, 7);
	static const uint8_t sc_uuid32_match[] = {
		SDP_DATA_SEQ8, 5,
		SDP_DATA_UUID32, 0x00, 0x00, 0x11, 0x1E
	};
	static const uint8_t sc_uuid32_bad_hi[] = {
		SDP_DATA_SEQ8, 5,
		SDP_DATA_UUID32, 0x12, 0x34, 0x11, 0x1E
	};
	static const uint8_t sc_uuid128_match[] = {
		SDP_DATA_SEQ16, 0x00, 17,
		SDP_DATA_UUID128,
		0x00, 0x00, 0x11, 0x1E,
		0x00, 0x00, 0x10, 0x00,
		0x80, 0x00, 0x00, 0x80,
		0x5f, 0x9b, 0x34, 0xfb
	};
	static const uint8_t sc_uuid128_bad_tail[] = {
		SDP_DATA_SEQ8, 17,
		SDP_DATA_UUID128,
		0x00, 0x00, 0x11, 0x1E,
		0x00, 0x00, 0x10, 0x00,
		0x80, 0x00, 0x00, 0x80,
		0x5f, 0x9b, 0x34, 0xfc
	};
	static const uint8_t sc_multi_uuid[] = {
		SDP_DATA_SEQ8, 22,
		SDP_DATA_UUID32, 0x00, 0x00, 0x12, 0x03,
		SDP_DATA_UUID128,
		0x00, 0x00, 0x11, 0x1E,
		0x00, 0x00, 0x10, 0x00,
		0x80, 0x00, 0x00, 0x80,
		0x5f, 0x9b, 0x34, 0xfb
	};
	sdp_attr_t vals[2];

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto, (uint32_t)proto_len);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_uuid32_match, sizeof(sc_uuid32_match));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == 7);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_uuid32_bad_hi, sizeof(sc_uuid32_bad_hi));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_uuid128_match, sizeof(sc_uuid128_match));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == 7);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_uuid128_bad_tail, sizeof(sc_uuid128_bad_tail));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_multi_uuid, sizeof(sc_multi_uuid));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == 7);
}

static void
test_fallback_and_record_boundaries(void)
{
	uint8_t proto9[32], proto13[32];
	size_t proto9_len = build_proto_rfcomm(proto9, 9);
	size_t proto13_len = build_proto_rfcomm(proto13, 13);
	static const uint8_t sc_hf[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1E
	};
	static const uint8_t sc_ag[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1F
	};
	sdp_attr_t vals[4];

	/* No ServiceClassIDList in any record -> fallback_ch allowed */
	make_attr(&vals[0], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto9, (uint32_t)proto9_len);
	assert(bthfpd_sdp_select_channel(vals, 1,
	    SDP_SERVICE_CLASS_HANDSFREE) == 9);

	/* Record 0 lacks ServiceClassIDList, Record 1 has non-matching -> -1 */
	make_attr(&vals[0], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto9, (uint32_t)proto9_len);
	make_attr(&vals[1], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_ag, sizeof(sc_ag));
	make_attr(&vals[2], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto13, (uint32_t)proto13_len);
	assert(bthfpd_sdp_select_channel(vals, 3,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	/* Record 0 matches without proto, Record 1 has non-matching -> -1 */
	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_hf, sizeof(sc_hf));
	make_attr(&vals[1], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_ag, sizeof(sc_ag));
	make_attr(&vals[2], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto13, (uint32_t)proto13_len);
	assert(bthfpd_sdp_select_channel(vals, 3,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);
}

static void
test_bounds_and_malformed_inputs(void)
{
	uint8_t proto7[32];
	size_t proto7_len = build_proto_rfcomm(proto7, 7);
	static const uint8_t trunc_hdr[] = { SDP_DATA_SEQ16, 0x00 };
	static const uint8_t overlong_seq[] = {
		SDP_DATA_SEQ8, 10, SDP_DATA_UUID16, 0x11, 0x1E
	};
	static const uint8_t trunc_uuid16[] = {
		SDP_DATA_SEQ8, 2, SDP_DATA_UUID16, 0x11
	};
	static const uint8_t trunc_uuid32[] = {
		SDP_DATA_SEQ8, 4, SDP_DATA_UUID32, 0x00, 0x00, 0x11
	};
	static const uint8_t trunc_uuid128[] = {
		SDP_DATA_SEQ8, 5, SDP_DATA_UUID128, 0x00, 0x00, 0x11, 0x1E
	};
	sdp_attr_t vals[2];

	assert(bthfpd_sdp_select_channel(NULL, 0,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto7, (uint32_t)proto7_len);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    trunc_hdr, sizeof(trunc_hdr));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    overlong_seq, sizeof(overlong_seq));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    trunc_uuid16, sizeof(trunc_uuid16));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    trunc_uuid32, sizeof(trunc_uuid32));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    trunc_uuid128, sizeof(trunc_uuid128));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	vals[0].flags = SDP_ATTR_TRUNCATED;
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	/* ServiceClassIDList: vlen < 2, non-SEQ outer tag, non-UUID inner tag */
	{
		static const uint8_t short_sc[] = { SDP_DATA_SEQ8 };
		static const uint8_t non_seq_sc[] = { SDP_DATA_UINT8, 0x01 };
		static const uint8_t non_uuid_sc[] = {
			SDP_DATA_SEQ8, 2, SDP_DATA_UINT8, 0x01
		};

		make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    short_sc, sizeof(short_sc));
		assert(bthfpd_sdp_select_channel(vals, 2,
		    SDP_SERVICE_CLASS_HANDSFREE) == -1);

		make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    non_seq_sc, sizeof(non_seq_sc));
		assert(bthfpd_sdp_select_channel(vals, 2,
		    SDP_SERVICE_CLASS_HANDSFREE) == -1);

		make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
		    non_uuid_sc, sizeof(non_uuid_sc));
		assert(bthfpd_sdp_select_channel(vals, 2,
		    SDP_SERVICE_CLASS_HANDSFREE) == -1);
	}
}

static void
test_proto_variants_and_invalid_slots(void)
{
	static const uint8_t sc_hf[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x11, 0x1E
	};
	static const uint8_t proto_seq16[] = {
		SDP_DATA_SEQ16, 0x00, 14,
		SDP_DATA_SEQ16, 0x00, 3, SDP_DATA_UUID16, 0x01, 0x00,
		SDP_DATA_SEQ16, 0x00, 5, SDP_DATA_UUID16, 0x00, 0x03,
		    SDP_DATA_UINT8, 11
	};
	static const uint8_t proto_alt8_valid[] = {
		SDP_DATA_ALT8, 14,
		SDP_DATA_SEQ8, 12,
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x01, 0x00,
		SDP_DATA_SEQ8, 5, SDP_DATA_UUID16, 0x00, 0x03,
		    SDP_DATA_UINT8, 12
	};
	static const uint8_t proto_alt8_overlong[] = {
		SDP_DATA_ALT8, 20,
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x01, 0x00
	};
	static const uint8_t proto_alt8_nonseq[] = {
		SDP_DATA_ALT8, 2, SDP_DATA_UINT8, 0x01
	};
	static const uint8_t proto_short[] = { SDP_DATA_SEQ8 };
	static const uint8_t proto_seq16_trunc[] = { SDP_DATA_SEQ16, 0x00 };
	static const uint8_t proto_overlong[] = {
		SDP_DATA_SEQ8, 20, SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x01, 0x00
	};
	static const uint8_t proto_nonseq_outer[] = { SDP_DATA_UINT8, 0x01 };
	static const uint8_t proto_nonseq_inner[] = {
		SDP_DATA_SEQ8, 2, SDP_DATA_UINT8, 0x01
	};
	static const uint8_t proto_inner_trunc[] = {
		SDP_DATA_SEQ8, 1, SDP_DATA_SEQ8
	};
	static const uint8_t proto_inner_seq16_trunc[] = {
		SDP_DATA_SEQ8, 2, SDP_DATA_SEQ16, 0x00
	};
	static const uint8_t proto_inner_overlong[] = {
		SDP_DATA_SEQ8, 3, SDP_DATA_SEQ8, 10, 0x00
	};
	static const uint8_t proto_l2cap_only[] = {
		SDP_DATA_SEQ8, 5,
		SDP_DATA_SEQ8, 3, SDP_DATA_UUID16, 0x01, 0x00
	};
	sdp_attr_t vals[3];

	/* SDP_ATTR_INVALID slot before a valid matching record */
	memset(vals, 0, sizeof(vals));
	vals[0].flags = SDP_ATTR_INVALID;
	make_attr(&vals[1], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_hf, sizeof(sc_hf));
	make_attr(&vals[2], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_seq16, sizeof(proto_seq16));
	assert(bthfpd_sdp_select_channel(vals, 3,
	    SDP_SERVICE_CLASS_HANDSFREE) == 11);

	/* Valid ALT8 wrapping SEQ8 RFCOMM */
	make_attr(&vals[0], SDP_ATTR_SERVICE_CLASS_ID_LIST,
	    sc_hf, sizeof(sc_hf));
	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_alt8_valid, sizeof(proto_alt8_valid));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == 12);

	/* Invalid / non-RFCOMM ProtocolDescriptorList encodings -> -1 */
	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_alt8_overlong, sizeof(proto_alt8_overlong));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_alt8_nonseq, sizeof(proto_alt8_nonseq));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_short, sizeof(proto_short));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_seq16_trunc, sizeof(proto_seq16_trunc));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_overlong, sizeof(proto_overlong));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_nonseq_outer, sizeof(proto_nonseq_outer));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_nonseq_inner, sizeof(proto_nonseq_inner));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_inner_trunc, sizeof(proto_inner_trunc));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_inner_seq16_trunc, sizeof(proto_inner_seq16_trunc));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_inner_overlong, sizeof(proto_inner_overlong));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);

	make_attr(&vals[1], SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST,
	    proto_l2cap_only, sizeof(proto_l2cap_only));
	assert(bthfpd_sdp_select_channel(vals, 2,
	    SDP_SERVICE_CLASS_HANDSFREE) == -1);
}

int
main(void)
{
	test_dual_role_prefers_matching_service_class();
	test_ag_only_does_not_fallback_to_wrong_record();
	test_uuid32_and_uuid128_and_seq16();
	test_fallback_and_record_boundaries();
	test_bounds_and_malformed_inputs();
	test_proto_variants_and_invalid_slots();

#ifndef __FreeBSD__
	{
		bdaddr_t local = {{ 0 }};
		bdaddr_t remote = {{ 1, 2, 3, 4, 5, 6 }};
		uint8_t hfp_ch = 0, hsp_ch = 0;

		assert(bthfpd_sdp_discover(&local, &remote,
		    &hfp_ch, &hsp_ch) == 0);
		assert(hfp_ch == 7);
		assert(hsp_ch == 4);

		g_mock_open_fail = 1;
		assert(bthfpd_sdp_discover(&local, &remote,
		    &hfp_ch, &hsp_ch) == -1);
		g_mock_open_fail = 0;

		g_mock_err_ret = 1;
		assert(bthfpd_sdp_discover(&local, &remote,
		    &hfp_ch, &hsp_ch) == -1);
		g_mock_err_ret = 0;

		g_mock_search_fail = 1;
		assert(bthfpd_sdp_discover(&local, &remote,
		    &hfp_ch, &hsp_ch) == -1);
		g_mock_search_fail = 0;
	}
#endif

	puts("test_sdp: PASS");
	return (0);
}
