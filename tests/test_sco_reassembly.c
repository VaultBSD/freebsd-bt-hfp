/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOCK_MCLBYTES	2048

struct sco_pkt_hdr {
	uint8_t		type;
	uint16_t	con_handle;
	uint8_t		length;
} __attribute__((packed));

struct reasm_state {
	uint8_t		*buf;
	size_t		len;
	size_t		pkts_out;
	size_t		errors;
	uint8_t		last_pkt[256];
	size_t		last_len;
};

static int
reasm_one_frame(struct reasm_state *st, const uint8_t *frame, size_t total)
{
	size_t offset = 0;

	while (total > 0) {
		size_t got, want, len;

		if (st->buf == NULL) {
			st->buf = malloc(MOCK_MCLBYTES);
			assert(st->buf != NULL);
			st->buf[0] = 0x03;
			st->len = got = 1;
			want = sizeof(struct sco_pkt_hdr);
		} else {
			got = st->len;
			want = sizeof(struct sco_pkt_hdr);
			if (got >= want) {
				struct sco_pkt_hdr *h =
				    (struct sco_pkt_hdr *)st->buf;
				want += h->length;
			}
		}

		len = total;
		if (got + len > want)
			len = want - got;

		if (want > MOCK_MCLBYTES || len == 0) {
			st->errors++;
			free(st->buf);
			st->buf = NULL;
			st->len = 0;
			return (-1);
		}

		memcpy(st->buf + st->len, frame + offset, len);
		st->len += len;
		offset += len;
		total -= len;

		if (st->len < sizeof(struct sco_pkt_hdr))
			continue;

		{
			struct sco_pkt_hdr *h = (struct sco_pkt_hdr *)st->buf;

			if (st->len != sizeof(*h) + h->length)
				continue;

			assert(st->len <= sizeof(st->last_pkt));
			memcpy(st->last_pkt, st->buf, st->len);
			st->last_len = st->len;
			st->pkts_out++;
			free(st->buf);
			st->buf = NULL;
			st->len = 0;
		}
	}
	return (0);
}

int
main(void)
{
	struct reasm_state st;
	uint8_t pkt60[3 + 60];
	uint8_t multi[2 * (3 + 48)];
	size_t i;

	memset(&st, 0, sizeof(st));
	pkt60[0] = 0x10;
	pkt60[1] = 0x00;
	pkt60[2] = 60;
	for (i = 0; i < 60; i++)
		pkt60[3 + i] = (uint8_t)(i + 1);

	/* Split a 63-byte eSCO packet across 17-byte USB frames (Alt 2/6). */
	assert(reasm_one_frame(&st, pkt60, 17) == 0);
	assert(st.pkts_out == 0);
	assert(reasm_one_frame(&st, pkt60 + 17, 17) == 0);
	assert(st.pkts_out == 0);
	assert(reasm_one_frame(&st, pkt60 + 34, 17) == 0);
	assert(st.pkts_out == 0);
	assert(reasm_one_frame(&st, pkt60 + 51, 12) == 0);
	assert(st.pkts_out == 1);
	assert(st.last_len == 4 + 60);
	assert(memcmp(st.last_pkt + 1, pkt60, sizeof(pkt60)) == 0);

	/* Two 51-byte CVSD packets packed into one USB frame. */
	multi[0] = 0x11;
	multi[1] = 0x00;
	multi[2] = 48;
	memset(multi + 3, 0xAA, 48);
	multi[51] = 0x11;
	multi[52] = 0x00;
	multi[53] = 48;
	memset(multi + 54, 0xBB, 48);
	assert(reasm_one_frame(&st, multi, sizeof(multi)) == 0);
	assert(st.pkts_out == 3);
	assert(st.last_len == 4 + 48);
	assert(st.last_pkt[4] == 0xBB);

	/* Zero-length SCO payload must emit cleanly without infinite loop. */
	{
		uint8_t z[3] = { 0x12, 0x00, 0x00 };
		assert(reasm_one_frame(&st, z, sizeof(z)) == 0);
		assert(st.pkts_out == 4);
		assert(st.last_len == 4);
	}

	free(st.buf);
	puts("test_sco_reassembly: PASS");
	return (0);
}
