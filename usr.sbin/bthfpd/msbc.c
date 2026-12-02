/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <math.h>
#include <string.h>

#include "msbc.h"

#define MSBC_BLOCKS	15
#define MSBC_SUBBANDS	8
#define MSBC_BITPOOL	26

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const uint8_t msbc_h2_seq[4] = { 0x08, 0x38, 0xC8, 0xF8 };

/*
 * A2DP Appendix B Table 12.24 (proto_8_80) window coefficients.
 */
static const double sbc_proto_8_80[80] = {
	 0.00000000e+00,  1.56575398e-04,  3.43256425e-04,  5.54620202e-04,
	 8.23919506e-04,  1.13992507e-03,  1.47640169e-03,  1.78371725e-03,
	 2.01182542e-03,  2.10371989e-03,  1.99454554e-03,  1.61656283e-03,
	 9.02154502e-04, -1.78805361e-04, -1.64973098e-03, -3.49717454e-03,
	 5.65949473e-03,  8.02941163e-03,  1.04584443e-02,  1.27472335e-02,
	 1.46525263e-02,  1.59045603e-02,  1.62208471e-02,  1.53184106e-02,
	 1.29371806e-02,  8.85757540e-03,  2.92408442e-03, -4.91578024e-03,
	-1.46404076e-02, -2.61098752e-02, -3.90751381e-02, -5.31873032e-02,
	 6.79989431e-02,  8.29847578e-02,  9.75753918e-02,  1.11196689e-01,
	 1.23264548e-01,  1.33264415e-01,  1.40753505e-01,  1.45389847e-01,
	 1.46955068e-01,  1.45389847e-01,  1.40753505e-01,  1.33264415e-01,
	 1.23264548e-01,  1.11196689e-01,  9.75753918e-02,  8.29847578e-02,
	-6.79989431e-02, -5.31873032e-02, -3.90751381e-02, -2.61098752e-02,
	-1.46404076e-02, -4.91578024e-03,  2.92408442e-03,  8.85757540e-03,
	 1.29371806e-02,  1.53184106e-02,  1.62208471e-02,  1.59045603e-02,
	 1.46525263e-02,  1.27472335e-02,  1.04584443e-02,  8.02941163e-03,
	-5.65949473e-03, -3.49717454e-03, -1.64973098e-03, -1.78805361e-04,
	 9.02154502e-04,  1.61656283e-03,  1.99454554e-03,  2.10371989e-03,
	 2.01182542e-03,  1.78371725e-03,  1.47640169e-03,  1.13992507e-03,
	 8.23919506e-04,  5.54620202e-04,  3.43256425e-04,  1.56575398e-04
};

static const int sbc_offset8_16k[MSBC_SUBBANDS] = {
	-2, 0, 0, 0, 0, 0, 0, 1
};

static uint8_t
msbc_crc8(const uint8_t *frame)
{
	static const uint8_t poly = 0x1D;
	uint8_t crc = 0x0F;
	int i, bit;
	uint8_t b;

	/* CRC covers bytes 1, 2, and scale factors bytes 4..7 (6 bytes). */
	for (i = 1; i <= 7; i++) {
		if (i == 3)
			continue;
		b = frame[i];
		for (bit = 7; bit >= 0; bit--) {
			if (((crc >> 7) ^ ((b >> bit) & 1)) != 0)
				crc = (uint8_t)((crc << 1) ^ poly);
			else
				crc = (uint8_t)(crc << 1);
		}
	}
	return (crc);
}

