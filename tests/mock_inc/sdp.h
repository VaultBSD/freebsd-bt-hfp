/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Host mock header for non-FreeBSD CI unit tests.
 */

#ifndef _MOCK_SDP_H_
#define _MOCK_SDP_H_

#include <stdint.h>

#include <bluetooth.h>

#define SDP_DATA_UINT8					0x08
#define SDP_DATA_UUID16					0x19
#define SDP_DATA_UUID32					0x1A
#define SDP_DATA_UUID128				0x1C
#define SDP_DATA_SEQ8					0x35
#define SDP_DATA_SEQ16					0x36
#define SDP_DATA_ALT8					0x3D

#define SDP_UUID_PROTOCOL_RFCOMM			0x0003

#define SDP_SERVICE_CLASS_HEADSET			0x1108
#define SDP_SERVICE_CLASS_HANDSFREE			0x111E
#define SDP_SERVICE_CLASS_HANDSFREE_AUDIO_GATEWAY	0x111F

#define SDP_ATTR_RANGE(lo, hi) \
	(uint32_t)(((uint32_t)(uint16_t)(lo) << 16) | ((uint16_t)(hi)))

#define SDP_ATTR_SERVICE_CLASS_ID_LIST			0x0001
#define SDP_ATTR_PROTOCOL_DESCRIPTOR_LIST		0x0004
#define SDP_ATTR_BLUETOOTH_PROFILE_DESCRIPTOR_LIST	0x0009

struct sdp_attr {
	uint16_t	 flags;
#define SDP_ATTR_OK		(0 << 0)
#define SDP_ATTR_INVALID	(1 << 0)
#define SDP_ATTR_TRUNCATED	(1 << 1)
	uint16_t	 attr;
	uint32_t	 vlen;
	uint8_t		*value;
};
typedef struct sdp_attr		sdp_attr_t;
typedef struct sdp_attr *	sdp_attr_p;

#define SDP_GET8(b, cp) do { \
	const uint8_t *t_cp = (const uint8_t *)(cp); \
	(b) = *t_cp; \
	(cp)++; \
} while (0)

#define SDP_GET16(s, cp) do { \
	const uint8_t *t_cp = (const uint8_t *)(cp); \
	(s) = (uint16_t)(((uint16_t)t_cp[0] << 8) | ((uint16_t)t_cp[1])); \
	(cp) += 2; \
} while (0)

#define SDP_GET32(l, cp) do { \
	const uint8_t *t_cp = (const uint8_t *)(cp); \
	(l) = ((uint32_t)t_cp[0] << 24) | \
	    ((uint32_t)t_cp[1] << 16) | \
	    ((uint32_t)t_cp[2] << 8) | \
	    ((uint32_t)t_cp[3]); \
	(cp) += 4; \
} while (0)

void	*sdp_open(bdaddr_t const *l, bdaddr_t const *r);
int32_t	 sdp_close(void *xs);
int32_t	 sdp_error(void *xs);
int32_t	 sdp_search(void *xs, uint32_t plen, uint16_t const *pp,
	    uint32_t alen, uint32_t const *ap, uint32_t vlen, sdp_attr_t *vp);

#endif /* !_MOCK_SDP_H_ */
