/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/param.h>
#include <sys/soundcard.h>
#include <sys/stat.h>

#include <ctype.h>
#include <cuse.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "bthfpd.h"

#define BTHFPD_FRAG_BYTES_DEF	1024
#define BTHFPD_FRAGS_TOTAL	16
#define BTHFPD_CUSE_WORKERS	2
#define BTHFPD_CUSE_IO_SAMPLES	4096U
#define BTHFPD_CUSE_SCO_SAMPLES	4096U

struct bthfpd_client {
	struct bthfpd_state	*st;
	int			rate;
	int			channels;
	int			format;
	int			frag_size;
	bool			is_mixer;
	bool			nonblock;
	bool			rx_enabled;
	bool			tx_enabled;
	uint64_t		rx_bytes;
	uint64_t		tx_bytes;
};

int
bthfpd_clamp_vol_pct(int pct)
{

	if (pct < 0)
		return (0);
	if (pct > 100)
		return (100);
	return (pct);
}

int
bthfpd_oss_vol_to_pct(int val)
{
	int left, right, pct;

	if (val <= 0)
		return (0);
	left = val & 0xFF;
	right = (val >> 8) & 0xFF;
	pct = (val > 0xFF) ? ((left + right) / 2) : left;
	return (bthfpd_clamp_vol_pct(pct));
}

void
bthfpd_apply_play_volume(int16_t *pcm, size_t samples, int vol_pct)
{
	int pct;

	if (pcm == NULL || samples == 0U)
		return;
	pct = bthfpd_clamp_vol_pct(vol_pct);
	if (pct == 100)
		return;
	if (pct == 0) {
		memset(pcm, 0, samples * sizeof(*pcm));
		return;
	}
	for (size_t i = 0; i < samples; i++) {
		int32_t scaled = ((int32_t)pcm[i] * pct * pct) / 10000;

		if (scaled > INT16_MAX)
			scaled = INT16_MAX;
		else if (scaled < INT16_MIN)
			scaled = INT16_MIN;
		pcm[i] = (int16_t)scaled;
	}
}

void
bthfpd_apply_rec_volume(int16_t *pcm, size_t samples, int vol_pct)
{
	int pct;

	if (pcm == NULL || samples == 0U)
		return;
	pct = bthfpd_clamp_vol_pct(vol_pct);
	if (pct == 100)
		return;
	if (pct == 0) {
		memset(pcm, 0, samples * sizeof(*pcm));
		return;
	}
	for (size_t i = 0; i < samples; i++) {
		int32_t scaled = ((int32_t)pcm[i] * pct) / 100;

		if (scaled > INT16_MAX)
			scaled = INT16_MAX;
		else if (scaled < INT16_MIN)
			scaled = INT16_MIN;
		pcm[i] = (int16_t)scaled;
	}
}

static pthread_t	cuse_workers[BTHFPD_CUSE_WORKERS];
static int		cuse_workers_started;

void
bthfpd_ring_push(struct bthfpd_ring *r, const int16_t *samples, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (r->count >= BTHFPD_PCM_RING_FRAMES) {
			r->tail = (r->tail + 1U) % BTHFPD_PCM_RING_FRAMES;
			r->count--;
		}
		r->buf[r->head] = samples[i];
		r->head = (r->head + 1U) % BTHFPD_PCM_RING_FRAMES;
		r->count++;
	}
}

size_t
bthfpd_ring_pop(struct bthfpd_ring *r, int16_t *samples, size_t count)
{
	size_t n = 0;

	while (n < count && r->count > 0) {
		samples[n++] = r->buf[r->tail];
		r->tail = (r->tail + 1U) % BTHFPD_PCM_RING_FRAMES;
		r->count--;
	}
	return (n);
}

static int
active_sco_rate(struct bthfpd_state *st)
{

	return ((st->active_codec == HFP_CODEC_MSBC) ? 16000 : 8000);
}

static size_t
client_clamp_rate(const struct bthfpd_client *cl)
{

	return ((cl->rate > 0) ? (size_t)cl->rate : 16000U);
}

static size_t
client_frame_bytes(const struct bthfpd_client *cl)
{
	size_t ch = (cl->channels > 0) ? (size_t)cl->channels : 1U;

	return (ch * sizeof(int16_t));
}

static size_t
client_frag_frames(const struct bthfpd_client *cl)
{
	size_t ch = (cl->channels > 0) ? (size_t)cl->channels : 1U;
	size_t fb = ch * sizeof(int16_t);
	size_t frames = (cl->frag_size > 0) ? ((size_t)cl->frag_size / fb) : 1U;

	if (frames == 0U)
		frames = 1U;
	if (frames * ch > BTHFPD_CUSE_IO_SAMPLES)
		frames = BTHFPD_CUSE_IO_SAMPLES / ch;
	return (frames);
}

static size_t
client_rx_sco_need(size_t need_frames, size_t cl_rate, int sco_rate)
{
	size_t sco_need = (size_t)(((uint64_t)need_frames *
	    (uint64_t)sco_rate + (uint64_t)cl_rate - 1ULL) /
	    (uint64_t)cl_rate);

	return ((sco_need == 0U) ? 1U : sco_need);
}

static size_t
client_tx_sco_frames(size_t in_frames, size_t cl_rate, int sco_rate)
{
	size_t sco_frames = (size_t)(((uint64_t)in_frames *
	    (uint64_t)sco_rate) / (uint64_t)cl_rate);

	return ((sco_frames == 0U) ? 1U : sco_frames);
}

