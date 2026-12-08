/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/param.h>
#include <sys/soundcard.h>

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

struct bthfpd_client {
	struct bthfpd_state	*st;
	int			rate;
	int			channels;
	int			format;
	int			frag_size;
	bool			nonblock;
	bool			rx_enabled;
	bool			tx_enabled;
	uint64_t		rx_bytes;
	uint64_t		tx_bytes;
};

static pthread_t	cuse_workers[BTHFPD_CUSE_WORKERS];
static int		cuse_workers_started;

static uint32_t
ring_free(const struct bthfpd_ring *r)
{

	return (BTHFPD_PCM_RING_FRAMES - r->count);
}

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

	if (cl == NULL)
		return (CUSE_ERR_NONE);

	st = cl->st;
	pthread_mutex_lock(&st->lock);
	if (st->open_clients > 0)
		st->open_clients--;
	if (st->open_clients == 0 && !st->cfg.keep_open) {
		st->sco_want = false;
	}
	pthread_cond_broadcast(&st->sco_cv);
	pthread_mutex_unlock(&st->lock);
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
	int16_t out[4096], mono_in[2048];
	size_t frame_bytes, need_frames, sco_need, got, i;
	int sco_rate, cuse_err;

	if (cl == NULL || len <= 0)
		return (CUSE_ERR_INVALID);

	st = cl->st;
	frame_bytes = (size_t)cl->channels * sizeof(int16_t);
	need_frames = (size_t)len / frame_bytes;
	if (need_frames == 0)
		return (0);
	if (need_frames * (size_t)cl->channels > nitems(out))
		need_frames = nitems(out) / (size_t)cl->channels;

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
		sco_need = (need_frames * (size_t)sco_rate +
		    (size_t)cl->rate - 1U) / (size_t)cl->rate;
		if (sco_need == 0)
			sco_need = 1;
		if (sco_need > nitems(mono_in))
			sco_need = nitems(mono_in);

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
	int16_t in[4096], mono_out[2048];
	size_t frame_bytes, in_frames, sco_frames, i;
	int sco_rate, cuse_err;

	if (cl == NULL || len <= 0)
		return (CUSE_ERR_INVALID);

	st = cl->st;
	frame_bytes = (size_t)cl->channels * sizeof(int16_t);
	in_frames = (size_t)len / frame_bytes;
	if (in_frames == 0)
		return (0);
	if (in_frames * (size_t)cl->channels > nitems(in))
		in_frames = nitems(in) / (size_t)cl->channels;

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

	sco_rate = active_sco_rate(st);
	sco_frames = (in_frames * (size_t)sco_rate) / (size_t)cl->rate;
	if (sco_frames == 0)
		sco_frames = 1;
	if (sco_frames > nitems(mono_out))
		sco_frames = nitems(mono_out);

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

		if (!st->paused && ring_free(&st->tx_ring) >= sco_frames) {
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

static int
cuse_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
    void *user_data)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	union {
		int		val;
		audio_buf_info	bi;
		count_info	ci;
		oss_audioinfo	ai;
	} data;
	size_t io_size;
	int err = CUSE_ERR_NONE;

	if (cl == NULL)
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

	case SNDCTL_DSP_GETISPACE:
		pthread_mutex_lock(&st->audio_mtx);
		data.bi.fragsize = cl->frag_size;
		data.bi.fragstotal = BTHFPD_FRAGS_TOTAL;
		if (st->paused) {
			data.bi.bytes = 0;
			data.bi.fragments = 0;
		} else {
			data.bi.bytes = (int)(st->rx_ring.count *
			    (size_t)cl->channels * sizeof(int16_t));
			if (data.bi.bytes > cl->frag_size * BTHFPD_FRAGS_TOTAL)
				data.bi.bytes =
				    cl->frag_size * BTHFPD_FRAGS_TOTAL;
			data.bi.fragments = data.bi.bytes / cl->frag_size;
		}
		pthread_mutex_unlock(&st->audio_mtx);
		break;

	case SNDCTL_DSP_GETOSPACE: {
		int avail;

		pthread_mutex_lock(&st->audio_mtx);
		if (st->paused) {
			avail = 0;
		} else {
			avail = (int)(ring_free(&st->tx_ring) *
			    (size_t)cl->channels * sizeof(int16_t));
			if (avail > cl->frag_size * BTHFPD_FRAGS_TOTAL)
				avail = cl->frag_size * BTHFPD_FRAGS_TOTAL;
		}
		pthread_mutex_unlock(&st->audio_mtx);
		data.bi.fragsize = cl->frag_size;
		data.bi.fragstotal = BTHFPD_FRAGS_TOTAL;
		data.bi.bytes = avail;
		data.bi.fragments = avail / cl->frag_size;
		break;
	}

	case SNDCTL_DSP_GETODELAY:
		pthread_mutex_lock(&st->audio_mtx);
		data.val = (int)(st->tx_ring.count *
		    (size_t)cl->channels * sizeof(int16_t));
		pthread_mutex_unlock(&st->audio_mtx);
		break;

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
		break;

	case SNDCTL_DSP_GETTRIGGER:
		data.val = (cl->rx_enabled ? PCM_ENABLE_INPUT : 0) |
		    (cl->tx_enabled ? PCM_ENABLE_OUTPUT : 0);
		break;

	case SNDCTL_DSP_GETPLAYVOL:
	case SOUND_MIXER_READ_VOLUME:
	case SOUND_MIXER_READ_PCM: {
		int pct = (st->ag_vgs * 100) / 15;
		data.val = pct | (pct << 8);
		break;
	}

	case SNDCTL_DSP_SETPLAYVOL:
	case SOUND_MIXER_WRITE_VOLUME:
	case SOUND_MIXER_WRITE_PCM: {
		int pct = data.val & 0xFF;
		if (pct > 100)
			pct = 100;
		st->ag_vgs = (pct * 15 + 50) / 100;
		break;
	}

	case SNDCTL_DSP_GETRECVOL:
	case SOUND_MIXER_READ_MIC: {
		int pct = (st->ag_vgm * 100) / 15;
		data.val = pct | (pct << 8);
		break;
	}

	case SNDCTL_DSP_SETRECVOL:
	case SOUND_MIXER_WRITE_MIC: {
		int pct = data.val & 0xFF;
		if (pct > 100)
			pct = 100;
		st->ag_vgm = (pct * 15 + 50) / 100;
		break;
	}

	case SNDCTL_AUDIOINFO:
		snprintf(data.ai.name, sizeof(data.ai.name),
		    "Bluetooth HFP/HSP (%s)", st->cfg.dsp_name);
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
		return (CUSE_ERR_INVALID);
	}

	if ((cmd & IOC_OUT) != 0 && io_size > 0)
		err = cuse_copy_out(&data, user_data, (int)io_size);

	return (err);
}