static void
msbc_calc_bits(const int scale_factor[MSBC_SUBBANDS], int bits[MSBC_SUBBANDS])
{
	int bitneed[MSBC_SUBBANDS];
	int max_bitneed = 0;
	int bitcount = 0;
	int slicecount, bitslice;
	int loudness, sb;

	for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
		bits[sb] = 0;
		if (scale_factor[sb] == 0) {
			bitneed[sb] = -5;
		} else {
			loudness = scale_factor[sb] - sbc_offset8_16k[sb];
			bitneed[sb] = (loudness > 0) ?
			    (loudness / 2) : loudness;
		}
		if (bitneed[sb] > max_bitneed)
			max_bitneed = bitneed[sb];
	}

	bitslice = max_bitneed + 1;
	slicecount = 0;
	do {
		bitslice--;
		bitcount += slicecount;
		slicecount = 0;
		for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
			if (bitneed[sb] > bitslice + 1 &&
			    bitneed[sb] < bitslice + 16)
				slicecount++;
			else if (bitneed[sb] == bitslice + 1)
				slicecount += 2;
		}
	} while (bitcount + slicecount < MSBC_BITPOOL && bitslice > -32);

	if (bitcount + slicecount == MSBC_BITPOOL) {
		bitcount += slicecount;
		bitslice--;
	}

	for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
		if (bitneed[sb] < bitslice + 2)
			bits[sb] = 0;
		else {
			bits[sb] = bitneed[sb] - bitslice;
			if (bits[sb] > 16)
				bits[sb] = 16;
		}
	}

	for (sb = 0; sb < MSBC_SUBBANDS && bitcount < MSBC_BITPOOL; sb++) {
		if (bits[sb] >= 2 && bits[sb] < 16) {
			bits[sb]++;
			bitcount++;
		} else if (bitneed[sb] == bitslice + 1 &&
		    MSBC_BITPOOL > bitcount + 1) {
			bits[sb] = 2;
			bitcount += 2;
		}
	}

	while (bitcount < MSBC_BITPOOL) {
		int progressed = 0;

		for (sb = 0; sb < MSBC_SUBBANDS && bitcount < MSBC_BITPOOL;
		    sb++) {
			if (bits[sb] > 0 && bits[sb] < 16) {
				bits[sb]++;
				bitcount++;
				progressed = 1;
			}
		}
		if (!progressed)
			break;
	}
}

void
msbc_enc_init(struct msbc_enc *enc)
{

	memset(enc, 0, sizeof(*enc));
}

int
msbc_encode_frame(struct msbc_enc *enc,
    const int16_t pcm[MSBC_SAMPLES_PER_FRAME], uint8_t out[MSBC_FRAME_BYTES])
{
	double sb_sample[MSBC_BLOCKS][MSBC_SUBBANDS];
	double y[16], z[80];
	int scale_factor[MSBC_SUBBANDS];
	int bits[MSBC_SUBBANDS];
	int blk, sb, i, j;
	uint32_t bitpos;

	memset(out, 0, MSBC_FRAME_BYTES);
	out[0] = MSBC_SYNCWORD;

	for (blk = 0; blk < MSBC_BLOCKS; blk++) {
		memmove(&enc->x[8], &enc->x[0], 72 * sizeof(double));
		for (i = 0; i < 8; i++)
			enc->x[7 - i] = (double)pcm[blk * 8 + i];

		for (i = 0; i < 80; i++)
			z[i] = sbc_proto_8_80[i] * enc->x[i];

		for (i = 0; i < 16; i++) {
			y[i] = 0.0;
			for (j = 0; j < 5; j++)
				y[i] += z[i + j * 16];
		}

		for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
			double acc = 0.0;

			for (i = 0; i < 16; i++) {
				acc += cos(((double)sb + 0.5) *
				    ((double)i - 4.0) * (M_PI / 8.0)) * y[i];
			}
			sb_sample[blk][sb] = acc;
		}
	}

	for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
		double max_val = 0.0;
		int sf = 0;

		for (blk = 0; blk < MSBC_BLOCKS; blk++) {
			double v = fabs(sb_sample[blk][sb]);
			if (v > max_val)
				max_val = v;
		}

		while (sf < 15 && ldexp(1.0, sf + 1) <= max_val)
			sf++;
		scale_factor[sb] = sf;
	}

	for (sb = 0; sb < MSBC_SUBBANDS; sb += 2) {
		out[4 + sb / 2] = (uint8_t)(((scale_factor[sb] & 0xF) << 4) |
		    (scale_factor[sb + 1] & 0xF));
	}
	out[3] = msbc_crc8(out);

	msbc_calc_bits(scale_factor, bits);

	bitpos = 8 * 8;
	for (blk = 0; blk < MSBC_BLOCKS; blk++) {
		for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
			int b = bits[sb];
			double scalef, levels;
			int32_t q;
			uint32_t mask;
			int k;

			if (b == 0)
				continue;

			scalef = ldexp(1.0, scale_factor[sb] + 1);
			levels = ldexp(1.0, b - 1) - 0.5;
			q = (int32_t)floor(((sb_sample[blk][sb] / scalef) +
			    1.0) * levels);
			mask = (1U << b) - 1U;
			if (q < 0)
				q = 0;
			else if ((uint32_t)q > mask)
				q = (int32_t)mask;

			for (k = b - 1; k >= 0; k--) {
				if (((uint32_t)q >> k) & 1U) {
					out[bitpos >> 3] |=
					    (uint8_t)(1U << (7U - (bitpos & 7U)));
				}
				bitpos++;
			}
		}
	}

	return (0);
}