static size_t
client_rx_frag_sco_frames(const struct bthfpd_client *cl, int sco_rate)
{
	size_t need = client_rx_sco_need(client_frag_frames(cl),
	    client_clamp_rate(cl), sco_rate);

	if (need > BTHFPD_CUSE_SCO_SAMPLES)
		need = BTHFPD_CUSE_SCO_SAMPLES;
	return (need);
}

static size_t
client_tx_frag_sco_frames(const struct bthfpd_client *cl, int sco_rate)
{
	size_t frames = client_tx_sco_frames(client_frag_frames(cl),
	    client_clamp_rate(cl), sco_rate);

	if (frames > BTHFPD_CUSE_SCO_SAMPLES)
		frames = BTHFPD_CUSE_SCO_SAMPLES;
	return (frames);
}

static size_t
client_tx_limit_sco_frames(const struct bthfpd_client *cl, int sco_rate,
    size_t req_sco_frames)
{
	size_t cap = client_tx_frag_sco_frames(cl, sco_rate) *
	    BTHFPD_FRAGS_TOTAL;

	if (cap < req_sco_frames)
		cap = req_sco_frames;
	if (cap > BTHFPD_PCM_RING_FRAMES)
		cap = BTHFPD_PCM_RING_FRAMES;
	return (cap);
}

static size_t
ring_avail_below(const struct bthfpd_ring *r, size_t limit)
{

	return ((r->count < limit) ? (limit - r->count) : 0U);
}

static int
client_rx_avail_bytes(const struct bthfpd_client *cl, int sco_rate,
    size_t rx_count)
{
	size_t cl_rate = client_clamp_rate(cl);
	size_t fb = client_frame_bytes(cl);
	size_t max_bytes = (size_t)cl->frag_size * BTHFPD_FRAGS_TOTAL;
	uint64_t frames = ((uint64_t)rx_count * (uint64_t)cl_rate) /
	    (uint64_t)sco_rate;
	uint64_t bytes = frames * (uint64_t)fb;

	if (bytes > max_bytes)
		bytes = max_bytes;
	return ((int)bytes);
}

static int
client_tx_avail_bytes(const struct bthfpd_client *cl, int sco_rate,
    size_t tx_avail_sco)
{
	size_t cl_rate = client_clamp_rate(cl);
	size_t fb = client_frame_bytes(cl);
	size_t max_bytes = (size_t)cl->frag_size * BTHFPD_FRAGS_TOTAL;
	uint64_t frames, bytes;

	if (tx_avail_sco == 0U)
		return (0);
	/* Inverse of floor(in_frames * sco_rate / cl_rate) <= tx_avail_sco. */
	frames = (((uint64_t)tx_avail_sco + 1ULL) * (uint64_t)cl_rate - 1ULL) /
	    (uint64_t)sco_rate;
	bytes = frames * (uint64_t)fb;
	if (bytes > max_bytes)
		bytes = max_bytes;
	return ((int)bytes);
}

static int
client_tx_delay_bytes(const struct bthfpd_client *cl, int sco_rate,
    size_t tx_count)
{
	size_t cl_rate = client_clamp_rate(cl);
	size_t fb = client_frame_bytes(cl);
	uint64_t frames = ((uint64_t)tx_count * (uint64_t)cl_rate) /
	    (uint64_t)sco_rate;
	uint64_t bytes = frames * (uint64_t)fb;

	if (bytes > (uint64_t)INT32_MAX)
		bytes = (uint64_t)INT32_MAX;
	return ((int)bytes);
}

static int
cuse_open_cb(struct cuse_dev *cdev, int fflags)
{
	struct bthfpd_state *st = cuse_dev_get_priv0(cdev);
	struct bthfpd_client *cl;
	bool is_paused;

	cl = calloc(1, sizeof(*cl));
	if (cl == NULL)
		return (CUSE_ERR_NO_MEMORY);

	cl->st = st;
	cl->rate = active_sco_rate(st);
	cl->channels = 1;
	cl->format = AFMT_S16_LE;
	cl->frag_size = BTHFPD_FRAG_BYTES_DEF;
	cl->nonblock = ((fflags & CUSE_FFLAG_NONBLOCK) != 0);
	cl->rx_enabled = true;
	cl->tx_enabled = true;

	cuse_dev_set_per_file_handle(cdev, cl);

	pthread_mutex_lock(&st->audio_mtx);
	is_paused = st->paused;
	pthread_mutex_unlock(&st->audio_mtx);

	pthread_mutex_lock(&st->lock);
	st->open_clients++;
	if (!is_paused)
		st->sco_want = true;
	pthread_cond_broadcast(&st->sco_cv);
	pthread_mutex_unlock(&st->lock);
	bthfpd_wakeup_sco(st);

	bthfpd_log(1, "cuse: client opened /dev/%s (clients=%d)\n",
	    st->cfg.dsp_name, st->open_clients);
	return (CUSE_ERR_NONE);
}

static int
cuse_close_cb(struct cuse_dev *cdev, int fflags __unused)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;

	bool no_clients;

	if (cl == NULL)
		return (CUSE_ERR_NONE);

	st = cl->st;
	pthread_mutex_lock(&st->lock);
	if (st->open_clients > 0)
		st->open_clients--;
	if (st->open_clients == 0 && !st->cfg.keep_open) {
		st->sco_want = false;
	}
	no_clients = (st->open_clients == 0);
	pthread_cond_broadcast(&st->sco_cv);
	pthread_mutex_unlock(&st->lock);
	if (no_clients) {
		pthread_mutex_lock(&st->audio_mtx);
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_mutex_unlock(&st->audio_mtx);
	}
	bthfpd_wakeup_sco(st);

	bthfpd_log(1, "cuse: client closed /dev/%s (clients=%d)\n",
	    st->cfg.dsp_name, st->open_clients);
	free(cl);
	cuse_dev_set_per_file_handle(cdev, NULL);
	return (CUSE_ERR_NONE);
}