static size_t
client_tx_frag_sco_frames(const struct bthfpd_client *cl, int sco_rate)
{
	size_t frame_bytes, frag_in_frames, sco_frames;

	if (cl->channels <= 0 || cl->rate <= 0 || cl->frag_size <= 0)
		return (120U);

	frame_bytes = (size_t)cl->channels * sizeof(int16_t);
	frag_in_frames = (size_t)cl->frag_size / frame_bytes;
	if (frag_in_frames == 0U)
		frag_in_frames = 1U;
	if (frag_in_frames * (size_t)cl->channels > 4096U)
		frag_in_frames = 4096U / (size_t)cl->channels;

	sco_frames = (frag_in_frames * (size_t)sco_rate) / (size_t)cl->rate;
	if (sco_frames < 120U)
		sco_frames = 120U;
	if (sco_frames > 2048U)
		sco_frames = 2048U;
	return (sco_frames);
}

static int
cuse_poll_cb(struct cuse_dev *cdev, int fflags __unused, int events)
{
	struct bthfpd_client *cl = cuse_dev_get_per_file_handle(cdev);
	struct bthfpd_state *st;
	size_t min_tx;
	int revents = CUSE_POLL_NONE;

	if (cl == NULL)
		return (CUSE_POLL_ERROR);

	st = cl->st;
	min_tx = client_tx_frag_sco_frames(cl, active_sco_rate(st));
	pthread_mutex_lock(&st->audio_mtx);
	if (st->paused) {
		pthread_mutex_unlock(&st->audio_mtx);
		return (CUSE_POLL_NONE);
	}
	if ((events & CUSE_POLL_READ) != 0 && st->rx_ring.count > 0)
		revents |= CUSE_POLL_READ;
	if ((events & CUSE_POLL_WRITE) != 0 &&
	    ring_free(&st->tx_ring) >= min_tx)
		revents |= CUSE_POLL_WRITE;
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
	int i;

	if (cuse_init() != CUSE_ERR_NONE) {
		fprintf(stderr, "cuse_init failed (is cuse.ko loaded?)\n");
		return (-1);
	}

	st->cdev = cuse_dev_create(&bthfpd_cuse_methods, st, NULL,
	    0, 0, 0666, "%s", st->cfg.dsp_name);
	if (st->cdev == NULL) {
		fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n",
		    st->cfg.dsp_name);
		cuse_uninit();
		return (-1);
	}

	cuse_workers_started = 0;
	for (i = 0; i < BTHFPD_CUSE_WORKERS; i++) {
		if (pthread_create(&cuse_workers[i], NULL, cuse_worker_fn,
		    st) == 0) {
			cuse_workers_started++;
		}
	}

	bthfpd_log(0, "audio device ready at /dev/%s\n", st->cfg.dsp_name);
	return (0);
}

void
bthfpd_audio_shutdown(struct bthfpd_state *st)
{
	int i;

	st->running = 0;
	pthread_mutex_lock(&st->audio_mtx);
	pthread_cond_broadcast(&st->audio_cv);
	pthread_mutex_unlock(&st->audio_mtx);
	cuse_poll_wakeup();
	bthfpd_wakeup_all(st);
	if (st->cdev != NULL) {
		cuse_dev_destroy(st->cdev);
		st->cdev = NULL;
	}
	cuse_uninit();
	for (i = 0; i < cuse_workers_started; i++)
		pthread_kill(cuse_workers[i], SIGTERM);
	for (i = 0; i < cuse_workers_started; i++)
		pthread_join(cuse_workers[i], NULL);
	cuse_workers_started = 0;
}
