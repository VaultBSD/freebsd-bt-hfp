/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2019, 2021 Vladimir Kondratyev <wulf@FreeBSD.org>
 * Copyright (c) 2023 Future Crew LLC.
 */
#ifndef _NG_UBT_INTEL_TLV_H_
#define	_NG_UBT_INTEL_TLV_H_

#define	UBT_INTEL_MAX_EVT_SIZE		256
#define	UBT_INTEL_TLV_IMAGE_TYPE	0x1c

static inline uint8_t
ubt_intel_parse_img_type_tlv(uint8_t header_len, size_t max_evt_size,
    size_t compl_head_size, size_t evhdr_size, const uint8_t *data)
{
	uint8_t status, datalen, type, len;

	if (data == NULL)
		return (0);

	/*
	 * header.length is device-controlled. Validate it before the
	 * unsigned subtraction so a short event cannot wrap datalen and
	 * over-read the allocation.
	 */
	if (header_len < compl_head_size + 1 ||
	    header_len > max_evt_size - evhdr_size)
		return (0);

	datalen = (uint8_t)(header_len - compl_head_size);
	status = *data++;
	if (status != 0)
		return (0);
	datalen--;

	while (datalen >= 2) {
		type = *data++;
		len = *data++;
		datalen -= 2;
		if (datalen < len)
			break;
		if (type == UBT_INTEL_TLV_IMAGE_TYPE && len == 1)
			return (*data);
		datalen -= len;
		data += len;
	}

	return (0);
}

#endif /* _NG_UBT_INTEL_TLV_H_ */