static void
wait_audio_cv_brief(struct bthfpd_state *st)
{
	struct timespec ts;

	clock_gettime(st->audio_cv_clock, &ts);
	bthfpd_timespec_add_ns(&ts, 50000000L);
	(void)pthread_cond_timedwait(&st->audio_cv, &st->audio_mtx, &ts);
}

static int
cuse_read_cb(struct cuse_dev *cdev, int fflags, void *user_ptr, int len)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	int16_t out[BTHFPD_CUSE_IO_SAMPLES], mono_in[BTHFPD_CUSE_SCO_SAMPLES];
	size_t frame_bytes, cl_rate, max_frames, need_frames, sco_need, got, i;
	int sco_rate, cuse_err;

	if (cl == NULL || cl->is_mixer || len <= 0)
		return (CUSE_ERR_INVALID);

	st = cl->st;
	cl_rate = client_clamp_rate(cl);
	frame_bytes = client_frame_bytes(cl);
	max_frames = (size_t)len / frame_bytes;
	if (max_frames == 0)
		return (0);
	if (max_frames * (size_t)cl->channels > nitems(out))
		max_frames = nitems(out) / (size_t)cl->channels;
	need_frames = max_frames;

	pthread_mutex_lock(&st->audio_mtx);
	for (;;) {
		if (!st->running) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_NO_DEVICE);
		}
		if (cuse_got_peer_signal() == 0) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_SIGNAL);
		}

		sco_rate = active_sco_rate(st);
		need_frames = max_frames;
		sco_need = client_rx_sco_need(need_frames, cl_rate, sco_rate);
		if (sco_need > nitems(mono_in)) {
			sco_need = nitems(mono_in);
			need_frames = (size_t)(((uint64_t)nitems(mono_in) *
			    (uint64_t)cl_rate) / (uint64_t)sco_rate);
			if (need_frames == 0U)
				need_frames = 1U;
		}

		if (!st->paused && st->rx_ring.count >= sco_need) {
			got = bthfpd_ring_pop(&st->rx_ring, mono_in, sco_need);
			break;
		}

		if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || cl->nonblock) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_WOULDBLOCK);
		}

		wait_audio_cv_brief(st);
	}
	pthread_mutex_unlock(&st->audio_mtx);

	for (i = 0; i < need_frames; i++) {
		int16_t s;

		if ((size_t)cl->rate == (size_t)sco_rate || got <= 1) {
			size_t idx = (i < got) ? i : (got - 1);

			s = mono_in[idx];
		} else {
			double pos = ((double)i * (double)(got - 1)) /
			    (double)((need_frames > 1) ?
			    (need_frames - 1) : 1);
			size_t idx0 = (size_t)pos;
			size_t idx1 = (idx0 + 1 < got) ? (idx0 + 1) : idx0;
			double frac = pos - (double)idx0;
			double val = (double)mono_in[idx0] * (1.0 - frac) +
			    (double)mono_in[idx1] * frac;

			s = (int16_t)val;
		}
		if (cl->channels == 2) {
			out[i * 2] = s;
			out[i * 2 + 1] = s;
		} else {
			out[i] = s;
		}
	}

	bthfpd_apply_rec_volume(out, need_frames * (size_t)cl->channels,
	    atomic_load(&st->rec_vol_pct));

	cuse_err = cuse_copy_out(out, user_ptr,
	    (int)(need_frames * frame_bytes));
	if (cuse_err != CUSE_ERR_NONE)
		return (cuse_err);

	cl->rx_bytes += need_frames * frame_bytes;
	return ((int)(need_frames * frame_bytes));
}