int
msbc_encode_esco(struct msbc_enc *enc,
    const int16_t pcm[MSBC_SAMPLES_PER_FRAME],
    uint8_t out[MSBC_ESCO_PACKET_BYTES])
{

	out[0] = 0x01;
	out[1] = msbc_h2_seq[enc->seq & 3U];
	enc->seq = (uint8_t)((enc->seq + 1U) & 3U);
	msbc_encode_frame(enc, pcm, out + 2);
	out[MSBC_ESCO_PACKET_BYTES - 1] = 0x00;

	return (0);
}

void
msbc_dec_init(struct msbc_dec *dec)
{

	memset(dec, 0, sizeof(*dec));
}

int
msbc_decode_frame(struct msbc_dec *dec, const uint8_t frame[MSBC_FRAME_BYTES],
    int16_t pcm[MSBC_SAMPLES_PER_FRAME])
{
	double sb_sample[MSBC_BLOCKS][MSBC_SUBBANDS];
	double u[160], w[160];
	int scale_factor[MSBC_SUBBANDS];
	int bits[MSBC_SUBBANDS];
	int blk, sb, i, j;
	uint32_t bitpos;

	if (frame[0] != MSBC_SYNCWORD || msbc_crc8(frame) != frame[3])
		return (-1);

	for (sb = 0; sb < MSBC_SUBBANDS; sb += 2) {
		scale_factor[sb] = (frame[4 + sb / 2] >> 4) & 0xF;
		scale_factor[sb + 1] = frame[4 + sb / 2] & 0xF;
	}

	msbc_calc_bits(scale_factor, bits);

	bitpos = 8 * 8;
	for (blk = 0; blk < MSBC_BLOCKS; blk++) {
		for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
			int b = bits[sb];
			uint32_t q = 0;
			double scalef, levels;
			int k;

			if (b == 0) {
				sb_sample[blk][sb] = 0.0;
				continue;
			}

			for (k = 0; k < b; k++) {
				q = (q << 1) |
				    ((frame[bitpos >> 3] >>
				    (7U - (bitpos & 7U))) & 1U);
				bitpos++;
			}

			scalef = ldexp(1.0, scale_factor[sb] + 1);
			levels = ldexp(1.0, b - 1) - 0.5;
			sb_sample[blk][sb] = scalef *
			    ((((double)q + 0.5) / levels) - 1.0);
		}
	}

	for (blk = 0; blk < MSBC_BLOCKS; blk++) {
		memmove(&dec->v[16], &dec->v[0], 144 * sizeof(double));

		for (i = 0; i < 16; i++) {
			double acc = 0.0;

			for (sb = 0; sb < MSBC_SUBBANDS; sb++) {
				acc += cos(((double)sb + 0.5) *
				    ((double)i + 4.0) * (M_PI / 8.0)) *
				    sb_sample[blk][sb];
			}
			dec->v[i] = acc;
		}

		for (i = 0; i < 5; i++) {
			for (j = 0; j < 8; j++) {
				u[i * 16 + j] = dec->v[i * 32 + j];
				u[i * 16 + 8 + j] = dec->v[i * 32 + 24 + j];
			}
		}

		for (i = 0; i < 80; i++)
			w[i] = u[i] * (-8.0 * sbc_proto_8_80[i]);

		for (j = 0; j < 8; j++) {
			double sample = 0.0;
			int32_t iv;

			for (i = 0; i < 10; i++)
				sample += w[j + 8 * i];
			iv = (int32_t)lrint(sample);
			if (iv > 32767)
				iv = 32767;
			else if (iv < -32768)
				iv = -32768;
			pcm[blk * 8 + j] = (int16_t)iv;
		}
	}

	memcpy(dec->prev_pcm, pcm, sizeof(dec->prev_pcm));
	dec->has_prev = true;

	return (0);
}