static int
cuse_write_cb(struct cuse_dev *cdev, int fflags, const void *user_ptr, int len)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	int16_t in[BTHFPD_CUSE_IO_SAMPLES], mono_out[BTHFPD_CUSE_SCO_SAMPLES];
	size_t frame_bytes, cl_rate, in_frames, sco_frames, tx_limit, i;
	int sco_rate, cuse_err;

	if (cl == NULL || cl->is_mixer || len <= 0)
		return (CUSE_ERR_INVALID);

	st = cl->st;
	cl_rate = client_clamp_rate(cl);
	frame_bytes = client_frame_bytes(cl);
	in_frames = (size_t)len / frame_bytes;
	if (in_frames == 0)
		return (0);
	if (in_frames * (size_t)cl->channels > nitems(in))
		in_frames = nitems(in) / (size_t)cl->channels;

	sco_rate = active_sco_rate(st);
	sco_frames = client_tx_sco_frames(in_frames, cl_rate, sco_rate);
	if (sco_frames > nitems(mono_out)) {
		size_t cap_in = (size_t)((((uint64_t)nitems(mono_out) + 1ULL) *
		    (uint64_t)cl_rate - 1ULL) / (uint64_t)sco_rate);

		if (cap_in == 0U)
			cap_in = 1U;
		if (cap_in < in_frames)
			in_frames = cap_in;
		sco_frames = client_tx_sco_frames(in_frames, cl_rate, sco_rate);
		if (sco_frames > nitems(mono_out))
			sco_frames = nitems(mono_out);
	}

	pthread_mutex_lock(&st->audio_mtx);
	while (st->paused) {
		if (!st->running) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_NO_DEVICE);
		}
		if (cuse_got_peer_signal() == 0) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_SIGNAL);
		}
		if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || cl->nonblock) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_WOULDBLOCK);
		}
		wait_audio_cv_brief(st);
	}
	pthread_mutex_unlock(&st->audio_mtx);

	cuse_err = cuse_copy_in(user_ptr, in, (int)(in_frames * frame_bytes));
	if (cuse_err != CUSE_ERR_NONE)
		return (cuse_err);

	for (i = 0; i < sco_frames; i++) {
		int32_t s;

		if ((size_t)cl->rate == (size_t)sco_rate || in_frames <= 1) {
			size_t src = (i < in_frames) ? i : (in_frames - 1);

			if (cl->channels == 2)
				s = ((int32_t)in[src * 2] +
				    (int32_t)in[src * 2 + 1]) / 2;
			else
				s = in[src];
		} else {
			double pos = ((double)i * (double)(in_frames - 1)) /
			    (double)((sco_frames > 1) ? (sco_frames - 1) : 1);
			size_t idx0 = (size_t)pos;
			size_t idx1 = (idx0 + 1 < in_frames) ?
			    (idx0 + 1) : idx0;
			double frac = pos - (double)idx0;
			double v0, v1;

			if (cl->channels == 2) {
				v0 = ((double)in[idx0 * 2] +
				    (double)in[idx0 * 2 + 1]) * 0.5;
				v1 = ((double)in[idx1 * 2] +
				    (double)in[idx1 * 2 + 1]) * 0.5;
			} else {
				v0 = (double)in[idx0];
				v1 = (double)in[idx1];
			}
			s = (int32_t)(v0 * (1.0 - frac) + v1 * frac);
		}
		mono_out[i] = (int16_t)s;
	}

	tx_limit = client_tx_limit_sco_frames(cl, sco_rate, sco_frames);
	pthread_mutex_lock(&st->audio_mtx);
	for (;;) {
		if (!st->running) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_NO_DEVICE);
		}
		if (cuse_got_peer_signal() == 0) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_SIGNAL);
		}

		if (!st->paused &&
		    ring_avail_below(&st->tx_ring, tx_limit) >= sco_frames) {
			bthfpd_ring_push(&st->tx_ring, mono_out, sco_frames);
			break;
		}

		if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || cl->nonblock) {
			pthread_mutex_unlock(&st->audio_mtx);
			return (CUSE_ERR_WOULDBLOCK);
		}

		wait_audio_cv_brief(st);
	}
	pthread_mutex_unlock(&st->audio_mtx);

	cl->tx_bytes += in_frames * frame_bytes;
	return ((int)(in_frames * frame_bytes));
}

union cuse_ioctl_data {
	int		val;
	audio_buf_info	bi;
	count_info	ci;
	oss_audioinfo	ai;
	mixer_info	mi;
};

static bool
handle_mixer_ioctl(struct bthfpd_state *st, unsigned long cmd,
    union cuse_ioctl_data *data)
{
	switch (cmd) {
	case SOUND_MIXER_READ_VOLUME:
	case SOUND_MIXER_READ_PCM: {
		int pct = bthfpd_clamp_vol_pct(atomic_load(&st->play_vol_pct));

		data->val = pct | (pct << 8);
		return (true);
	}

	case SOUND_MIXER_WRITE_VOLUME:
	case SOUND_MIXER_WRITE_PCM: {
		int pct = bthfpd_oss_vol_to_pct(data->val);

		atomic_store(&st->play_vol_pct, pct);
		st->ag_vgs = (pct * 15 + 50) / 100;
		atomic_fetch_add(&st->mixer_mod_cnt, 1);
		data->val = pct | (pct << 8);
		return (true);
	}

	case SOUND_MIXER_READ_MIC:
	case SOUND_MIXER_READ_IGAIN: {
		int pct = bthfpd_clamp_vol_pct(atomic_load(&st->rec_vol_pct));

		data->val = pct | (pct << 8);
		return (true);
	}

	case SOUND_MIXER_WRITE_MIC:
	case SOUND_MIXER_WRITE_IGAIN: {
		int pct = bthfpd_oss_vol_to_pct(data->val);

		atomic_store(&st->rec_vol_pct, pct);
		st->ag_vgm = (pct * 15 + 50) / 100;
		atomic_fetch_add(&st->mixer_mod_cnt, 1);
		data->val = pct | (pct << 8);
		return (true);
	}

	case OSS_GETVERSION:
		data->val = SOUND_VERSION;
		return (true);

	case SOUND_MIXER_INFO:
		snprintf(data->mi.id, sizeof(data->mi.id), "BTHFPD");
		snprintf(data->mi.name, sizeof(data->mi.name),
		    "Bluetooth HFP/HSP");
		data->mi.modify_counter = atomic_load(&st->mixer_mod_cnt);
		return (true);

	case SOUND_MIXER_READ_DEVMASK:
		data->val = SOUND_MASK_VOLUME | SOUND_MASK_PCM |
		    SOUND_MASK_MIC | SOUND_MASK_IGAIN;
		return (true);

	case SOUND_MIXER_READ_STEREODEVS:
		data->val = 0;
		return (true);

	case SOUND_MIXER_READ_RECMASK:
	case SOUND_MIXER_READ_RECSRC:
	case SOUND_MIXER_WRITE_RECSRC:
		data->val = SOUND_MASK_MIC;
		return (true);

	case SOUND_MIXER_READ_CAPS:
		data->val = 0;
		return (true);

	default:
		return (false);
	}
}

static int
cuse_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
    void *user_data)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	union cuse_ioctl_data data;
	size_t io_size;
	int err = CUSE_ERR_NONE;

	if (cl == NULL || cl->is_mixer)
		return (CUSE_ERR_INVALID);
	st = cl->st;
	memset(&data, 0, sizeof(data));

	io_size = IOCPARM_LEN(cmd);
	if (io_size > sizeof(data))
		return (CUSE_ERR_INVALID);

	if ((cmd & IOC_IN) != 0 && io_size > 0) {
		err = cuse_copy_in(user_data, &data, (int)io_size);
		if (err != CUSE_ERR_NONE)
			return (err);
	}

	switch (cmd) {
	case SNDCTL_DSP_RESET:
		pthread_mutex_lock(&st->audio_mtx);
		st->tx_ring.head = st->tx_ring.tail = st->tx_ring.count = 0;
		st->rx_ring.head = st->rx_ring.tail = st->rx_ring.count = 0;
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_cond_broadcast(&st->audio_cv);
		pthread_mutex_unlock(&st->audio_mtx);
		cuse_poll_wakeup();
		break;

	case SNDCTL_DSP_SYNC:
	case SNDCTL_DSP_POST:
	case SNDCTL_DSP_SETDUPLEX:
	case SNDCTL_DSP_COOKEDMODE:
		break;

	case SNDCTL_DSP_NONBLOCK:
		cl->nonblock = true;
		break;

	case FIONBIO:
		cl->nonblock = (data.val != 0);
		break;

	case SNDCTL_DSP_SPEED:
		if (data.val <= 0) {
			data.val = cl->rate;
		} else {
			if (data.val < 8000)
				data.val = 8000;
			else if (data.val > 48000)
				data.val = 48000;
			cl->rate = data.val;
		}
		break;

	case SNDCTL_DSP_STEREO:
		cl->channels = (data.val != 0) ? 2 : 1;
		data.val = (cl->channels == 2) ? 1 : 0;
		break;

	case SNDCTL_DSP_CHANNELS:
		if (data.val == 0) {
			data.val = cl->channels;
		} else if (data.val == 1 || data.val == 2) {
			cl->channels = data.val;
		} else {
			cl->channels = 2;
			data.val = 2;
		}
		break;

	case SOUND_PCM_READ_CHANNELS:
		data.val = cl->channels;
		break;

	case SOUND_PCM_READ_RATE:
		data.val = cl->rate;
		break;

	case SOUND_PCM_READ_BITS:
		data.val = 16;
		break;

	case SNDCTL_DSP_GETFMTS:
		data.val = AFMT_S16_LE | AFMT_FULLDUPLEX | AFMT_STEREO;
		break;

	case SNDCTL_DSP_SETFMT:
		if (data.val == AFMT_QUERY || data.val == AFMT_S16_LE)
			data.val = AFMT_S16_LE;
		else
			data.val = AFMT_S16_LE;
		cl->format = AFMT_S16_LE;
		break;

	case SNDCTL_DSP_GETCAPS:
		data.val = PCM_CAP_REALTIME | PCM_CAP_DUPLEX |
		    PCM_CAP_INPUT | PCM_CAP_OUTPUT | PCM_CAP_TRIGGER |
		    PCM_CAP_VIRTUAL;
		break;

	case SNDCTL_DSP_GETBLKSIZE:
		data.val = cl->frag_size;
		break;

	case SNDCTL_DSP_SETBLKSIZE:
		if (data.val >= 64 && data.val <= 8192)
			cl->frag_size = data.val;
		data.val = cl->frag_size;
		break;

	case SNDCTL_DSP_SETFRAGMENT: {
		int sz = 1 << (data.val & 0xFFFF);

		if (sz >= 64 && sz <= 8192)
			cl->frag_size = sz;
		break;
	}

	case SNDCTL_DSP_GETISPACE: {
		int sco_rate = active_sco_rate(st);

		pthread_mutex_lock(&st->audio_mtx);
		data.bi.fragsize = cl->frag_size;
		data.bi.fragstotal = BTHFPD_FRAGS_TOTAL;
		if (st->paused) {
			data.bi.bytes = 0;
			data.bi.fragments = 0;
		} else {
			data.bi.bytes = client_rx_avail_bytes(cl, sco_rate,
			    st->rx_ring.count);
			data.bi.fragments = data.bi.bytes / cl->frag_size;
		}
		pthread_mutex_unlock(&st->audio_mtx);
		break;
	}

	case SNDCTL_DSP_GETOSPACE: {
		int sco_rate = active_sco_rate(st);
		size_t min_tx = client_tx_frag_sco_frames(cl, sco_rate);
		size_t tx_limit = client_tx_limit_sco_frames(cl, sco_rate,
		    min_tx);
		int avail;

		pthread_mutex_lock(&st->audio_mtx);
		if (st->paused) {
			avail = 0;
		} else {
			avail = client_tx_avail_bytes(cl, sco_rate,
			    ring_avail_below(&st->tx_ring, tx_limit));
		}
		pthread_mutex_unlock(&st->audio_mtx);
		data.bi.fragsize = cl->frag_size;
		data.bi.fragstotal = BTHFPD_FRAGS_TOTAL;
		data.bi.bytes = avail;
		data.bi.fragments = avail / cl->frag_size;
		break;
	}

	case SNDCTL_DSP_GETODELAY: {
		int sco_rate = active_sco_rate(st);

		pthread_mutex_lock(&st->audio_mtx);
		data.val = st->paused ? 0 : client_tx_delay_bytes(cl, sco_rate,
		    st->tx_ring.count);
		pthread_mutex_unlock(&st->audio_mtx);
		break;
	}

	case SNDCTL_DSP_GETIPTR:
		data.ci.bytes = (int)(cl->rx_bytes & 0x7FFFFFFF);
		data.ci.blocks = data.ci.bytes / cl->frag_size;
		data.ci.ptr = data.ci.bytes %
		    (cl->frag_size * BTHFPD_FRAGS_TOTAL);
		break;

	case SNDCTL_DSP_GETOPTR:
		data.ci.bytes = (int)(cl->tx_bytes & 0x7FFFFFFF);
		data.ci.blocks = data.ci.bytes / cl->frag_size;
		data.ci.ptr = data.ci.bytes %
		    (cl->frag_size * BTHFPD_FRAGS_TOTAL);
		break;

	case SNDCTL_DSP_SETTRIGGER:
		cl->rx_enabled = ((data.val & PCM_ENABLE_INPUT) != 0);
		cl->tx_enabled = ((data.val & PCM_ENABLE_OUTPUT) != 0);
		if (cl->rx_enabled || cl->tx_enabled)
			cuse_poll_wakeup();
		break;

	case SNDCTL_DSP_GETTRIGGER:
		data.val = (cl->rx_enabled ? PCM_ENABLE_INPUT : 0) |
		    (cl->tx_enabled ? PCM_ENABLE_OUTPUT : 0);
		break;

	case SNDCTL_DSP_GETPLAYVOL:
		(void)handle_mixer_ioctl(st, SOUND_MIXER_READ_PCM, &data);
		break;

	case SNDCTL_DSP_SETPLAYVOL:
		(void)handle_mixer_ioctl(st, SOUND_MIXER_WRITE_PCM, &data);
		break;

	case SNDCTL_DSP_GETRECVOL:
		(void)handle_mixer_ioctl(st, SOUND_MIXER_READ_MIC, &data);
		break;

	case SNDCTL_DSP_SETRECVOL:
		(void)handle_mixer_ioctl(st, SOUND_MIXER_WRITE_MIC, &data);
		break;

	case SNDCTL_AUDIOINFO:
		snprintf(data.ai.name, sizeof(data.ai.name),
		    "Bluetooth HFP/HSP (%.40s)", st->cfg.dsp_name);
		data.ai.caps = PCM_CAP_REALTIME | PCM_CAP_DUPLEX |
		    PCM_CAP_INPUT | PCM_CAP_OUTPUT;
		data.ai.iformats = AFMT_S16_LE;
		data.ai.oformats = AFMT_S16_LE;
		data.ai.min_rate = 8000;
		data.ai.max_rate = 48000;
		data.ai.min_channels = 1;
		data.ai.max_channels = 2;
		data.ai.enabled = 1;
		break;

	default:
		if (!handle_mixer_ioctl(st, cmd, &data))
			return (CUSE_ERR_INVALID);
		break;
	}

	if ((cmd & IOC_OUT) != 0 && io_size > 0)
		err = cuse_copy_out(&data, user_data, (int)io_size);

	return (err);
}