static bool
msbc_is_h2_header(uint8_t b0, uint8_t b1)
{
	int i;

	if (b0 != 0x01)
		return (false);
	for (i = 0; i < 4; i++) {
		if (b1 == msbc_h2_seq[i])
			return (true);
	}
	return (false);
}

int
msbc_decode_esco_stream(struct msbc_dec *dec, const uint8_t *data, size_t len,
    int16_t *pcm_out, size_t max_samples)
{
	size_t off = 0, out_samples = 0;

	while (off < len) {
		size_t chunk = len - off;
		size_t room = sizeof(dec->rxbuf) - dec->rxlen;

		if (chunk > room)
			chunk = room;
		memcpy(dec->rxbuf + dec->rxlen, data + off, chunk);
		dec->rxlen += chunk;
		off += chunk;

		while (dec->rxlen >= MSBC_ESCO_PACKET_BYTES) {
			size_t pos;
			bool found_hdr = false;

			for (pos = 0; pos + 3 <= dec->rxlen; pos++) {
				if (msbc_is_h2_header(dec->rxbuf[pos],
				    dec->rxbuf[pos + 1]) &&
				    dec->rxbuf[pos + 2] == MSBC_SYNCWORD) {
					found_hdr = true;
					break;
				}
			}

			if (!found_hdr) {
				size_t keep = (dec->rxlen >= 2) ? 2 : dec->rxlen;

				memmove(dec->rxbuf,
				    dec->rxbuf + dec->rxlen - keep, keep);
				dec->rxlen = keep;
				break;
			}

			if (pos > 0) {
				memmove(dec->rxbuf, dec->rxbuf + pos,
				    dec->rxlen - pos);
				dec->rxlen -= pos;
			}

			if (dec->rxlen < MSBC_ESCO_PACKET_BYTES)
				break;

			if (out_samples + MSBC_SAMPLES_PER_FRAME <= max_samples) {
				if (msbc_decode_frame(dec, dec->rxbuf + 2,
				    pcm_out + out_samples) == 0) {
					out_samples += MSBC_SAMPLES_PER_FRAME;
				} else if (dec->has_prev) {
					/* Simple PLC: repeat attenuated previous frame. */
					size_t i;

					for (i = 0; i < MSBC_SAMPLES_PER_FRAME; i++)
						pcm_out[out_samples + i] =
						    (int16_t)(dec->prev_pcm[i] / 2);
					out_samples += MSBC_SAMPLES_PER_FRAME;
				}
			}

			memmove(dec->rxbuf,
			    dec->rxbuf + MSBC_ESCO_PACKET_BYTES,
			    dec->rxlen - MSBC_ESCO_PACKET_BYTES);
			dec->rxlen -= MSBC_ESCO_PACKET_BYTES;
		}
	}

	return ((int)out_samples);
}