static int
cuse_poll_cb(struct cuse_dev *cdev, int fflags __unused, int events)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	size_t min_rx, min_tx, tx_limit, tx_avail;
	uint32_t tx_max_ready;
	int sco_rate;
	int revents = CUSE_POLL_NONE;

	if (cl == NULL || cl->is_mixer)
		return (CUSE_POLL_ERROR);

	st = cl->st;
	sco_rate = active_sco_rate(st);
	min_rx = client_rx_frag_sco_frames(cl, sco_rate);
	min_tx = client_tx_frag_sco_frames(cl, sco_rate);
	tx_limit = client_tx_limit_sco_frames(cl, sco_rate, min_tx);
	tx_max_ready = (tx_limit > min_tx) ? (uint32_t)(tx_limit - min_tx) : 0U;

	pthread_mutex_lock(&st->audio_mtx);
	if ((events & CUSE_POLL_READ) != 0 && cl->rx_enabled) {
		if (!st->paused && st->rx_ring.count >= min_rx) {
			revents |= CUSE_POLL_READ;
		} else if (!st->poll_rx_armed ||
		    (uint32_t)min_rx < st->poll_rx_need) {
			st->poll_rx_armed = true;
			st->poll_rx_need = (uint32_t)min_rx;
		}
	}
	if ((events & CUSE_POLL_WRITE) != 0 && cl->tx_enabled) {
		tx_avail = st->paused ? 0U :
		    ring_avail_below(&st->tx_ring, tx_limit);
		if (!st->paused && tx_avail >= min_tx) {
			revents |= CUSE_POLL_WRITE;
		} else if (!st->poll_tx_armed ||
		    tx_max_ready > st->poll_tx_max_count) {
			st->poll_tx_armed = true;
			st->poll_tx_max_count = tx_max_ready;
		}
	}
	pthread_mutex_unlock(&st->audio_mtx);

	return (revents);
}

static const struct cuse_methods bthfpd_cuse_methods = {
	.cm_open = cuse_open_cb,
	.cm_close = cuse_close_cb,
	.cm_read = cuse_read_cb,
	.cm_write = cuse_write_cb,
	.cm_ioctl = cuse_ioctl_cb,
	.cm_poll = cuse_poll_cb,
};

const struct cuse_methods *
bthfpd_audio_cuse_methods(void)
{

	return (&bthfpd_cuse_methods);
}

static int
mixer_open_cb(struct cuse_dev *cdev, int fflags __unused)
{
	struct bthfpd_state *st = cuse_dev_get_priv0(cdev);
	struct bthfpd_client *cl;

	cl = calloc(1, sizeof(*cl));
	if (cl == NULL)
		return (CUSE_ERR_NO_MEMORY);

	cl->st = st;
	cl->is_mixer = true;
	cuse_dev_set_per_file_handle(cdev, cl);
	return (CUSE_ERR_NONE);
}

static int
mixer_close_cb(struct cuse_dev *cdev, int fflags __unused)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);

	if (cl == NULL)
		return (CUSE_ERR_NONE);

	free(cl);
	cuse_dev_set_per_file_handle(cdev, NULL);
	return (CUSE_ERR_NONE);
}

static int
mixer_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
    void *user_data)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	union cuse_ioctl_data data;
	size_t io_size;
	int err = CUSE_ERR_NONE;

	if (cl == NULL || !cl->is_mixer)
		return (CUSE_ERR_INVALID);
	memset(&data, 0, sizeof(data));

	io_size = IOCPARM_LEN(cmd);
	if (io_size > sizeof(data))
		return (CUSE_ERR_INVALID);

	if ((cmd & IOC_IN) != 0 && io_size > 0) {
		err = cuse_copy_in(user_data, &data, (int)io_size);
		if (err != CUSE_ERR_NONE)
			return (err);
	}

	if (!handle_mixer_ioctl(cl->st, cmd, &data))
		return (CUSE_ERR_INVALID);

	if ((cmd & IOC_OUT) != 0 && io_size > 0)
		err = cuse_copy_out(&data, user_data, (int)io_size);

	return (err);
}

static const struct cuse_methods bthfpd_mixer_methods = {
	.cm_open = mixer_open_cb,
	.cm_close = mixer_close_cb,
	.cm_ioctl = mixer_ioctl_cb,
};

const struct cuse_methods *
bthfpd_mixer_cuse_methods(void)
{

	return (&bthfpd_mixer_methods);
}

static bool
parse_dsp_unit(const char *name, int *unit_out)
{
	const char *p;
	long unit;
	char *endp;

	if (strncmp(name, "dsp", 3) != 0 || name[3] == '\0')
		return (false);
	for (p = name + 3; *p != '\0'; p++) {
		if (!isdigit((unsigned char)*p))
			return (false);
	}
	unit = strtol(name + 3, &endp, 10);
	if (*endp != '\0' || unit < 0 || unit > 9999)
		return (false);
	*unit_out = (int)unit;
	return (true);
}

static bool
dev_node_absent(const char *path)
{
	struct stat sb;

	return (lstat(path, &sb) < 0 && errno == ENOENT);
}

static int
create_dev_symlink(const char *link_path, const char *target_name)
{
	struct stat sb;

	if (lstat(link_path, &sb) == 0) {
		if (!S_ISLNK(sb.st_mode)) {
			fprintf(stderr, "%s exists and is not a symlink\n",
			    link_path);
			errno = EEXIST;
			return (-1);
		}
		if (unlink(link_path) < 0)
			return (-1);
	}
	if (symlink(target_name, link_path) < 0)
		return (-1);
	return (0);
}

static void
unlink_dev_symlink(char *path, size_t path_cap)
{
	struct stat sb;

	if (path[0] != '\0') {
		if (lstat(path, &sb) == 0 && S_ISLNK(sb.st_mode))
			(void)unlink(path);
		memset(path, 0, path_cap);
	}
}

static void
destroy_cuse_devs(struct bthfpd_state *st)
{

	unlink_dev_symlink(st->dsp_symlink_path, sizeof(st->dsp_symlink_path));
	unlink_dev_symlink(st->mixer_symlink_path,
	    sizeof(st->mixer_symlink_path));
	if (st->mixer_cdev != NULL) {
		cuse_dev_destroy(st->mixer_cdev);
		st->mixer_cdev = NULL;
	}
	if (st->cdev != NULL) {
		cuse_dev_destroy(st->cdev);
		st->cdev = NULL;
	}
}

static void
set_direct_dev_names(struct bthfpd_state *st, bool has_unit, int unit)
{

	snprintf(st->dsp_dev_name, sizeof(st->dsp_dev_name), "%s",
	    st->cfg.dsp_name);
	if (has_unit) {
		snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name),
		    "mixer%d", unit);
	} else if (strncmp(st->cfg.dsp_name, "dsp.", 4) == 0 &&
	    st->cfg.dsp_name[4] != '\0') {
		snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name),
		    "mixer.%s", st->cfg.dsp_name + 4);
	} else {
		snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name),
		    "mixer.%s", st->cfg.dsp_name);
	}
}

static int
create_cuse_devs(struct bthfpd_state *st)
{

	st->cdev = cuse_dev_create(&bthfpd_cuse_methods, st, NULL,
	    0, 0, 0666, "%s", st->dsp_dev_name);
	if (st->cdev == NULL) {
		fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n",
		    st->dsp_dev_name);
		return (-1);
	}

	st->mixer_cdev = cuse_dev_create(&bthfpd_mixer_methods, st, NULL,
	    0, 0, 0666, "%s", st->mixer_dev_name);
	if (st->mixer_cdev == NULL) {
		fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n",
		    st->mixer_dev_name);
		destroy_cuse_devs(st);
		return (-1);
	}
	return (0);
}

static int
setup_unit_symlinks(struct bthfpd_state *st)
{
	const char *mix_suffix = (strncmp(st->cfg.dsp_name, "dsp.", 4) == 0 &&
	    st->cfg.dsp_name[4] != '\0') ? (st->cfg.dsp_name + 4) :
	    st->cfg.dsp_name;
	char dsp_link[128];
	char mix_link[128];
	const char *links[2];
	const char *targets[2];
	char *state_paths[2];
	size_t state_caps[2];

	snprintf(dsp_link, sizeof(dsp_link), "/dev/%s", st->cfg.dsp_name);
	snprintf(mix_link, sizeof(mix_link), "/dev/mixer.%s", mix_suffix);

	links[0] = dsp_link;
	targets[0] = st->dsp_dev_name;
	state_paths[0] = st->dsp_symlink_path;
	state_caps[0] = sizeof(st->dsp_symlink_path);

	links[1] = mix_link;
	targets[1] = st->mixer_dev_name;
	state_paths[1] = st->mixer_symlink_path;
	state_caps[1] = sizeof(st->mixer_symlink_path);

	for (size_t idx = 0; idx < 2U; idx++) {
		int saved_err;

		if (create_dev_symlink(links[idx], targets[idx]) == 0) {
			snprintf(state_paths[idx], state_caps[idx], "%s",
			    links[idx]);
			continue;
		}
		saved_err = errno;
		if (saved_err == EPERM || saved_err == EACCES) {
			bthfpd_log(1,
			    "symlink(%s -> %s) unprivileged (%s), falling back to direct nodes\n",
			    links[idx], targets[idx], strerror(saved_err));
			destroy_cuse_devs(st);
			set_direct_dev_names(st, false, 0);
			return (create_cuse_devs(st));
		}
		fprintf(stderr, "symlink(%s -> %s) failed: %s\n",
		    links[idx], targets[idx], strerror(saved_err));
		return (-1);
	}
	return (0);
}

void
bthfpd_audio_push_rx(struct bthfpd_state *st, const int16_t *samples,
    size_t count)
{
	bool wake_poll = false;

	if (st == NULL || samples == NULL || count == 0U)
		return;

	pthread_mutex_lock(&st->audio_mtx);
	bthfpd_ring_push(&st->rx_ring, samples, count);
	pthread_cond_broadcast(&st->audio_cv);
	if (st->poll_rx_armed && st->rx_ring.count >= st->poll_rx_need) {
		st->poll_rx_armed = false;
		wake_poll = true;
	}
	pthread_mutex_unlock(&st->audio_mtx);

	if (wake_poll)
		cuse_poll_wakeup();
}

bool
bthfpd_audio_tx_notify_locked(struct bthfpd_state *st, bool popped)
{
	bool wake_poll = false;

	if (popped)
		pthread_cond_broadcast(&st->audio_cv);
	if (st->poll_tx_armed && st->tx_ring.count <= st->poll_tx_max_count) {
		st->poll_tx_armed = false;
		wake_poll = true;
	}
	return (wake_poll);
}

static void *
cuse_worker_fn(void *arg)
{
	struct bthfpd_state *st = arg;

	while (st->running) {
		if (cuse_wait_and_process() != CUSE_ERR_NONE)
			break;
	}
	return (NULL);
}

int
bthfpd_audio_init(struct bthfpd_state *st)
{
	int i, unit = 0;
	bool has_unit;
	bool use_unit_symlinks = false;

	st->dsp_dev_name[0] = '\0';
	st->mixer_dev_name[0] = '\0';
	st->dsp_symlink_path[0] = '\0';
	st->mixer_symlink_path[0] = '\0';

	has_unit = parse_dsp_unit(st->cfg.dsp_name, &unit);
	if (has_unit) {
		set_direct_dev_names(st, true, unit);
	} else {
		int found = -1;

		for (int u = 90; u <= 99; u++) {
			char dsp_path[128];
			char mix_path[64];

			snprintf(dsp_path, sizeof(dsp_path), "/dev/%s.%d",
			    st->cfg.dsp_name, u);
			snprintf(mix_path, sizeof(mix_path), "/dev/mixer%d", u);
			if (dev_node_absent(dsp_path) &&
			    dev_node_absent(mix_path)) {
				found = u;
				break;
			}
		}
		if (found >= 0) {
			snprintf(st->dsp_dev_name, sizeof(st->dsp_dev_name),
			    "%s.%d", st->cfg.dsp_name, found);
			snprintf(st->mixer_dev_name,
			    sizeof(st->mixer_dev_name), "mixer%d", found);
			use_unit_symlinks = true;
		} else {
			set_direct_dev_names(st, false, 0);
		}
	}

	if (cuse_init() != CUSE_ERR_NONE) {
		fprintf(stderr, "cuse_init failed (is cuse.ko loaded?)\n");
		return (-1);
	}

	if (create_cuse_devs(st) < 0)
		goto fail;

	if (use_unit_symlinks && setup_unit_symlinks(st) < 0)
		goto fail;

	cuse_workers_started = 0;
	for (i = 0; i < BTHFPD_CUSE_WORKERS; i++) {
		if (pthread_create(&cuse_workers[i], NULL, cuse_worker_fn,
		    st) == 0) {
			cuse_workers_started++;
		}
	}

	if (st->dsp_symlink_path[0] != '\0') {
		bthfpd_log(0,
		    "audio device ready at %s -> %s (mixer %s -> %s)\n",
		    st->dsp_symlink_path, st->dsp_dev_name,
		    st->mixer_symlink_path, st->mixer_dev_name);
	} else {
		bthfpd_log(0,
		    "audio device ready at /dev/%s (mixer /dev/%s)\n",
		    st->dsp_dev_name, st->mixer_dev_name);
	}
	return (0);

fail:
	destroy_cuse_devs(st);
	cuse_uninit();
	return (-1);
}

void
bthfpd_audio_shutdown(struct bthfpd_state *st)
{
	int i;

	st->running = 0;
	pthread_mutex_lock(&st->audio_mtx);
	st->poll_rx_armed = false;
	st->poll_tx_armed = false;
	pthread_cond_broadcast(&st->audio_cv);
	pthread_mutex_unlock(&st->audio_mtx);
	cuse_poll_wakeup();
	bthfpd_wakeup_all(st);
	destroy_cuse_devs(st);
	cuse_uninit();
	for (i = 0; i < cuse_workers_started; i++)
		pthread_kill(cuse_workers[i], SIGTERM);
	for (i = 0; i < cuse_workers_started; i++)
		pthread_join(cuse_workers[i], NULL);
	cuse_workers_started = 0;
}
